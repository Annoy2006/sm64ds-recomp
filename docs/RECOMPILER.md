# Der Recompiler

`tools/recomp` übersetzt den ARM9-Code des Spiels in C++: das Hauptprogramm, ITCM, DTCM und alle
Overlays. Dieses Dokument erklärt, wie das geschieht und wie der erzeugte Code aussieht.

## Ablauf

```
config.yaml (dsd) + extract/ (ds-rom) ──config.cpp, yaml.cpp──> Module (Binärdaten, Basisadresse)
symbols.txt, relocs.txt ──config.cpp──> Funktionen, Labels, Relokationen je Modul
alle Module ──program.cpp──> zusätzliche Einsprünge (Sprünge mitten in Funktionen)
binary + Funktion ──analysis.cpp──> Code, Labels, Daten, Sprungtabellen
Analyse ──arm.cpp / thumb.cpp über emitter.cpp──> C++-Funktion(en)
alle Funktionen ──program.cpp──> gen/<modul>_NNN.cpp, gen/<modul>_table.cpp, gen/modules.cpp, gen/sources.cmake
```

```bash
build/recomp --project config/arm9/config.yaml --out gen/
```

Für Tests gibt es einen Einzelmodul-Modus:
`recomp --module NAME --binary FILE --base ADDR --symbols FILE [--relocs FILE] --out DIR`.
Dateien, deren Inhalt sich nicht geändert hat, werden nicht neu geschrieben; so baut der Compiler nach
einem erneuten Lauf nur neu, was sich wirklich geändert hat.

## Module, Relokationen und Overlays

Der DS lädt Overlays zur Laufzeit an feste Adressen nach; mehrere Overlays teilen sich denselben
Adressbereich. Ein `bl 0x020C1234` im Hauptprogramm kann deshalb je nach Spielsituation in
verschiedenen Overlays landen. dsd hält in `relocs.txt` für jeden solchen Befehl fest, wohin er zeigt:
`module:main`, `module:itcm`, `module:overlay(5)` oder `module:overlays(5,6,7)`.

- Ein Ziel mit genau einem Modul wird zum **direkten C++-Aufruf** (`f_ov005_020c1234(cpu);`).
- Ohne Relokation wird zuerst im eigenen Modul, dann in den residenten Modulen (Hauptprogramm, ITCM,
  DTCM) gesucht.
- Bei mehreren möglichen Overlays entscheidet die Runtime: `recomp::call(cpu, 0x020C1234u)`.

**Zusätzliche Einsprünge:** Springt Code in die Mitte einer anderen Funktion (oder zeigt ein dsd-Label
dorthin), bekommt diese Funktion einen weiteren Einsprungpunkt. Ihr Rumpf wird dann einmal erzeugt und
beginnt mit einem `switch` auf den Einsprung; für jeden Einsprung gibt es eine kleine C++-Funktion:

```cpp
static void f_main_02000064_body(recomp::Cpu& cpu, uint32_t entry) {
    switch (entry) {
    case 0x02000068u: goto L_02000068;
    default: break;
    }
    ...
}
void f_main_02000064(recomp::Cpu& cpu) { f_main_02000064_body(cpu, 0x02000064u); }
void f_main_02000068(recomp::Cpu& cpu) { f_main_02000064_body(cpu, 0x02000068u); }
```

Auch Sprünge über ein Register, das kurz vorher aus dem Literal-Pool geladen wurde
(`ldr r12, =0x02061128; ldr r0, =…; bx r12`), liefern so Einsprünge: `register_jump_literal` schaut bis
zu drei Befehle zurück. Neue Einsprünge machen eventuell weiteren Code erreichbar, deshalb wiederholt
`find_extra_entries` die Analyse, bis sich nichts mehr ändert.

**Gelernte Einsprünge:** Manche Einsprünge stehen nirgends: das Spiel berechnet eine Adresse mitten in
einer Funktion selbst (etwa mit `adr`) und ruft sie über ein Register auf. Dann findet der Dispatcher zur
Laufzeit keine Funktion; das Spielprogramm schreibt `missing entry: MODULE ADRESSE arm|thumb` ins Protokoll.
Das Starterprogramm trägt die Adresse in `data/learned_entries.txt` ein, übersetzt und baut neu (nur die
geänderten Dateien) und startet noch einmal. Der Recompiler liest die Datei mit `--entries`
(`apply_learned_entries`): innerhalb einer Funktion wird die Adresse ein zusätzlicher Einsprung, in einer
Lücke zwischen Funktionen beginnt dort eine neue Funktion bis zur nächsten.

