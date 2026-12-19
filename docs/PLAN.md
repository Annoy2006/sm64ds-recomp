# Plan

## Rahmen

- **Spiel:** *Super Mario 64 DS*, EU-Version (Spielcode `ASMP`), eigener Dump.
- **Ziele:** nativ spielen, Verbesserungen (Auflösung, Widescreen, 60 FPS, Gamepad/Maus), Mods über benannte
  Funktionen und Hooks, und dabei verstehen, wie statische Recompilation funktioniert.
- **Ansatz:** wie [Egg of Time](https://github.com/power-pudu/egg-of-time): `dsd` liefert Funktionsgrenzen,
  ein Python-Recompiler erzeugt C11, eine Runtime in C11 mit SDL3 bildet die Hardware nach.

## Hardware, die das Spiel nutzt

| Teil | Was zu tun ist |
|---|---|
| ARM9 (ARMv5TE, ARM + Thumb) | statisch nach C übersetzen: Hauptprogramm, ITCM/DTCM, 103 Overlays |
| ARM7 (Sound, Touch, Uhr, Firmware) | zunächst HLE der IPC-Schnittstelle (PXI), nicht übersetzen |
| BIOS (`swi`) | HLE: Div, Sqrt, CpuSet, Dekompression, IntrWait, VBlankIntrWait |
| Interrupts, Timer, DMA, IPC-FIFO, Divider | auf Registerebene nachbilden |
| 2D-Engines A/B | pro Zeile in Software rendern (Menüs, unterer Bildschirm) |
| 3D-Geometrie-Engine | vollständig nachbilden: Matrizen, Licht, Polygone, Texturen |
| 3D-Rendering | eigener OpenGL-Renderer, höher auflösend als 256×192 |
| Kartenbus | Dateien und Overlays aus `rom/sm64ds.nds` lesen |

## Phasen

### 0. Grundlagen
- [ ] `dsd` einrichten, ROM entpacken (`extract/`).
- [ ] Prüfen, ob die Decomp-Konfiguration zur EU-Version passt (Prüfsummen in `config.yaml`), sonst eigene
      mit `dsd init` erzeugen und Namen übertragen (siehe `config/README.md`).

### 1. Recompiler
- [ ] Konfiguration einlesen: `symbols.txt`, `relocs.txt`, Overlays.
- [ ] Disassembler für ARM und Thumb (ARMv5TE).
- [ ] C-Ausgabe: CPU-Kontext (`r[16]`, Flags, CPSR, Bankregister), eine C-Funktion je Spielfunktion,
      Sprünge als `goto`, Aufrufe direkt bzw. über Dispatch, Rücksprünge als `return`.
- [ ] Sonderfälle: Sprungtabellen, Literal-Pools, Sprünge in fremde Funktionen, Overlay-Mehrdeutigkeit.
- [ ] Test mit einem selbst kompilierten DS-Homebrew-Programm.

### 2. Runtime-Grundlage
- [ ] Speicherkarte: Main-RAM, ITCM, DTCM, I/O, VRAM, Paletten, OAM.
- [ ] Boot-Zustand nach der Firmware nachbilden, Einsprung bei `Entry`.
- [ ] Interrupts, Timer, DMA, Divider/Sqrt, BIOS-HLE.
- [ ] Threads des Nintendo-SDK über Koroutinen.
- **Meilenstein:** Die Hauptschleife des Spiels läuft.

### 3. 2D und Eingabe
- [ ] 2D-Engines A und B, Fenster mit beiden Bildschirmen (SDL3).
- [ ] Tasten, Touchscreen über die Maus.
- **Meilenstein:** Titelbild und Menüs sind zu sehen.

### 4. 3D
- [ ] Geometrie-Engine: Befehls-FIFO, Matrixstapel, Licht, Vertices, Polygone, Texturkoordinaten.
- [ ] Renderer (OpenGL): Texturen, Transparenz, Nebel, Toon/Highlight, Kantenmarkierung, Polygon-IDs.
- **Meilenstein:** Mario läuft durch das Schloss.

### 5. ARM7 (HLE)
- [ ] Sound: SDAT/SSEQ-Wiedergabe nach den Befehlen des Spiels.
- [ ] Touchscreen, Uhr, Firmware-Einstellungen, Energieverwaltung.
- **Meilenstein:** Das Spiel ist mit Ton durchspielbar.

### 6. Verbesserungen und Mods
- [ ] Höhere Auflösung, Widescreen (über die Kamera-Funktionen), 60 FPS.
- [ ] Gamepad mit Analogstick, freie Kamera.
- [ ] Hooks: Spielfunktionen durch eigene C-Funktionen ersetzen oder umschließen.

## Offene Fragen

- Für welche Region ist die Konfiguration des Decomp-Projekts? Klären wir mit dem ROM.
- Wie viel der ARM7-HLE reicht? Falls zu viel, `arm7.bin` später ebenfalls übersetzen.
