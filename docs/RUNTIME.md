# Die Runtime

`runtime/` bildet die DS-Hardware nach, auf der der recompilierte Spielcode läuft: Speicher, Interrupts,
Zeit, die Hardware-Einheiten des ARM9, das BIOS und die Threads des Nintendo-SDK. Grafik, Sound, die ARM7-
Seite und der Start vom ROM kommen als Nächstes (siehe unten). Grundlage der Hardware-Details ist GBATEK;
Aufbau und mehrere Entscheidungen folgen Egg of Time (Chrono Trigger DS), das die Ansätze an einem
NitroSDK-Spiel erprobt hat.

## Aufbau

| Datei | Inhalt |
|---|---|
| `include/recomp/ops.hpp` | Schnittstelle zum erzeugten Code, mit dem schnellen Speicherpfad |
| `include/recomp/dispatch.hpp`, `src/dispatch.cpp` | Dispatcher: Funktion zu einer Adresse, Overlay-Prüfung |
| `src/memory.*` | Speicherkarte, Seitentabellen, VRAM-Bänke |
| `src/io.*` | I/O-Register, verteilt auf die Einheiten |
| `src/sched.cpp` | Zeit, Ereignisse, Anzeige-Timing, Warten auf Interrupts |
| `src/irq.cpp` | IME/IE/IF, CPU-Modi mit Bank-Registern, Interrupt-Eintritt wie im BIOS |
| `src/timers.cpp`, `src/dma.cpp`, `src/math.cpp`, `src/pxi.*` | Timer, DMA, Divider/Wurzel, FIFO zum ARM7 |
| `src/cpu.cpp` | CP15, Poll-Punkte, Fehler |
| `src/bios.cpp` | BIOS-Funktionen (SWI) |
| `src/threads.*`, `src/coroutine*` | SDK-Threads auf Koroutinen |

## Speicher

Der erzeugte Code liest und schreibt über `recomp::read32` & Co. Diese Funktionen sind inline und
schauen in eine Seitentabelle mit 16-KiB-Seiten über den ganzen Adressraum: Ist die Seite gewöhnlicher
Speicher, zeigt der Eintrag direkt auf die Bytes (ein Tabellenzugriff, ein `memcpy`). Alles andere geht
über den langsamen Pfad der Runtime: I/O, Paletten und OAM (2 KiB, gespiegelt), VRAM-Seiten, auf die
zwei Bänke gelegt sind (die Hardware verodert sie beim Lesen), und alles Unbelegte. Bytezugriffe zum
Schreiben haben eine eigene Tabelle, denn der ARM9 ignoriert sie bei VRAM, Paletten und OAM.

- **Haupt-RAM** (4 MiB ab 0x02000000, gespiegelt bis 0x02FFFFFF), **ITCM** und **DTCM** nach den
  CP15-Einstellungen (die TCMs haben Vorrang; ITCM vor DTCM), **geteiltes WRAM** nach WRAMCNT.
- **VRAM:** Jede der neun Bänke A–I erscheint je nach VRAMCNT in einer „Sicht“: BG/OBJ der Engines A
  und B, LCDC, Texturen, Texturpaletten, erweiterte Paletten. Die Tabelle folgt GBATEK „DS Memory
  Control – VRAM“. Die Grafik-Engines lesen später über dieselben Sichten (`view_read16`, `view_pointer`).
- **DMA und Kartenbus** sehen die TCMs nicht: Sie nutzen eine eigene Tabelle ohne TCM.

## Zeit

Gezählt wird in Takten des 33,514-MHz-Bustakts; ein Bild hat 263 Zeilen zu je 2130 Takten. Die Zeit
läuft nicht von selbst, sondern rückt vor, wenn der Code die Runtime erreicht:

- an **Poll-Punkten** (`RECOMP_POLL` vor Rückwärtssprüngen und berechneten Sprüngen),
- beim **Lesen zeitabhängiger Register** (VCOUNT, DISPSTAT, Timer), damit Warteschleifen darauf
  fortschreiten,
- beim **Warten** (BIOS-Waits, CP15 Wait for Interrupt): Dann springt die Zeit zum nächsten Ereignis.

Im Modus `Virtual` (Tests) ist das vollständig deterministisch. Im Modus `Paced` (Spiel) wird die
emulierte Zeit zusätzlich an die Uhr des Rechners gebunden: Waits schlafen, bis die Uhr aufgeholt hat,
und Poll-Punkte holen die Zeit der Uhr nach, sodass das Spiel mit 60 Bildern pro Sekunde läuft.
Ereignisse sind der Zeilenbeginn (VCOUNT, VBlank in Zeile 192, VCount-Treffer), der HBlank und die
Timer-Überläufe; Timerstände werden beim Lesen aus der Zeit berechnet.

## Interrupts

