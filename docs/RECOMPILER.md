# Der Recompiler

`tools/recomp` übersetzt ein Code-Modul des Spiels (Hauptprogramm, ITCM, DTCM oder ein Overlay) in C++.
Dieses Dokument erklärt, wie das geschieht und wie der erzeugte Code aussieht.

## Ablauf

```
symbols.txt ──config.cpp──> Funktionen (Adresse, Größe, ARM/Thumb)
binary + Funktion ──analysis.cpp──> Code, Labels, Daten, Sprungtabellen
Analyse ──arm.cpp / thumb.cpp über emitter.cpp──> C++-Funktion
alle Funktionen ──main.cpp──> gen/<modul>_NNN.cpp + gen/<modul>_table.cpp
```

```bash
build/recomp --module main --binary arm9.bin --base 0x02000000 --symbols symbols.txt --resident --out gen/
```

## Analyse einer Funktion (`analysis.cpp`)

Die Funktionsgrenzen kommen von dsd. Innerhalb einer Funktion liegen aber nicht nur Befehle, sondern auch
**Literal-Pools** (Konstanten, die mit `ldr rX, [pc, #n]` geladen werden) und **Sprungtabellen**. Würde
man sie als Befehle übersetzen, entstünde Unsinn. Deshalb folgt die Analyse dem Kontrollfluss ab dem
Einsprungpunkt (rekursiver Abstieg):

- Jeder erreichbare Befehl ist Code, jedes Sprungziel innerhalb der Funktion ein Label.
- Jede PC-relative Ladeadresse ist ein Datenwort und wird nie als Befehl gelesen.
- Die beiden Switch-Formen von CodeWarrior werden erkannt:
  `cmp rX, #n; addls pc, pc, rX, lsl #2; b …` (Tabelle aus Sprungbefehlen) und
  `cmp rX, #n; ldrls pc, [pc, rX, lsl #2]; .word …` (Tabelle aus Adressen).
- Ein berechneter Sprung, dessen Ziele unbekannt sind (z. B. `add pc, rX` in Thumb), macht die Funktion
  „unaufgelöst“: dann wird alles übersetzt, was nicht als Daten bekannt ist, und jeder Befehl wird Label.

Die Einordnung einzelner Befehle (Sprung, Aufruf, Rücksprung, berechneter Sprung …) steht in `flow.hpp`.
Analyse und Übersetzung benutzen dieselbe Einordnung, damit sie immer übereinstimmen.

## Codemodell

Der Header `runtime/include/recomp/ops.hpp` definiert alles, was erzeugter Code braucht.

**CPU-Zustand.** `recomp::Cpu` enthält `r[16]` und die Flags `n z c v q` als einzelne 0/1-Wörter. Das
ist für den erzeugten Code schneller zu setzen und zu prüfen als Bits im CPSR. `read_cpsr` setzt sie
bei Bedarf zusammen.

**Eine Spielfunktion = eine C++-Funktion** mit einheitlicher Signatur:

```cpp
void f_main_02004000(recomp::Cpu& cpu);
```

So kann jede Funktion auch über einen Funktionszeiger (Dispatch-Tabelle) aufgerufen werden.

**Befehle.** Jeder Befehl steht mit Adresse und Maschinencode als Kommentar im Code. Zwischenwerte
liegen in `t0 … t4` und `u0` (64 Bit), die am Funktionsanfang einmal deklariert werden. Das ist nötig,
weil `goto` in C++ nicht über Initialisierungen springen darf.

| ARM | erzeugtes C++ |
|---|---|
| bedingte Ausführung (`addeq`) | `if (cpu.z) { … }` |
| Lesen von PC | Konstante (Befehlsadresse + 8 in ARM, + 4 in Thumb) |
| Flags (`adds`, `cmp`) | Inline-Helfer `recomp::adds`, `recomp::subs`, … |
| Sprung innerhalb der Funktion | `goto L_02004010;` (rückwärts vorher `RECOMP_POLL`) |
| Sprung an den Anfang einer anderen Funktion | Tail-Call: `f_main_…(cpu); return;` |
| `bl` / `blx` mit Ziel | `cpu.r[14] = Rücksprung; f_main_…(cpu);` |
| `blx rX`, Funktionszeiger | `recomp::call(cpu, ziel);` (Dispatch über die Tabelle) |
| `bx lr`, `pop {…, pc}`, `mov pc, lr` | `return;` |
| Sprungtabelle | `switch` über die Ziele, sonst `recomp::jump` |
| `ldr rX, =konstante` | Konstante direkt eingesetzt |
| Speicherzugriff | `recomp::read32(cpu, adr)` / `recomp::write16(…)` usw. |
| `swi`, `mrs`/`msr`, `mcr`/`mrc p15` | `recomp::swi`, `recomp::read_cpsr`, `recomp::cp15_write` … |

**Warum `return` bei `bx lr` stimmt:** Spielfunktionen werden als C++-Funktionen aufgerufen. Kehrt die
Spielfunktion zu ihrem Aufrufer zurück, ist das genau die Rückkehr aus der C++-Funktion. Code, der den
Rücksprung manipuliert (z. B. `longjmp`), braucht später eine Sonderbehandlung.

**`RECOMP_POLL`** steht vor Rückwärtssprüngen und berechneten Sprüngen. Die Runtime setzt
`cpu.poll_pending`, wenn ein Interrupt, ein Threadwechsel oder das Bildtiming den Spielthread braucht.

## Tests (`tests/difftest.py`)

Jede Suite ist ein kleines ARM9-Programm, das recompiliert, mit `tests/harness.cpp` gebaut und mit
vielen zufälligen Registerzuständen ausgeführt wird. Dieselben Zustände laufen im Emulator Unicorn
(Modell ARM926, wie der ARM946E-S ein ARMv5TE). Register, Flags und ein CRC über Daten und Stack müssen
exakt übereinstimmen.

- `arm`, `thumb`: zufällige Befehlsfolgen (Datenverarbeitung mit allen Shifter-Formen, Multiplikationen,
  DSP-Befehle, alle Lade-/Speicherformen, LDM/STM, SWP, Literal-Loads, SWI, Vorwärtssprünge).
- `asm`: handgeschriebene Funktionen in `tests/asm/control.s` (Schleifen, Rekursion, ARM↔Thumb-Aufrufe,
  beide Switch-Formen, Thumb-`add pc`, Tail-Calls, alle Rücksprungformen).

Der Harness wird mit UBSan gebaut, undefiniertes Verhalten im erzeugten Code bricht den Test also ab.

**Bekannte Abweichung:** Ein `LDR` von einer nicht durch 4 teilbaren Adresse liefert auf dem ARM946E-S
das ausgerichtete Wort, rotiert um 8 × (Adresse & 3) Bit (ARMv5). Unicorn macht stattdessen einen echten
unausgerichteten Zugriff (ARMv6). Der Recompiler folgt der Hardware (`recomp::ldr_rot`). Die Zufallstests
halten Wortzugriffe deshalb ausgerichtet.

## Noch offen

- Overlays: Aufrufe in Overlays über `relocs.txt` auflösen, mehrdeutige Ziele zur Laufzeit verteilen.
- Sprünge in die Mitte fremder Funktionen (zusätzliche Einsprungpunkte).
- Die CodeWarrior-Switch-Form in Thumb gezielt erkennen statt als „unaufgelöst“ zu behandeln.
- `LDM`/`STM` mit User-Bank und Ausnahme-Rücksprünge kommen nur im System-Code vor und werden mit der
  Runtime umgesetzt.
