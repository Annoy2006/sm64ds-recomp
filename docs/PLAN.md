# Plan

## Rahmen

- **Spiel:** *Super Mario 64 DS*, EU-Version (Spielcode `ASMP`), eigener Dump.
- **Ziele:** nativ spielen, Verbesserungen (Auflösung, Widescreen, 60 FPS, Gamepad/Maus), Mods über benannte
  Funktionen und Hooks, und dabei verstehen, wie statische Recompilation funktioniert.
- **Ansatz:** ähnlich wie [Egg of Time](https://github.com/power-pudu/egg-of-time), aber durchgehend in
  **C++20**: `dsd` liefert Funktionsgrenzen, ein Recompiler in C++ erzeugt C++-Code (eine Funktion je
  Spielfunktion), eine Runtime in C++ mit SDL3 bildet die Hardware nach. Gebaut wird mit CMake.

## Hardware, die das Spiel nutzt

| Teil | Was zu tun ist |
|---|---|
| ARM9 (ARMv5TE, ARM + Thumb) | statisch nach C++ übersetzen: Hauptprogramm, ITCM/DTCM, 103 Overlays |
| ARM7 (Sound, Touch, Uhr, Firmware) | zunächst HLE der IPC-Schnittstelle (PXI), nicht übersetzen |
| BIOS (`swi`) | HLE: Div, Sqrt, CpuSet, Dekompression, IntrWait, VBlankIntrWait |
| Interrupts, Timer, DMA, IPC-FIFO, Divider | auf Registerebene nachbilden |
| 2D-Engines A/B | pro Zeile in Software rendern (Menüs, unterer Bildschirm) |
| 3D-Geometrie-Engine | vollständig nachbilden: Matrizen, Licht, Polygone, Texturen |
| 3D-Rendering | zuerst in Software, in der Auflösung des DS (256×192), so nah an der Hardware wie möglich; später ein GPU-Renderer für höhere Auflösung |
| Kartenbus | Dateien und Overlays aus `rom/sm64ds.nds` lesen |

## Phasen

### 0. Grundlagen
- [x] `dsd` einrichten, ROM entpacken: das Starterprogramm (`tools/launcher`) bringt dsd mit und entpackt.
- [x] Prüfen, ob die Decomp-Konfiguration zur EU-Version passt (fxhash-Prüfsummen in `config.yaml`), sonst
      eigene mit `dsd init` erzeugen. Macht das Starterprogramm; das Ergebnis steht im Bericht.
- [x] EU-Version passt: alle 106 Module haben dieselbe Prüfsumme wie in der Decomp-Konfiguration (Bericht 0.2).
- [x] Starterprogramm: das Spiel mit geladenem Compiler (llvm-mingw) bauen und für einen Testlauf starten.

### 1. Recompiler
- [x] Konfiguration einlesen: `symbols.txt`.
- [x] Konfiguration einlesen: `relocs.txt`, `config.yaml` mit allen Modulen und Overlays, ROM-Layout von ds-rom.
- [x] Dekodierung von ARM und Thumb (ARMv5TE).
- [x] C++-Ausgabe: CPU-Kontext (`r[16]`, Flags), eine C++-Funktion je Spielfunktion, Sprünge als `goto`,
      Aufrufe direkt bzw. über Dispatch, Rücksprünge als `return`.
- [x] Sonderfälle: Sprungtabellen (beide CodeWarrior-Formen in ARM), Literal-Pools.
- [x] Sonderfälle: Sprünge in die Mitte fremder Funktionen (zusätzliche Einsprünge), dsd-Labels.
- [x] Overlay-Mehrdeutigkeit: Dispatcher mit Byte-Prüfung, Overlay-Testsuite gegen Unicorn.
- [ ] Sonderfälle: Thumb-Switch-Form gezielt erkennen.
- [x] Differenztests gegen Unicorn (zufällige Befehlsfolgen und Kontrollfluss-Tests), siehe
      [RECOMPILER.md](RECOMPILER.md).

### 2. Runtime-Grundlage
- [x] Speicherkarte: Main-RAM, ITCM, DTCM, I/O, VRAM-Bänke, Paletten, OAM (Seitentabellen).
- [x] Interrupts wie im BIOS, Timer, DMA, Divider/Sqrt, Anzeige-Timing, FIFO zum ARM7, CP15, BIOS-HLE.
- [x] Threads des Nintendo-SDK über Koroutinen; Overrides im Recompiler; `ldm`/`stm` mit `^`.
- [x] Boot-Zustand nach der Firmware nachbilden (ARM9 aus dem ROM, Header, Systemwerte), Einsprung bei `Entry`.
- [x] Kartenbus: ROM-Lesen, Card-DMA, Speicherstand.
- [x] ARM7-Seite des FIFO-Protokolls (Handshake, Touch, Uhr, Energie; Sound zunächst nur bestätigt).
- [x] Starterprogramm baut das Spiel (geladener Compiler) und startet es; Ticker-Thread im Paced-Modus.
- [x] Fehlende Einsprünge (berechnete Adressen mitten in Funktionen) im Testlauf lernen und neu bauen.
- [x] Aufrufe mit fester Rücksprungadresse (`ldr lr, =X; bx rN`, so ruft der IRQ-Handler des SDK die
      Handler der Interruptquellen auf) und Sprünge über Register mit Ziel aus dem Literal-Pool.
- [x] Touchscreen-Befehle des SDK (Stabilität, automatisches Abtasten) im ARM7-Ersatz.
- [x] Das echte Spiel im Testlauf so weit bringen, dass es seine Hauptschleife erreicht.
      Stand 0.3: Aufruf nach 0x02061128 mitten in `func_020610fc` (in 0.4 gelernt).
      Stand 0.4: beim ersten Interrupt sprang der IRQ-Handler des Spiels an der Thread-Umschaltung vorbei
      (in 0.5 behoben).
      Stand 0.5: 20 s ohne Fehler, 1197 Bilder; 1,4 MB von der Karte gelesen, Overlay 7 geladen, die Szene
      `dScDSMT_c` ruft jedes Bild ihren Grafik-Callback auf, dazwischen wartet das Spiel auf den VBlank.
- [x] Energieverwaltung: Registerabfrage (`PMi_ReadRegister`) mit Wert beantworten.
- **Meilenstein erreicht (0.5):** Die Hauptschleife des Spiels läuft.

### 3. 2D und Eingabe
- [x] 2D-Engines A und B (zeilenweise; BGs, OBJs, Fenster, Farbeffekte, Helligkeit), Tests nach GBATEK.
- [x] Fenster mit beiden Bildschirmen (SDL3), Bildschirmfotos (PNG und Textbild) im Testlauf.
- [x] Tastatur, Gamepad, Touchscreen über die Maus; das Spiel startet auch für sich (`Spielen.bat`).
- [x] Display-Capture (das Spiel schaltet es auf dem Titelbild ein; mit dem 3D-Bild in 0.7).
- [ ] Mosaik, Main-Memory-Display (bisher nicht gebraucht; das Spiel meldet es im Protokoll).
- **Meilenstein erreicht (0.6):** Titelbild ist zu sehen (unterer Bildschirm; das obere ist 3D).

### 4. 3D
- [x] Geometrie-Engine: Befehls-FIFO (gepackt, Ports, DMA), Matrixstapel, Licht, Vertices, Polygone,
      Clipping, Culling, Texturkoordinaten, Box-/Positions-/Richtungstest, Swap erst im VBlank (0.7).
- [x] Software-Renderer: alle Texturformate, Tiefe (Z/W), Transparenz, Polygon-IDs, Schatten, Nebel,
      Toon/Highlight, Kantenmarkierung, Hintergrundebene; 3D auf BG0 mit Blending (0.7).
- [x] Testlauf mit Eingaben nach Zeitplan (`--input`), um über das Titelbild hinauszukommen (0.7).
- [x] Fehlersuche für Hänger: Dateien aus dem ROM im Protokoll, Erkennen eines stehenden Bildes mit
      Threads und Anzeige-Registern, F12 im Fenster, 60-Sekunden-Testlauf mit Bildpaaren (0.8).
- [x] Hänger im Titelmenü (0.7/0.8): das SDK von SM64DS nummeriert die Sound-Befehle anders, der
      ARM7-Ersatz quittierte keine Liste; er erkennt die Nummerierung jetzt an der ersten Liste (0.9).
      Der schwarze obere Bildschirm war das Intro (0.8 zeigt danach das Titelbild auf beiden).
- [ ] Kantenglättung (Anti-Aliasing), genaue Kantenregeln der Hardware, 1-Punkt-Polygone in der Tiefe.
- [x] Höhere Auflösung: 3D in 1x bis 8x, in Bändern auf allen Kernen und neben dem Spiel; 2D-Mischung je
      3D-Pixel; Regler im Fenster (F10) mit Auto, gespeichert in `game_settings.txt` (0.12).
- [x] GPU-Renderer (OpenGL 3.3) für die großen Bilder, mit dem Software-Renderer als Rückfall; dazu
      Textur-Cache und schlankere Pixelschleife in Software, das kleine Bild nur bei Bedarf, genaue und
      seltenere Pausen beim Warten (0.18).
- **Meilenstein:** Mario läuft durch das Schloss.

### 5. ARM7 (HLE)
- [x] Sound: Nachbau des SDK-Sound-Treibers (Sequenzen, Bänke, Wellen, Hüllkurven) und der Sound-Hardware
      (16 Kanäle, Capture, Mixer), Ausgabe über SDL3 und als WAV (0.10).
- [ ] Ton am echten Spiel prüfen: Befehlsnummern von 2004, Capture „addieren“, Mikrofon.
- [ ] Touchscreen, Uhr, Firmware-Einstellungen, Energieverwaltung.
- **Meilenstein:** Das Spiel ist mit Ton durchspielbar.

### 6. Verbesserungen und Mods
- [x] Höhere Auflösung des 3D-Bildes (0.12).
- [x] Echtes Breitbild 16:9: zweite Polygonliste mit breiterem Blick, 2D in der Mitte (0.13).
- [x] Ein großes Bild, der Touchscreen klein unten rechts; nach Szene (Hook + vtable-Namen) groß in
      Menüs und Minispielen, Tab tauscht (0.13).
- [ ] Breitbild: Pop-in an den Rändern (das Spiel plant nur für 4:3), Anzeigen an den Rand rücken.
- [ ] 60 FPS.
- [x] Gamepad nach Xbox-Beschriftung (ROG Ally), Stick in acht Richtungen mit Rennen, Bedienung des
      Fensters ohne Tastatur (L3, R3, Feld mit dem Gamepad) (0.14).
- [x] Echter Analogstick (jede Richtung, stufenlos) über Hooks an der Eingabe des Spiels
      (`Stage::CheckInput`) und der Karte; Recompiler: Hooks nach dem Spielcode (`= after`) (0.15).
- [x] Kamera mit dem rechten Stick, stufenlos schnell, über die Dreh-Bits des Spiels und einen Hook um
      `dCamera_c::UpdateDefaultCamera` (0.16).
- [x] Rechter Stick hoch und runter: Zoom über den Zoom-Knopf des Spiels und Hooks um
      `daPly_c::UpdateCameraMode`, als Leiter weit, nah, Marios Augen (0.17).
- [x] Hooks: Spielfunktionen ersetzen (`= name`) oder am Anfang beobachten (`= hook name`) (0.13), nach
      dem Spielcode (`= after name`) (0.15).
- [ ] Hooks mit eigenem Code nach der Spielfunktion; bequeme Mod-Schnittstelle.

## Offene Fragen

- Wie viel der ARM7-HLE reicht? Falls zu viel, `arm7.bin` später ebenfalls übersetzen.