**Funktionstabellen und Dispatcher:** Jedes Modul bekommt eine nach Adressen sortierte Tabelle aller
Einsprünge und eine `recomp::ModuleInfo`; `gen/modules.cpp` listet alle Module. Der Dispatcher
(`runtime/src/dispatch.cpp`) sucht darin bei Funktionszeigern und mehrdeutigen Aufrufen. Ein
Overlay-Eintrag trägt eine Prüfung: den FNV-1a-Hash der ersten Bytes ab dem Einsprung, so wie das Overlay
sie hat. Der Dispatcher nimmt den Eintrag, dessen Bytes gerade im Speicher stehen. Die Prüflänge ist
mindestens 32 Bytes und reicht so weit, dass sich alle Overlays mit Code an derselben Adresse
unterscheiden (höchstens bis zum Funktionsende). Sind zwei Funktionen bis zum Ende byte-gleich, verhalten
sie sich auch gleich.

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
| `ldr lr, =X; bx rX` | `recomp::call(cpu, ziel);` und weiter bei X (siehe unten) |
| `bx lr`, `pop {…, pc}`, `mov pc, lr` | `return;` |
| Sprungtabelle | `switch` über die Ziele, sonst `recomp::jump` |
| `ldr rX, =konstante` | Konstante direkt eingesetzt |
| Speicherzugriff | `recomp::read32(cpu, adr)` / `recomp::write16(…)` usw. |
| `swi`, `mrs`/`msr`, `mcr`/`mrc p15` | `recomp::swi`, `recomp::read_cpsr`, `recomp::cp15_write` … |

**Warum `return` bei `bx lr` stimmt:** Spielfunktionen werden als C++-Funktionen aufgerufen. Kehrt die
Spielfunktion zu ihrem Aufrufer zurück, ist das genau die Rückkehr aus der C++-Funktion. Code, der den
Rücksprung manipuliert (z. B. `longjmp`), braucht später eine Sonderbehandlung.

**Aufruf mit fester Rücksprungadresse.** Der IRQ-Handler des SDK ruft den Handler der Interruptquelle so
auf: `ldr lr, =OS_IrqHandler_ThreadSwitch; bx r0`. Der Handler kehrt mit `bx lr` in die
Thread-Umschaltung zurück, und die räumt mit `ldmfd sp!, {pc}` den Stack des IRQ-Handlers ab. Als
einfacher Sprung übersetzt, würde die Umschaltung übersprungen und der Stack bliebe ein Wort verschoben.
Setzt einer der drei Befehle vor einem Sprung über ein Register LR auf eine Konstante X
(`ldr lr, [pc, #n]`, `add/sub lr, pc, #n`), wird daraus ein Aufruf, nach dem es bei X weitergeht
(`IndirectCallTo` in `flow.hpp`). Der erzeugte Code prüft vorher, ob LR wirklich X ist, sonst bleibt es
ein Sprung:

```cpp
if (cpu.r[14] != 0x01FFD9D4u) { recomp::jump(cpu, t0); return; }
recomp::call(cpu, t0);
f_itcm_01ffd9d4(cpu);
return;
```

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
- `overlay`: ein kleines dsd-Projekt aus `tests/asm/overlay/` mit Hauptprogramm, ITCM und drei Overlays,
  von denen sich zwei die Adresse 0x02080000 teilen (ihre ersten 52 Bytes sind gleich). Der Test schreibt
  das ROM-Layout und die dsd-Konfiguration (`config.yaml`, `symbols.txt`, `relocs.txt`) selbst und ruft
  den Recompiler im Projektmodus auf. Jeder Fall läuft mit einem der beiden Overlays im Speicher. Geprüft
  werden direkte und verteilte Aufrufe, Funktionszeiger, Tail-Calls zwischen Modulen, Einsprünge mitten
  in Funktionen und dsd-Labels.

Der Harness wird mit UBSan gebaut, undefiniertes Verhalten im erzeugten Code bricht den Test also ab.

**Bekannte Abweichung:** Ein `LDR` von einer nicht durch 4 teilbaren Adresse liefert auf dem ARM946E-S
das ausgerichtete Wort, rotiert um 8 × (Adresse & 3) Bit (ARMv5). Unicorn macht stattdessen einen echten
unausgerichteten Zugriff (ARMv6). Der Recompiler folgt der Hardware (`recomp::ldr_rot`). Die Zufallstests
halten Wortzugriffe deshalb ausgerichtet.

## Noch offen

- Die CodeWarrior-Switch-Form in Thumb gezielt erkennen statt als „unaufgelöst“ zu behandeln.
- `LDM`/`STM` mit User-Bank und Ausnahme-Rücksprünge kommen nur im System-Code vor und werden mit der
  Runtime umgesetzt.
