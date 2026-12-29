# sm64ds-recomp

Eine **statische Recompilation** von *Super Mario 64 DS* (EU-Version) zu einem
nativen PC-Programm. Der ARM9-Maschinencode des Spiels wird vorab in C++ übersetzt und zusammen mit einer
Runtime kompiliert, die die DS-Hardware nachbildet. Recompiler, erzeugter Code und Runtime sind C++20.

> [!IMPORTANT]
> Dieses Repository enthält **kein ROM, keinen Spielcode und keine Spieldaten**. Das Spiel wird lokal aus
> dem eigenen Dump der eigenen Kartusche gebaut. Alles, was aus dem ROM entsteht (`rom/`, `extract/`,
> `config/arm9/`, `gen/`, `build/`), ist in `.gitignore` eingetragen und wird nicht weitergegeben.
>
> Inoffizielles Fan-Projekt, nicht mit Nintendo verbunden. *Unofficial fan project, not affiliated with
> or endorsed by Nintendo. No game code or data is included; it only works with a dump of your own
> cartridge.* Mehr unter [Rechtliches](#rechtliches).

## Stand

- **Recompiler (Phase 1):** liest ein ganzes dsd-Projekt (`config.yaml`: Hauptprogramm, ITCM, DTCM und
  alle Overlays mit `symbols.txt` und `relocs.txt`) samt dem von `dsd rom extract` entpackten ROM,
  analysiert jede Funktion (erreichbarer Code, Literal-Pools, Sprungtabellen, Einsprünge mitten in
  Funktionen) und übersetzt ARM- und Thumb-Befehle des ARM946E-S (ARMv5TE) in C++. Wie der erzeugte Code
  aufgebaut ist: [docs/RECOMPILER.md](docs/RECOMPILER.md).
- **Dispatcher (Runtime):** findet zur Laufzeit die Funktion zu einer Adresse (Funktionszeiger, Aufrufe
  in Overlays). Teilen sich mehrere Overlays eine Adresse, entscheidet ein Vergleich mit den Bytes im
  Speicher, welches gerade geladen ist.
- **Differenztests:** zufällige ARM- und Thumb-Befehlsfolgen, handgeschriebene Kontrollfluss-Tests und
  ein kleines Overlay-Projekt laufen recompiliert und im Emulator Unicorn (ARM926, ebenfalls ARMv5TE);
  Register, Flags und Speicher müssen übereinstimmen. Ein Standardlauf hat rund 5.600 Fälle, alle identisch.
- **Starterprogramm (`SM64DS-Recomp.exe`):** nimmt das ROM aus `config.json` oder fragt per Dateidialog, prüft den Header,
  entpackt mit dsd, vergleicht die Prüfsummen der Decomp-Konfiguration mit dem ROM (sonst `dsd init`),
  recompiliert alles nach C++, baut daraus das Spielprogramm (unter Windows mit llvm-mingw, das es einmalig
  lädt und per SHA-256 prüft), startet es für einen Testlauf und schreibt einen Bericht. Ruft das Spiel
  Code auf, den der Recompiler nicht kannte, lernt der Starter den Einsprung und baut neu. Für Windows als
  ZIP-Paket mit dsd, Konfiguration und dem Quelltext der Runtime.
- **Runtime (Phase 2, Grundlage):** Speicherkarte mit VRAM-Bänken, I/O, Interrupts wie im BIOS, Timer, DMA,
  Divider/Wurzel, Anzeige-Timing, FIFO zum ARM7, CP15, BIOS-Funktionen und die SDK-Threads auf Koroutinen;
  Start vom ROM wie nach der Firmware, Kartenbus mit Spielstand, ein Ersatz für die ARM7-Seite und der
  Spiel-Host mit Bericht. Beschrieben in [docs/RUNTIME.md](docs/RUNTIME.md).
- **Spielbar im Fenster (SDL3):** 2D- und 3D-Grafik (Prozessor oder Grafikkarte, bis 8x Auflösung, echtes
  16:9), Ton, Tastatur, Maus und Gamepad (auch ROG Ally) mit stufenlosem Stick und Kamera am rechten Stick,
  ein großes Bild mit kleinem Touchscreen oder einer Draufsicht, Texturen exportieren und ersetzen, eigene
  Modelle und Figuren (mit eigenen Bildern, folgen den Knochen des Originals), eine Challenge bei der Figur
  in der Eingangshalle (König Bob-omb ohne Schaden, mit grünen Sternen als eigener Sammlung). Programm (Englisch/Deutsch) und Spiel (EN FR DE IT ES) starten auf Englisch und sind in F10
  umstellbar; die Spielsprache startet das Spiel im selben Fenster neu. Pfad des ROMs und alle
  Einstellungen stehen in `config.json` neben dem Programm (Starter und Spiel lesen sie, F10 schreibt hinein).
- **Noch offen:** siehe [docs/RUNTIME.md](docs/RUNTIME.md), Abschnitt „Noch offen“.

## Bauen und testen

Voraussetzungen: CMake ≥ 3.20, ein C++20-Compiler (clang, GCC oder MSVC). Für die Tests zusätzlich LLVM
(`clang`, `ld.lld`, `llvm-objcopy`, `llvm-readelf`, `llvm-mc`) und Python 3.

```bash
cmake -S . -B build -G Ninja
```

```bash
cmake --build build
```

```bash
python3 -m venv .venv && .venv/bin/pip install unicorn ndspy
```

```bash
.venv/bin/python tests/difftest.py
```

`tests/difftest.py --help` zeigt die Optionen (Seed, Anzahl der Funktionen und Fälle, einzelne Suites).

Tests der Runtime:

```bash
build/runtime_tests
```

```bash
.venv/bin/python tests/runtime_asm_test.py
```

```bash
.venv/bin/python tests/rom_boot_test.py
```

Tests des Starterprogramms (brauchen dsd, das `tools/fetch_dsd.py` in einer festen Version nach
`tools/bin/` lädt):

```bash
python3 tools/fetch_dsd.py
```

```bash
.venv/bin/python tests/launcher_test.py
```

Das Starterprogramm baut ein Test-Spiel und startet es (mit `MINGW_CXX=<Pfad zu x86_64-w64-mingw32-clang++>`
zusätzlich als Windows-Programm):

```bash
.venv/bin/python tests/launcher_build_test.py
```

## Windows-Paket bauen

Mit MinGW-w64 (z. B. unter Linux: Paket `g++-mingw-w64-x86-64-posix`). Das Skript baut
`SM64DS-Recomp.exe`, lädt dsd und die Decomp-Konfiguration in festen Versionen und packt alles nach
`dist/SM64DS-Recomp-<version>-windows.zip`:

```bash
python3 tools/package_kit.py
```

## Aufbau

| Ordner | Inhalt |
|---|---|
| `rom/` | dein ROM-Dump (`sm64ds.nds`), nur lokal |
| `tools/recomp/` | der Recompiler (C++): ARM/Thumb-Maschinencode → C++ |
| `tools/launcher/` | das Starterprogramm `SM64DS-Recomp.exe` (Dateidialog, dsd, Prüfung, Recompilation, Bauen, Testlauf, Bericht) |
| `tools/package_kit.py`, `tools/fetch_dsd.py`, `cmake/` | Windows-Paket bauen (MinGW-w64), dsd laden |
| `runtime/` | die Runtime (C++): Schnittstelle zum erzeugten Code in `runtime/include/recomp/`, Hardware, Start vom ROM, ARM7-Ersatz und Spiel-Host in `runtime/src/` |
| `tests/` | Differenztests gegen Unicorn, Tests der Runtime und des Starterprogramms |
| `config/` | Funktionsgrenzen und Symbole für den Recompiler (lokal erzeugt bzw. geholt) |
| `docs/` | Plan und Designnotizen |

## Pipeline

Das Starterprogramm führt alle Schritte aus und startet das Ergebnis für einen Testlauf.

```
dein ROM ──dsd rom extract──> data/extract/   (ARM9, Overlays, ITCM/DTCM, Dateien)
         Prüfsummen ok? ja: Decomp-Konfiguration, nein: dsd init ──> data/config/arm9/
extract + Konfiguration ──Recompiler──> data/gen/*.cpp   (eine C++-Funktion je Spielfunktion)
data/gen/*.cpp + runtime/src/*.cpp ──Compiler──> data/build/SM64DS-Game   (das Spiel als natives Programm)
```

Details und Reihenfolge: [docs/PLAN.md](docs/PLAN.md).

## Rechtliches

- SM64DS-Recomp ist ein inoffizielles Fan-Projekt. Es ist nicht mit Nintendo verbunden und wird von
  Nintendo weder unterstützt noch geprüft.
- „Super Mario 64 DS“, „Nintendo DS“, „Nintendo“ und die Namen und Figuren des Spiels sind Marken von
  Nintendo. Sie stehen hier nur, um zu sagen, mit welchem Spiel das Programm arbeitet.
- Repository und Paket enthalten kein Spiel und nichts daraus: keinen Code, keine Grafik, keine Musik und
  keine anderen Daten von Nintendo. Das Programm arbeitet nur mit einem Dump der eigenen Kartusche. ROMs
  aus dem Internet gehören nicht dazu.
- Alles, was das Programm aus dem ROM macht (entpackte Dateien, übersetzter Code, das gebaute Spiel,
  exportierte Texturen und Modelle, Bildschirmfotos, Spielstände), ist urheberrechtlich geschützt und nur
  für den eigenen Gebrauch. Es darf nicht weitergegeben oder hochgeladen werden, auch nicht in Issues oder
  Pull Requests. Dasselbe gilt für Modelle oder Bilder aus anderen Spielen.
- Kein Geld: Das Projekt ist kostenlos und nimmt keine Spenden an.
- Der Code und die Doku dieses Repositorys stehen unter der [MIT-Lizenz](LICENSE). Fremde Teile des
  Windows-Pakets haben ihre eigenen Lizenzen (Ordner `licenses/` im Paket): SDL3 (zlib), dsd (MIT) und die
  Konfiguration des SM64DS-Decomp-Projekts (MIT). Ohne Gewähr, Nutzung auf eigenes Risiko.
- Das ist keine Rechtsberatung. Wie weit Dumps, Recompilation und eigene Änderungen erlaubt sind, hängt vom
  Land ab.

*English:* SM64DS-Recomp is an unofficial fan project, not affiliated with or endorsed by Nintendo.
"Super Mario 64 DS" and related names are trademarks of Nintendo. This repository and its packages contain
no game code or data; the program only works with a dump of your own cartridge. Everything it makes from
the ROM is copyrighted and only for your own use: do not share or upload it. The project's own code is
under the MIT license; third-party parts keep their licenses. No warranty; not legal advice.

## Vorbilder und Quellen

- [Egg of Time](https://github.com/power-pudu/egg-of-time): statische Recompilation von *Chrono Trigger DS*
  (MIT). Vorbild für Pipeline, Codemodell und Runtime.
- [sm64ds-decomp](https://github.com/tangOS-decomps/sm64ds-decomp): Decompilation von *Super Mario 64 DS*
  (MIT). Liefert dsd-Konfiguration mit Funktionsgrenzen und Namen.
- [dsd](https://github.com/AetiasHax/ds-decomp): DS-Decomp-Toolkit zum Entpacken und Analysieren.
- [pokediamond](https://github.com/pret/pokediamond): Decompilation mit dem Nintendo-SDK im Quelltext;
  Referenz für die FIFO-Protokolle zwischen ARM9 und ARM7 (nur gelesen, nichts übernommen).
- [llvm-mingw](https://github.com/mstorsjo/llvm-mingw): der Compiler, den das Starterprogramm unter
  Windows lädt.
