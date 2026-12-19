# sm64ds-recomp

Ein privates Experiment: eine **statische Recompilation** von *Super Mario 64 DS* (EU-Version) zu einem
nativen PC-Programm. Der ARM9-Maschinencode des Spiels wird vorab in C++ übersetzt und zusammen mit einer
Runtime kompiliert, die die DS-Hardware nachbildet. Recompiler, erzeugter Code und Runtime sind C++20.

> [!IMPORTANT]
> Dieses Repository enthält **kein ROM, keinen Spielcode und keine Spieldaten**. Das Spiel wird lokal aus
> dem eigenen Dump der eigenen Kartusche gebaut. Alles, was aus dem ROM entsteht (`rom/`, `extract/`,
> `config/arm9/`, `gen/`, `build/`), ist in `.gitignore` eingetragen und wird nicht weitergegeben.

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
- **Noch nicht:** die Runtime für Hardware, Grafik und Sound, das Entpacken des ROMs mit dsd und das
  Starterprogramm, das nach dem ROM fragt.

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
python3 -m venv .venv && .venv/bin/pip install unicorn
```

```bash
.venv/bin/python tests/difftest.py
```

`tests/difftest.py --help` zeigt die Optionen (Seed, Anzahl der Funktionen und Fälle, einzelne Suites).

## Aufbau

| Ordner | Inhalt |
|---|---|
| `rom/` | dein ROM-Dump (`sm64ds.nds`), nur lokal |
| `tools/recomp/` | der Recompiler (C++): ARM/Thumb-Maschinencode → C++ |
| `runtime/` | die Runtime (C++): Speicher, Interrupts, DMA, 2D/3D-Grafik, Sound, Eingabe; bisher die Schnittstelle `runtime/include/recomp/` und der Dispatcher `runtime/src/dispatch.cpp` |
| `tests/` | Differenztests gegen Unicorn |
| `config/` | Funktionsgrenzen und Symbole für den Recompiler (lokal erzeugt bzw. geholt) |
| `docs/` | Plan und Designnotizen |

## Pipeline (geplant)

```
rom/sm64ds.nds ──dsd rom extract──> extract/        (ARM9, Overlays, ITCM/DTCM, Dateien)
               ──dsd init/delink──> config/arm9/    (Funktionsgrenzen, ARM/Thumb, Relokationen)
extract/ + config/ ──tools/recomp──> gen/*.cpp       (eine C++-Funktion je Spielfunktion)
gen/*.cpp + runtime/*.cpp ──CMake──> sm64ds-recomp (natives Programm)
```

Details und Reihenfolge: [docs/PLAN.md](docs/PLAN.md).

## Vorbilder und Quellen

- [Egg of Time](https://github.com/power-pudu/egg-of-time): statische Recompilation von *Chrono Trigger DS*
  (MIT). Vorbild für Pipeline, Codemodell und Runtime.
- [sm64ds-decomp](https://github.com/tangOS-decomps/sm64ds-decomp): Decompilation von *Super Mario 64 DS*
  (MIT). Liefert dsd-Konfiguration mit Funktionsgrenzen und Namen.
- [dsd](https://github.com/AetiasHax/ds-decomp): DS-Decomp-Toolkit zum Entpacken und Analysieren.
