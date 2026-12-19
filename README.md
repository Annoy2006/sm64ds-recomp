# sm64ds-recomp

Ein privates Experiment: eine **statische Recompilation** von *Super Mario 64 DS* (EU-Version) zu einem
nativen PC-Programm. Der ARM9-Maschinencode des Spiels wird vorab in C übersetzt und zusammen mit einer
Runtime kompiliert, die die DS-Hardware nachbildet.

> [!IMPORTANT]
> Dieses Repository enthält **kein ROM, keinen Spielcode und keine Spieldaten**. Das Spiel wird lokal aus
> dem eigenen Dump der eigenen Kartusche gebaut. Alles, was aus dem ROM entsteht (`rom/`, `extract/`,
> `config/arm9/`, `gen/`, `build/`), ist in `.gitignore` eingetragen und wird nicht weitergegeben.

## Stand

Projektgerüst angelegt. Noch kein Code.

## Aufbau

| Ordner | Inhalt |
|---|---|
| `rom/` | dein ROM-Dump (`sm64ds.nds`), nur lokal |
| `tools/recomp/` | der Recompiler: ARM/Thumb-Maschinencode → C |
| `runtime/` | die Runtime in C: Speicher, Interrupts, DMA, 2D/3D-Grafik, Sound, Eingabe |
| `config/` | Funktionsgrenzen und Symbole für den Recompiler (lokal erzeugt bzw. geholt) |
| `docs/` | Plan und Designnotizen |

## Pipeline (geplant)

```
rom/sm64ds.nds ──dsd rom extract──> extract/        (ARM9, Overlays, ITCM/DTCM, Dateien)
               ──dsd init/delink──> config/arm9/    (Funktionsgrenzen, ARM/Thumb, Relokationen)
extract/ + config/ ──tools/recomp──> gen/*.c         (eine C-Funktion je Spielfunktion)
gen/*.c + runtime/*.c ──CMake + clang──> sm64ds-recomp (natives Programm)
```

Details und Reihenfolge: [docs/PLAN.md](docs/PLAN.md).

## Vorbilder und Quellen

- [Egg of Time](https://github.com/power-pudu/egg-of-time): statische Recompilation von *Chrono Trigger DS*
  (MIT). Vorbild für Pipeline, Codemodell und Runtime.
- [sm64ds-decomp](https://github.com/tangOS-decomps/sm64ds-decomp): Decompilation von *Super Mario 64 DS*
  (MIT). Liefert dsd-Konfiguration mit Funktionsgrenzen und Namen.
- [dsd](https://github.com/AetiasHax/ds-decomp): DS-Decomp-Toolkit zum Entpacken und Analysieren.