`raise_irq` setzt Bits in IF und fordert einen Poll an. Genommen wird ein Interrupt, wenn IME, IE & IF
und das I-Bit im CPSR es erlauben: am nächsten Poll-Punkt, sofort wenn Code Interrupts freigibt
(`msr cpsr`, IME, IE) und beim Warten. Der Eintritt macht, was das BIOS macht: Wechsel in den IRQ-Modus
mit dessen Bank-Registern, SPSR = altes CPSR, die Register r0–r3, r12 und lr als Stackrahmen auf den
IRQ-Stack, Aufruf des Handlers aus DTCM+0x3FFC, danach Rahmen zurück und CPSR aus dem SPSR. Solange noch
Interrupts anstehen, wird der Handler erneut aufgerufen (der SDK-Handler bedient eine Quelle pro Aufruf).

## BIOS

`swi` bildet die BIOS-Funktionen des ARM9 nach: IntrWait und VBlankIntrWait (setzen IME, nehmen
Interrupts auch bei gesetztem CPSR.I, warten auf die Prüf-Flags in DTCM+0x3FF8, die der SDK-Handler setzt),
Halt, WaitByLoop, Div, Sqrt, CpuSet, CpuFastSet, GetCRC16, BitUnPack und die Entpacker für LZ77, Huffman,
RLE und Diff, auch in den Varianten, die ihre Daten über Funktionen des Spiels lesen (Callbacks). Wie das
DS-BIOS lehnen die Entpacker Quellen unter 0x02000000 ab.

## Threads

Das SDK wechselt Threads auf zwei Wegen: `OS_RescheduleThread` sichert die Register mit `OS_SaveContext`
und lädt die eines anderen Threads mit `OS_LoadContext`; und am Ende eines Interrupts tauscht der
IRQ-Handler die Register des unterbrochenen Threads (im BIOS-Stackrahmen und in der User-Bank) gegen die
des nächsten, sodass der Rücksprung des BIOS im anderen Thread landet. Recompilierter Code kann nicht in
die Mitte des C++-Aufrufstapels eines anderen Threads springen. Deshalb läuft jeder Spiel-Thread auf einer
eigenen Koroutine (Windows: Fibers, sonst ucontext), und die Adresse, an der ein Thread weiterläuft, ist
ein **Marker**, der seine Koroutine benennt (0xFFFE0000 + 16 × Nummer):

- `hle_save_context` ersetzt `OS_SaveContext` (im Decomp `ARMSaveContext`, `config/overrides.txt`) und
  speichert den Marker als gesicherten PC; der Interrupt-Eintritt nimmt den Marker als Rücksprungadresse.
- Wo Code an einem Marker weiterlaufen würde (`hle_load_context`, Rücksprung aus dem Interrupt,
  Ausnahme-Rücksprung), wechselt die Runtime zu dieser Koroutine. An einer Adresse, die kein Marker ist
  (ein Thread, der noch nie lief), startet sie eine neue Koroutine.
- Der Thread-Wechsel des SDK am Ende eines Interrupts läuft dabei als ganz normaler recompilierter Code:
  Der Recompiler übersetzt dafür `ldm`/`stm` mit `^` (r13/r14 der User-Bank).

**Overrides:** `config/overrides.txt` ersetzt Funktionen des Spiels nach Namen (aus der Decomp-
Konfiguration) oder Adresse durch Funktionen der Runtime; der Recompiler erzeugt dann nur einen Aufruf.

## Tests

- `build/runtime_tests`: Unit-Tests für Speicherkarte, VRAM-Zuordnung, Divider, Wurzel, Timer,
  Anzeige-Timing, DMA, FIFO, Interrupt-Eintritt, CP15 und BIOS (LZ77-Daten von ndspy).
- `tests/runtime_asm_test.py`: zwei Assemblerprogramme, recompiliert und auf der Runtime ausgeführt.
  `boot.s` macht, was ein SDK-Spiel beim Start macht (CP15, IRQ-Stack und -Handler, Warteschleife auf
  einen Zähler aus dem Handler, BIOS-Waits aus ARM und Thumb, Divider, Wurzel, DMA, Timer). `threads.s`
  ist ein kleines SDK-Thread-System: drei Threads (einer in Thumb), erst abwechselnd über
  `ARMSaveContext`/`ARMRestoreContext`, dann per Timer-Interrupt unterbrochen.
- Die Differenztests (`tests/difftest.py`) laufen auf dem Speichersystem der Runtime.

## Noch offen

- **Start vom ROM:** ARM9-Programm aus dem `.nds` laden (komprimiert, wie die Firmware es lässt; der
  recompilierte crt0 entpackt es selbst), Header-Kopie bei 0x027FFE00, Systemwerte der Firmware.
- **Kartenbus:** ROM-Lesen (Befehl B7), Card-DMA, Speicherstand (EEPROM/Flash).
- **ARM7:** Nachbildung der ARM7-Seite des FIFO-Protokolls (Handshake, Touchscreen, Uhr, Energie, Sound).
- **Grafik:** 2D-Engines, 3D-Geometrie und -Renderer, SDL3-Fenster, Eingabe.
- **Paced-Modus:** ein Ticker-Thread, der regelmäßig Polls anfordert.
