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
| `src/gpu2d.*` | 2D-Engines A und B, zeilenweise; Display-Capture; die fertigen Bildschirme |
| `src/gpu3d.*` | 3D-Geometrie-Engine: Befehls-FIFO, Matrizen, Licht, Polygonliste |
| `src/render3d.cpp` | 3D-Renderer in Software: Rasterung, Texturen, Tiefe, Transparenz, Nebel, Kanten |
| `src/render3d_tex.hpp` | Texturen beider Renderer: Lesen aller Formate, Cache der entschlüsselten Texturen |
| `src/render3d_gl.*` | 3D-Renderer auf der Grafikkarte (OpenGL 3.3) für die großen Bilder |
| `src/vram_reader.hpp` | Lesen aus einer VRAM-Ansicht (Kacheln, Texturen, Paletten) |
| `src/png.*` | Bildschirmfotos (PNG) und Textbild für den Bericht |
| `src/snd_driver.*` | Nachbau des Sound-Treibers des ARM7: Befehle, Sequenzen, Instrumente, Hüllkurven |
| `src/spu.*` | Sound-Hardware: 16 Kanäle (PCM8/16, IMA-ADPCM, PSG, Rauschen), Capture, Mixer, WAV |
| `src/frontend*`, `src/input.cpp` | Fenster mit SDL3, Tastatur, Gamepad, Maus als Touchscreen |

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
und Poll-Punkte holen die Zeit der Uhr nach, sodass das Spiel mit 60 Bildern pro Sekunde läuft. Geschlafen
wird erst, wenn das Spiel eine Millisekunde voraus ist, dann alles auf einmal (vorher schlief es fast jede
zweite Zeile ein paar Mikrosekunden: tausende Pausen pro Sekunde; im Leerlauf kostet es jetzt etwa ein
Viertel). `host_sleep_ns` nimmt unter Windows einen hochauflösenden Waitable Timer, denn
`std::this_thread::sleep_for` rundet dort auf ganze Millisekunden des System-Timers (bis 15,6 ms).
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

## Start vom ROM

`rom.cpp` lädt die `.nds`-Datei und stellt den Zustand her, den die Firmware beim Start hinterlässt
(`firmware_boot`):

- Header-Kopie bei 0x027FFE00, ARM9-Programm aus dem ROM an seine Ladeadresse. Es bleibt komprimiert,
  wie die Firmware es lädt: der recompilierte Startcode des Spiels entpackt es selbst und kopiert ITCM
  und DTCM. Danach stimmt der Speicher mit dem entpackten `arm9.bin` überein, aus dem der Code übersetzt ist.
- Ist die Secure Area verschlüsselt (sie beginnt dann nicht mit 0xE7FFDEFF), kommen die ersten 0x800 Bytes
  aus dem entschlüsselten `arm9.bin`, das dsd beim Entpacken geschrieben hat.
- Systemwerte: Chip-ID der Karte (0x027FF800/0x027FFC00), Boot-Flag, Benutzereinstellungen der Firmware
  bei 0x027FFC80 (Sprache: Englisch, mit `--game-language` eine andere; Name, Touch-Kalibrierung),
  MAC-Adresse, Stack-Zeiger.
- Danach springt der Host zum Einsprung des ARM9 (`Entry`, 0x02004800 bei SM64DS).

## Kartenbus

`card.cpp` bildet die Register 0x040001A0–0x040001BF und den Datenport 0x04100010 nach:

- Befehl B7 liest 0x200 Bytes aus dem ROM (Adressen unter 0x8000 wie bei der echten Karte umgelenkt),
  B8 liefert die Chip-ID. Das Wort steht nach jedem Lesen bereit; ist ein Card-DMA eingerichtet, läuft
  er sofort durch. Am Ende kommt der Interrupt 19, wenn das Spiel ihn eingeschaltet hat.
- Spielstand: Das Spiel fordert ihn über den ARM7 an (siehe unten). Die Datei (`data\saves\ASMP.sav`)
  wird beim ersten Zugriff in der vom Spiel genannten Größe angelegt (leer = 0xFF) und nach jeder
  Änderung über eine temporäre Datei ersetzt, damit ein Absturz sie nicht halb geschrieben zurücklässt.

## ARM7-Ersatz

Der ARM7 des DS wird nicht übersetzt, sondern in `arm7.cpp` nachgebildet: er antwortet auf die Nachrichten,
die das Spiel über den FIFO schickt, so wie es der ARM7-Code des Nintendo-SDK tun würde.

- Handshake von `PXI_InitFifo` (der ARM7 zählt von 7 herunter), Liste der bedienten Kanäle bei 0x027FFF8C.
- Uhr (Datum und Uhrzeit des PCs), Touchscreen, Energieverwaltung, Mikrofon, NVRAM: Antworten im
  SPI-Format des SDK; Touch und Mikrofon liefern vorerst „nicht berührt“ bzw. Stille.
- Touchscreen wie `TP.c` des SDK: einmal abtasten, Stabilität einstellen, automatisches Abtasten an und
  aus (dann pro Bild die eingestellte Zahl an Meldungen mit dem aktuellen Wert bei 0x027FFFAA);
  doppeltes An- oder Ausschalten beantwortet der ARM7 mit „unzulässiger Zustand“.
- Karte: Identifizieren, Lesen, Schreiben, Prüfen und Löschen des Spielstands.
- Sound: Befehlslisten werden ausgeführt (siehe „Ton“) und quittiert (`finishCommandTag`), Alarme kommen im
  eingestellten Takt. Die Nummern der Sound-Befehle hängen von der SDK-Version ab (später kamen
  Befehle mitten in die Liste): `SHARED_WORK` ist 29 im SDK ab etwa 2006, 27 im SDK von 2005 und 25 in dem
  von SM64DS (2004). Die erste Liste eines Spiels ist immer `SHARED_WORK` allein; ihre Nummer bestimmt,
  welche Nummern Timer und Alarme haben, und das Protokoll nennt sie (`arm7: sound shared work at ...`).
  Ohne die Arbeitsfläche quittierte 0.8 bei SM64DS keine Liste; nach 256 Befehlen wartete das Spiel auf
  freie Befehle und blieb im Titelmenü stehen.
- In jedem VBlank: Zähler bei 0x027FFC3C, Tasten X/Y und Klappe bei 0x027FFFA8.

Unbekannte Anfragen werden protokolliert (je Kanal die ersten zwölf), damit der Testlauf zeigt, was fehlt.

## 2D-Grafik

`gpu2d.cpp` zeichnet die beiden 2D-Engines Zeile für Zeile in der HBlank jeder sichtbaren Zeile, wie die
Hardware: Registeränderungen mitten im Bild (HBlank-DMA, Interrupts) wirken ab der Zeile, in der sie
geschehen. Zu Beginn der VBlank kopiert `gpu2d_vblank` beide Ausgaben nach `screens` (oben, unten; Bit 15 von
POWCNT1 tauscht die Engines). Nach GBATEK "DS Video":

- BGs: Text (4 und 8 bpp, erweiterte Paletten, Spiegeln, Scrollen, große Karten), Affin, erweitert (affine
  16-Bit-Karten, 256-Farben- und Direktfarben-Bitmaps) und große Bitmaps; die internen Referenzpunkte
  wachsen je Zeile um PB/PD und werden zu Bildbeginn und nach einem Schreibzugriff neu geladen.
- OBJs: 16 und 256 Farben, erweiterte Paletten, 1D/2D-Zuordnung, Bitmap-OBJs, affine und doppelt große
  OBJs, OBJ-Fenster, halbtransparente OBJs.
- Fenster 0/1/OBJ, Alpha-Blending, Aufhellen, Abdunkeln, Master-Helligkeit (auf 6 Bit je Kanal).
- Anzeigemodi: aus (weiß), normal, VRAM-Anzeige eines Bankes. Main-Memory-Display meldet das Protokoll
  einmal; Mosaik fehlt noch.
- Die 3D-Ebene: BG0 von Engine A im 3D-Modus (DISPCNT Bit 3) zeigt das Bild des 3D-Renderers, mit dem
  horizontalen Scrollen von BG0. Liegt ein halbtransparentes 3D-Pixel über einem zweiten Ziel des
  Blendings, mischt es mit seinem eigenen Alpha.
- Display-Capture (DISPCAPCNT): beginnt in Zeile 0, wenn Bit 31 gesetzt ist, und löscht es am Ende; Größen
  128x128 bis 256x192; Quelle A ist das fertige Bild oder nur 3D, Quelle B eine VRAM-Bank; beide gemischt
  mit EVA/EVB. Geschrieben wird nur in eine Bank, die der CPU zugeordnet ist (LCDC).

Geschwindigkeit: Die Zeiger auf die VRAM-Bänke werden nur neu bestimmt, wenn sich die Zuordnung ändert
(`mem.view_generation`); normale OBJs lesen eine Kachelzeile auf einmal; die Farbumrechnung mit Helligkeit
ist eine Tabelle (je Helligkeitsstufe eine, 33 im Cache, `screen_lut`). Seit 0.19:

- Text-BGs: Die Palette einer Zeile wird einmal zur fertigen Tabelle (16 Bänke zu 16 Farben, Eintrag 0
  durchsichtig; die 256-Farben-Tabelle erst bei Bedarf, `bg_table16`/`bg_table256`), die Kacheln der Zeile
  (33) ganz dekodiert und dann ab der Feinverschiebung kopiert; eine 4-bpp-Kachelzeile ist ein Wort
  (`ViewReader::span`, mit Rückfall für Bänke ohne Zeiger).
- Ebenen-Auswahl: statt je Pixel die beiden obersten Ebenen zu suchen, malt die Engine die Ebenen von
  hinten nach vorn in drei Stapel (oberste, zweite, dritte; Farbe und Ebene); jede Ebene ist eine Schleife
  über 256 Pixel ohne Sprünge, die der Compiler vektorisiert (SSE2). Die dritte braucht die Aufzeichnung
  für das große Bild: ist BG0 (3D) dort nur „da“, weil das kleine 3D-Bild nicht gezeichnet wurde, kommt die
  Ebene darunter nach oben. Zeilen ohne Farbeffekte überspringen die Effektprüfung.
- Zufällige Szenen (alle Arten von BGs und OBJs, Fenster, Effekte, Helligkeit, mit und ohne Aufzeichnung)
  ergeben bitgenau dieselben Bilder wie vorher.

Ein extremer Fall (beide Engines mit 4 BGs und 128 OBJs von 64x64) braucht hier etwa 3 ms je Bild.

`png.cpp` schreibt Bildschirmfotos (beide Bildschirme untereinander, 256x384) als PNG ohne Kompression und
ein grobes Textbild für den Bericht. `--screenshots ORDNER --shot-every N` macht alle N Bilder eines
(`frame_NNNNN.png`) und am Ende `last.png`; der Bericht des Spiels zeigt das Textbild des letzten Bildes.

## 3D-Grafik

Nach GBATEK "DS 3D", das Verhalten in Grenzfällen mit melonDS als Referenz abgeglichen (nur nachgelesen,
kein Code übernommen).

**Geometrie** (`gpu3d.cpp`): Befehle kommen gepackt über GXFIFO (0x04000400, auch per DMA im
Geometrie-Modus) oder einzeln über die Befehlsports (0x04000440 bis 0x040005FF). Sie werden sofort
ausgeführt; nach SWAP_BUFFERS wartet die Engine wie die Hardware bis zur VBlank, alles danach liegt so lange
in der Warteschlange (GXSTAT zeigt sie als Füllstand und "beschäftigt"; der GXFIFO-Interrupt folgt ihr).
Matrizen mit 12 Nachkommabits (Projektion, Position, Richtung, Textur; Stapel mit 1/31/1 Einträgen und
Überlauf-Fehler), Licht nach dem Modell der Hardware (4 Lichter, Glanz-Tabelle), Texturkoordinaten in allen
vier Modi, Primitive (Dreiecke, Vierecke, Streifen), Rückseiten-Culling über die Determinante, Clipping an
allen sechs Ebenen (Polygone hinter der fernen Ebene fallen weg, außer mit Attribut-Bit 12), Viewport,
Box-, Positions- und Richtungstest. Höchstens 2048 Polygone und 6144 Vertices je Bild.

**Rendern** (`render3d.cpp`): in der VBlank nach dem Swap (und nur, wenn sich etwas geändert hat), für das
nächste Bild. Undurchsichtige Polygone nach Y sortiert, transparente auch (außer bei manueller Sortierung);
seit 0.19 werden dafür die Schlüssel einmal berechnet und Nummern sortiert, jedes Polygon nur einmal kopiert.
Rasterung über Pixelmitten, Attribute perspektivisch korrekt; Z- oder W-Puffer. Alle sieben Texturformate
(auch 4x4-komprimiert), Wiederholen, Spiegeln, Klemmen; Modulation, Decal, Toon, Highlight; Alpha-Test,
Alpha-Blending, Polygon-IDs für transparente Flächen, Schatten (Maske und Schatten-Polygone), Nebel,
Kantenmarkierung, Hintergrundebene (Farbe oder Bitmap). Ausgabe 6 Bit je Kanal plus Alpha, die die 2D-Engine
mischt. 1500 texturierte Dreiecke brauchen hier etwa 4 bis 6 ms.

**Höhere Auflösung** (0.12): Der Viewport liefert jede Bildschirmposition zusätzlich in 1/256 Pixel
(`Vertex3D::xf/yf`). `render3d(RenderInput, scale, out)` zeichnet daraus ein Bild von 256·S x 192·S
(S = 1 bis 8); bei S = 1 nimmt es die ganzzahligen Positionen und ist Bit für Bit das alte Bild.
`RenderInput` ist eine Kopie von allem, was das Zeichnen liest (Polygonliste, Register, Textur- und
Paletten-VRAM über `view_copy`), darum zeichnet ein eigener Thread das große Bild, während das Spiel das
nächste rechnet; die VBlank danach wartet darauf (nur, wenn es noch nicht fertig ist). Das Zeichnen ist
in Zeilenbänder geteilt, die `workers.cpp` auf alle Kerne verteilt (Kerne − 2, mindestens 1;
`RECOMP_RENDER_THREADS=N` legt es fest). Die Polygone werden dafür einmal vorbereitet; Schablone (Stencil),
Kanten und Nebel arbeiten je Band. Die Hintergrund-Bitmap wird vergrößert gelesen. 1500 Dreiecke: 4x
etwa 13 ms auf 4 Kernen (1x: 1,5 ms).

**Textur-Cache** (0.18, `render3d_tex.hpp`): Beide Renderer entschlüsseln eine Textur einmal in 32-Bit-Texel
(Farbe mit 6 Bit je Kanal, Alpha) und behalten sie, solange sich ihre Bytes, ihre Indexdaten (Format 5) und
ihre Palette nicht ändern; das prüft je Bild ein `memcmp` gegen die gemerkte Kopie. Unbenutzte fallen nach
120 Bildern heraus. Die Pixelschleife des Software-Renderers rechnet mit vorberechneten Schritten und
einer Multiplikation statt einer Division je Spanne, W nur, wenn es gebraucht wird; das Bild ist Bit für
Bit dasselbe (ein Vergleich gegen den alten Renderer mit Zufallsszenen in 1x bis 3x).

**Auf der Grafikkarte** (0.18, `render3d_gl.cpp`): Für die großen Bilder gibt es einen zweiten Renderer
in OpenGL 3.3 core, ohne Header oder Bibliotheken des Systems (Funktionen über `SDL_GL_GetProcAddress`).
Er bekommt denselben `RenderInput` und liefert das Bild im selben Format zurück (`glReadPixels`), damit
die 2D-Mischung wie bisher arbeitet. Puffer: Farbe RGBA8, Polygon-ID und Nebel-Bit als R8UI, Tiefe als
32-Bit-Float mit 8 Bit Schablone (Tiefe = z/2^24, also genau). Die Schablone hält die ID des
transparenten Polygons, das zuletzt ein Pixel traf (Bits 0-5), ob dort Alpha ist (Bit 6) und die
Schattenmaske (Bit 7): damit mischt ein transparentes Polygon nicht zweimal über sich, und Schatten
fallen nur, wo die Maske liegt und die undurchsichtige ID eine andere ist. Der Tiefentest „gleich“
vergleicht im Shader mit einer Kopie des Tiefenpuffers (±255 bzw. ±512 wie die Hardware). Texturen
kommen aus dem Cache in einen Atlas (4096², Regale nach Höhe); Wiederholen, Spiegeln und Klemmen
rechnet der Shader. Ein letzter Durchgang macht Kanten und Nebel aus ID-, Tiefen- und Nebelpuffer.
Vierecke werden zwei Dreiecke, Linien echte Linien; das ist der einzige sichtbare Unterschied (ein
Test vergleicht 25 Szenen in 1x, 2x, 3x und breit mit dem Software-Renderer, `render3d_gl_test`).

Das Fenster legt dafür ein verstecktes Fenster mit OpenGL-Kontext an; der Thread der großen Bilder
macht ihn beim ersten Bild zu seinem (`gpu3d_set_hires_renderer`) und behält ihn. Geht etwas schief
(kein OpenGL 3.3, ein Fehler), zeichnet der Prozessor, ab dann für immer. Solange die Grafikkarte das
große Bild zeichnet, wird das kleine (`gpu3d_line`) erst gezeichnet, wenn es jemand liest (Display-
Capture, F12); die 2D-Engine lässt es aus ihrem eigenen Bild weg (`gpu3d_line_for_2d`), denn das
Fenster zeigt das große, und die Mischung je Pixel hängt nicht vom 3D-Pixel ab. Am Ende von `run_game` wartet
das Spiel, bis dieser Thread sein letztes Bild fertig hat (`gpu3d_hires_idle`), damit er beim Beenden nicht
in Speicher zeichnet, der schon freigegeben wird.

Die 2D-Engine A merkt sich dabei je Pixel, wie sie 3D und 2D gemischt hat (`Mix`: Bild ohne 3D, zweite
Ebene, Art der Mischung, Gewichte; je Zeile Helligkeit und Verschiebung von BG0). `gpu2d_compose_hires`
setzt damit das große Bild zusammen: 2D in DS-Pixeln (Blöcke), das 3D in jedem seiner Pixel neu gemischt.
Ein Test vergleicht das bei 1x mit dem Bild der Engine und bei 2x/3x mit dem vergrößerten Bild. Seit 0.19
ist die Stufe in den inneren Schleifen eine feste Zahl (eine Fassung je Stufe 1 bis 8), eine Folge von
Pixeln derselben Art wird mit einer Entscheidung gemischt (`mix_run`), und reines 3D ohne Helligkeit geht
ohne Umweg über 15-Bit-Farbe und Tabelle direkt in die Bildschirmfarbe (`screen_from_3d`, für alle Werte
gleich dem Umweg). Undurchsichtiges 3D (Alpha 31) über einem zweiten Ziel ist dasselbe wie 3D allein.
Das Spiel misst die Zeit dafür (`gpu2d_hires_compose_ms`) für Auto im Fenster.

**Breitbild** (0.13, `gpu3d_set_wide`): Das 3D-Bild entsteht zusätzlich in 16:9, `kWideWidth` = 342 x 192
(je `kWideMargin` = 43 Pixel mehr links und rechts); seine Mitte ist das Bild des DS, unverändert. Dafür
baut die Geometrie neben der normalen Polygonliste eine zweite: dieselben Polygone, an den seitlichen
Ebenen bei ±w·(vw+86)/vw statt ±w geschnitten, also mit einem um ein Drittel breiteren Blick. Das gilt nur
für eine perspektivische Projektion über die ganze Breite (Viewport x 0, Breite 256, W-Spalte der
Clip-Matrix ungleich 0); flache Zeichnungen (Menüs, Anzeigen) und Teil-Viewports bleiben in der Mitte. Der
Viewport rechnet die Verschiebung in die Division ein, damit Punkte links vom Bild keine negativen
Zwischenwerte runden. BOX_TEST antwortet für den breiteren Blick (sonst würfe das Spiel Dinge an den
Seiten weg). Eigene Grenzen: 4096 Polygone, 12288 Vertices. Die breite Liste gilt erst ab dem ersten Swap
nach dem Einschalten; behält ein Spiel sein letztes 3D-Bild, kommt das Bild des DS in die Mitte des breiten.
`gpu2d_compose_hires` setzt dann ein 342 breites Bild zusammen: in der Mitte das 2D-Bild wie bisher, an den
Seiten je Zeile das 3D über der Hintergrundfarbe, mit den Farbeffekten (Mischen, Aufhellen, Abdunkeln)
und der Helligkeit dieser Zeile; Zeilen ohne Ebenen (Anzeige aus, VRAM-Anzeige) haben schwarze Seiten.
Der Bericht zählt die breiten Listen und die, in denen der Blick wirklich breiter wurde.

## Ton

Der Sound-Treiber des SDK läuft auf dem ARM7; das Spiel schickt ihm nur Befehlslisten (Sequenz starten,
Lautstärke, Kanal direkt einstellen, ...). `snd_driver.cpp` baut ihn Funktion für Funktion nach, nach dem
dekompilierten Treiber von Advance Wars: Dual Strike (sturmds/advance-wars-dual-strike-decomp, CC0), der
dieselbe Struktur hat:

- Alle 2728 x 64 Takte (5,2 ms) wie der Alarm des Treibers: erst die Kanäle der letzten Runde an die
  Hardware, dann die Befehle, dann Sequenzen (Tempo in 240er-Schritten pro Tick), Kanäle (Hüllkurve,
  LFO, Sweep, Portamento), Shared Work (Spieler- und Kanalstatus, Variablen, Tick-Zähler) und Zufall.
- Sequenzen: der ganze SSEQ-Befehlssatz (Noten, Pausen, Programm, Spuren, Sprünge, Aufrufe, Schleifen,
  Variablen und Vergleiche, Parameter, Hüllkurven, Mod/LFO, Portamento, Tempo, Ende).
- Instrumente aus der Bank (SBNK): Welle, PSG, Rauschen, Drumset, Key-Split; Wellen aus dem Archiv (SWAR).
- Kanalvergabe in der Reihenfolge des Treibers, Verdrängen nach Priorität, Stimmen frei nach dem Release.
- Tabellen (Dezibel, Sinus, Tonhöhe, Lautstärke des BIOS, Attack) werden berechnet statt aus dem ROM
  gelesen; die Tests vergleichen Stichproben mit den Werten des Treibers.
- Player und Track liegen im Byte-Layout des ARM7, weil `PLAYER_PARAM`/`TRACK_PARAM` über Offsets
  schreiben (z. B. Offset 5 = Lautstärke des Players).

Die Befehlsnummern von SM64DS (2004) sind aus den Argumenten erschlossen, die das Spiel schickt (das
Protokoll nennt den ersten Befehl jeder Nummer: `arm7: sound command N (name): a0 a1 a2 a3`). Gegenüber 2005
fehlen `SkipSeq` und `MasterPan`; 19 ist `SurroundDecay` (das Spiel schickt 0x3000, eine Master-Lautstärke
geht nur bis 127: 0.10 las sie als 0 und war stumm), 20 `MasterVolume`, 21 `OutputSelector`; nach
`SharedWork` (25) kommen 26 `ReadDriverInfo` (nie gesehen), 27 `InvalidateSeq`, 28 `InvalidateBank`,
29 `InvalidateWave` (27 gab den Bereich einer Sequenz frei, 28 den einer Bank).

SM64DS gibt den Ton über die Capture-Einheiten aus: Kanäle 1 und 3 sind gesperrt und spielen, was Capture
0 und 1 vom linken und rechten Mixer aufnehmen (PCM16, 0x200 Wörter im Kreis); der Ausgang ist nur
„Kanal 1 + 3“, deren Pan 0 und 127 ihn in links und rechts teilt. `SurroundDecay` (wie
`SndHw_SetPanEdgeAttenuation` im AW-Treiber) senkt die Lautstärke weit links oder rechts gepannter Kanäle,
außer 1 und 3. Der Bericht nennt Master-Lautstärke und Ausgangswahl in der Zeile `sound output:`.

`spu.cpp` mischt die 16 Kanäle wie die Hardware (GBATEK): Lautstärke mit Teiler, Panorama, PCM8/16,
IMA-ADPCM mit Kopfwort und Zustand am Schleifenanfang, PSG mit Tastgrad, Rauschen (LFSR), Capture 0/1
(Mixer oder Kanal 0/2 im Takt von Kanal 1/3), Ausgangswahl, Master-Lautstärke. Ein Ausgabe-Sample alle
1024 Takte: 32728 Hz in Stereo. Gerechnet wird bei jedem Treiber-Lauf und einmal pro Bild bis „jetzt“.

Der Spiel-Host holt die Samples einmal pro Bild ab: in das Fenster (SDL3-Audiostrom; die Warteschlange
wird bei etwa 60 ms gehalten, indem bis zu 1 % schneller oder langsamer abgespielt wird; über 250 ms wird
verworfen) und mit `--wav DATEI` in eine WAV-Datei. `--volume PROZENT` (bzw. `"volume"` in
`config.json`) stellt die Lautstärke, 0 öffnet kein Gerät. Der Bericht enthält `sound driver:`
(Sequenzen, Noten, Noten ohne Instrument/Welle/Kanal) und `sound output:` (Sekunden, davon hörbar, Spitze).

## Fenster und Eingabe

`frontend_sdl.cpp` (mit `RECOMP_HAVE_SDL3`, sonst ohne Fenster) zeigt die Bildschirme in einem Fenster
(skalierbar, F11 Vollbild, F12 Schnappschuss fürs Protokoll, M Ton aus/an) und liest Tastatur, Gamepads und
Maus. Zwei Anordnungen:

- **single** (Voreinstellung, 0.13): ein großes Bild, 16:9 (342:192) oder 4:3, so groß wie das Fenster es
  zulässt; das andere Bild klein in 4:3 unten rechts, 1 cm vom Fensterrand (96 dpi bei 100 % Skalierung,
  mal `SDL_GetWindowDisplayScale`), mit dünnem Rahmen, `map_size` Prozent der Fensterhöhe hoch. Welches
  Bild groß ist, folgt der Szene (`scene.hpp`): in den Szenen aus `touch_scenes` der Touchscreen (4:3 in der
  Mitte), sonst der obere Bildschirm. Tab (oder rechter Stick) tauscht bis zum nächsten Szenenwechsel.
  Breitbild-3D ist an, solange das große 16:9-Bild den Bildschirm der Engine A zeigt (dessen Lage muss 10
  Bilder gleich bleiben, damit ein Spiel, das wechselt, es nicht ständig an- und ausschaltet).
- **dual**: beide Bildschirme übereinander wie beim DS, ohne Breitbild.

Jedes Bild kommt aus der Textur der beiden DS-Bilder oder, für den Bildschirm der Engine A, aus dem großen
Bild (ganz, wenn es breit ist und das Ziel breiter als 4:3; sonst dessen 4:3-Mitte): weich verkleinert, wenn
es größer ist als im Fenster, sonst mit scharfen Pixeln. F10 öffnet das Einstellungsfeld (Text mit SDLs
eingebauter 8x8-Schrift, darum ohne Umlaute) mit neun Zeilen: 3D-Auflösung (Auto, 1x bis 8x), Anordnung,
Bildformat, Größe des kleinen Bildes, Vollbild, Gamepad-Tasten, linker Stick (stufenlos oder 8 Richtungen),
Rennen mit dem Stick, Kamera (normal oder umgekehrt); Pfeile hoch/runter wählen, links/rechts oder die Maus
ändern, dazu
die Zeichenzeit je Bild und die Threads. Solange es offen ist, gehen die Pfeiltasten nicht ans Spiel. Auto
ist die Stufe, die der Höhe des großen Bildes am nächsten liegt, höchstens die, die das Gerät schafft
(`auto_scale.hpp`, seit 0.19): Jede Sekunde bekommt sie die Bilder je Sekunde, das Warten auf das große
3D-Bild, die Zeit für das Mischen und für das Zeichnen. Unter 55 Bildern je Sekunde, wenn die Stufe über
2 ms je Bild kostet, geht die Grenze eine Stufe herunter; nach 10 ruhigen Sekunden mit vollem Tempo eine
herauf, wenn die nächste Stufe passen sollte (Zeichnen unter 11 ms, Mischen unter 4 ms, hochgerechnet mit
der Zahl der Pixel). Wird es kurz danach (15 s) wieder zu langsam, wartet der nächste Versuch dreimal so
lange, bis 5 Minuten. Die ersten 3 Sekunden zählen nicht. Das Protokoll schreibt jede Änderung
(`window: Auto lowered to 3x at most (...)`), F10 zeigt „Auto: Geraet am Limit, darum 3x statt 5x“. Wer
Auto neu wählt, setzt die Grenze zurück. Beim Schließen schreibt es die geänderten
Einstellungen (`resolution`, `layout`, `aspect`, `map_size`, `fullscreen`, `pad`, `analog`, `stick_run`, `camera_invert`
und die übrigen von F10) in die Einstellungsdatei: seit 0.25 `config.json` (`save_config_settings` in
`config_json.cpp`, siehe „config.json“), sonst Zeilen `name=wert` (`save_setting` in `settings.cpp`).

**Szenen** (`scene.cpp`, 0.13): Der Recompiler kennt eine zweite Art Eintrag in `config/overrides.txt`,
`modul:funktion = hook name`: die Runtime-Funktion läuft am Anfang der Spielfunktion, danach deren eigener
Code, unverändert. Seit 0.15 auch `modul:funktion = after name`: der Code des Spiels läuft, danach die
Runtime-Funktion, bevor der Aufrufer weitermacht (der Einsprung ruft `f_..._game`, dann sie; nur beim
Aufruf der Funktion selbst, nicht ihrer zusätzlichen Einsprünge). Eine Funktion kann beides haben. `hle_scene_hook` hängt an `dScene_c::BeforeBehavior` (und den Varianten der Minispiele),
die jede Szene jedes Bild aufruft; in r0 steht die Szene. Ihr erstes Wort zeigt auf ihre vtable. Aus den
vtable-Symbolen des Decomp-Projekts (`_ZTV...`) schreibt der Recompiler je Modul eine Klassentabelle
(`ClassEntry`, Adresse der vtable + 8 → Name), `recomp::class_at` findet darin den Namen, bei Overlays
im gerade geladenen. Ein Wechsel kommt ins Protokoll („scene: dScDSMT_c in ov007 from frame 1234
(touchscreen big)“) und in den Bericht. Die Voreinstellung für den großen Touchscreen ist
`dScDSMT_c,dScMiniGm_c,dScMg*,dScMB_c,dScEntry_c` (Hauptmenü, Minispiele, Download-Spiel, Mehrspieler);
`"touch_scenes"` in `config.json` ersetzt sie. Es läuft im
Poll-Hook des Spiel-Hosts, also auf dem Thread des Spiels (dessen Threads sind Koroutinen auf diesem einen
Thread); Ereignisse holt es höchstens alle 2 ms, ein neues Bild zeigt es sofort. `input.cpp` setzt daraus
KEYINPUT (A, B, Select, Start, Steuerkreuz, L, R), die X/Y-Tasten und den Touchscreen des ARM7; Links und
Rechts (bzw. Oben und Unten) zugleich gelten als keines von beiden.

Belegung (Tasten nach Lage): Pfeiltasten = Steuerkreuz, D/S/W/A = A/B/X/Y, Q/E = L/R, Enter = Start,
Rücktaste oder rechte Umschalttaste = Select, Tab = Bilder tauschen. Gamepads (0.14): die vier Tasten nach
Lage wie beim DS (`pad=ds`) oder nach Beschriftung wie bei Xbox-Pads und dem ROG Ally (`pad=xbox`: A unten
= A, B rechts = B, X links = X, Y oben = Y); Schultertasten und Trigger = L/R. Der linke Stick gibt acht
Richtungen zu je 45 Grad ab einem Drittel des Wegs (für Menüs, Gespräche und das Pausenmenü); mit
`analog=0` hält er ab 87 % zusätzlich Y, die Renn-Taste des DS (`stick_run=1`), außer in den Szenen mit
großem Touchscreen. Mit `analog=1` (Voreinstellung, 0.15) steuert er Mario in den Leveln stufenlos, siehe
„Analogstick“. Die Stick-Tasten gehören dem Fenster, weil
ein Handheld keine Tastatur hat: L3 öffnet und schließt das Einstellungsfeld, R3 tauscht die Bilder. Im
Feld wählen Steuerkreuz und Stick (ein Schritt je Auslenkung), A, B, Start oder Back schließen es; solange
es offen ist, bekommt das Spiel nichts vom Gamepad. Das Feld hat dafür auch eine Zeile Vollbild
(`fullscreen=`, F11 schaltet nur bis zum Ende um). Linke
Maustaste auf dem Bild des Touchscreens = Touch (single: dort gedrückt, beim Ziehen über den Rand an der
nächsten Kante; dual: über dem unteren Bild).

### Analogstick

Das Spiel kennt zwei Arten, Mario zu steuern (`dScStage_c::CheckInput`, 0x0202c2ac; ihr Eingabesatz je
Spieler bei 0x0209f498, 0x18 Bytes): das Steuerkreuz, acht Richtungen in voller Stärke, Rennen mit Y; und
den Touchscreen als Stick, bei dem der Abstand des Stifts von der Stelle, an der er aufgesetzt wurde, die
Stärke gibt (0 bis 0x1000, in Pixeln eines Kreises von 36) und seine Richtung den Winkel. Dann steht im
Eingabesatz `touching` = 1, und Marios Tempo folgt der Stärke (`daPly_c::ScaleByStickMag` und andere, laut
dem Decomp von tangosdev). Die Hooks in `runtime/src/analog.cpp` (`config/overrides.txt`, mit `= after`
für die Rückkehr einer Funktion) machen den linken Stick zu diesem Touch-Stick:

- vor `CheckInput`: der Stift wird dort aufgesetzt, wohin der Stick zeigt (`gTouchInfo`, 0x020a0de8), die
  Mitte des Touch-Sticks auf (128, 96) gesetzt, und die Steuerkreuz-Bits, die nur der Stick drückt, sind
  in den Tastenwörtern (0x020a0e58) ausgeblendet. So nimmt das Spiel seinen eigenen Touch-Weg, mit
  seinen eigenen Sperren (Zwischensequenzen, Skripte, die Wartezeit nach einem Gespräch, der
  Steuerungsmodus);
- nach `CheckInput`: Stift und Tastenwörter sind wieder, wie sie waren; hat das Spiel den Touch-Stick
  genommen, setzt der Hook Stärke, Vektor und Winkel noch einmal aus dem Stick, in voller Genauigkeit;
- um `Minimap::Behavior` (ov002, 0x020fa690): die Karte sieht keine Berührung und zeichnet keinen
  Touch-Kreis.

Ein echter Stift (Maus, Touchscreen) geht vor. Vor dem ersten Einsatz prüfen die Hooks, ob der
Literal-Pool von `CheckInput` die drei Adressen enthält; sonst bleibt der Stick ein Steuerkreuz (Protokoll:
„analog: …“). Totzone 12 %, volle Stärke ab 90 % des Wegs. In Menüs läuft `CheckInput` nicht, dort wirkt
der Stick als Steuerkreuz.

### Kamera mit dem rechten Stick

Die Kamera dreht sich über zwei Bits im Eingabesatz: 0x100 und 0x200, die die Kamera-Knöpfe unten auf dem
Touchscreen setzen (`dScStage_c::CheckCameraInput`). Laut dem Decomp von tangosdev lesen sie nur die Kamera
(`dCamera_c::UpdateDefaultCamera`, `Mode8DirectionsCamera`) und die Bilder dieser Knöpfe
(`dMeter_c::RenderCameraButtons`), nicht Mario. In der üblichen Kamera dreht ein gehaltenes Bit sie um
0x400 je Bild (0x10000 eine Umdrehung); 0x100 vergrößert ihren Winkel, die Kamera geht nach rechts um Mario,
der Blick also nach links. `runtime/src/camera_stick.cpp`:

- in den Hooks um `CheckInput` (die des Analogsticks, auch mit `analog=0`): außerhalb der Totzone (20 %)
  hält der Stick das Bit seiner Richtung in Satz 0, beim Anfang auch als gedrückt. Hat `CheckInput` den Weg
  für Zwischensequenzen genommen, der alle vier Sätze löscht, nicht: Vor `CheckInput` setzen die Hooks eine
  Marke in die Stärke von Satz 3 (außerhalb des Spiels zu viert keines Spielers), danach zeigt sie es;
- um `UpdateDefaultCamera` (0x02009e70, `func_02009e70` in der Decomp-Konfiguration): war die Drehung
  dieses Bildes die des Sticks (das Dreh-Flag seiner Richtung in `mFlags` +0x154 gesetzt, vorher nicht,
  nicht beide wie beim Schwenk hinter Mario, nicht die Kamera mit acht Richtungen, `mAreaMode` +0x140 =
  0x0208733c), dreht der Hook `pos` (+0x8c) um `lookAt` (+0x80) um den Teil des Schritts zurück, den der
  Stick nicht gedrückt ist, und `mAngleY` (+0x17c) mit. Die Wände hat das Spiel für den ganzen Schritt
  geprüft; die Kamera bleibt zwischen dem alten und dem neuen Ort. Vor dem ersten Einsatz prüft er, ob im
  Literal-Pool der Funktion 0x0208733c, 0x0208747c und 0x0209f498 stehen; sonst dreht der Stick mit der
  einen Geschwindigkeit des Spiels (Protokoll: „camera: …“).

`camera_invert=1` kehrt die Richtung um (Zeile „Kamera“ in F10).

### Zoom mit dem rechten Stick

Hoch und runter am rechten Stick (0.17) gehen über den Zoom-Knopf des Spiels: Bit 0x8000 im Eingabesatz,
das sonst der Zoom-Knopf auf dem Touchscreen setzt (`CheckCameraInput`, in den Steuerungsarten 1 und 2). Laut
dem Decomp liest es `daPly_c::UpdateCameraMode` (ov002 0x020ca940, `func_ov002_020ca940` in der
Decomp-Konfiguration), die im Update des Spielers vor dem Zustand läuft: Sie zählt `mUseFarCamera` (+0x715)
im Kreis nah (0), weit (1, `dCamera_c::ZoomOut`, wo der Modus des Bereichs Flag 1 hat verweigert, dann
weiter zu 2), Marios Augen (2: Zustands-Flag 4 in `mStateFlags` +0x6ce, aus dem
`TryEnterCameraZoomState` den Zustand `ST_CAMERA_ZOOM` macht; nur in `ST_WALK`, `ST_WAIT`, `ST_ON_WALL`
und nicht als Mega-Mario, sonst zurück zu nah) und wieder nah. `ST_CAMERA_ZOOM` endet auf jedes Bit von
0x8f03. Der Stick macht aus dem Kreis eine Leiter, `runtime/src/camera_stick.cpp`:

- in den Hooks um `CheckInput`: Ist der Stick über 65 % nach oben oder unten gedrückt und dabei mehr als
  zur Seite, und war er seit dem letzten Schritt unter 35 %, bittet er um einen Schritt (näher oder
  weiter). Nicht, wenn `CheckInput` den Weg für Zwischensequenzen nimmt (dieselbe Marke wie bei der
  Drehung, auch für den Stick nur nach oben oder unten gesetzt). Nimmt bis zum nächsten `CheckInput`
  keiner den Schritt, verfällt er;
- vor `UpdateCameraMode` (r0 = der Spieler): Mit `mIsNoControl` (+0x709) nicht null nichts. Näher: von
  weit drückt der Hook 0x8000 im Satz des aktiven Spielers (`gActivePlayerSlot`, 0x020a0e40) und setzt
  `mUseFarCamera` vorher auf 2 (der Schritt des Spiels von 2 ist der nach nah); von nah, wenn Mario
  steht, geht oder an der Wand hängt (`mState` +0x370 auf einem dieser Zustände, `mIsMega` +0x703 null),
  setzt er es auf 1 (der Schritt nach 2, die Augen); aus den Augen nichts. Weiter: aus den Augen der
  Druck des Spiels ohne Änderung (zurück zu nah), von nah mit 0 (nach weit), von weit nichts;
- nach `UpdateCameraMode`: Steht `mUseFarCamera` noch auf dem gesetzten Wert, hat das Spiel den Druck
  nicht genommen (es kehrt vor dem Ende der Einleitung früh zurück): der alte Wert zurück. Hat das Spiel
  bei „weiter“ `ZoomOut` verweigert und ist zu den Augen gegangen, nimmt der Hook das zurück (Flag 4 aus,
  `mUseFarCamera` 0): nach unten nie näher. Ohne Stand brummt das Spiel dort selbst (Ton 0xe).

Vor dem ersten Einsatz prüft der Hook `UpdateCameraMode`: `gActivePlayerSlot` und die vier Zustände
(0x0211013c, 0x02110154, 0x0211043c, 0x0211064c) im Literal-Pool und Byte-Zugriffe (`ldrb`/`strb`) auf
+0x715, +0x709 und +0x703; sonst zoomt der Stick nicht (Protokoll: „camera: UpdateCameraMode …“). Am Ende
eines Laufs steht im Protokoll eine Zeile „right stick: …“ mit den Zahlen.

Ohne Fenster kann `--input` Eingaben nach Zeitplan geben, z. B. `--input "330+10=touch:128:136,630+5=A"`
(ab Bild 330 zehn Bilder lang den Touchscreen bei (128, 136) berühren, ab Bild 630 fünf Bilder lang A). Der
Testlauf des Starterprogramms kommt so über das Titelbild hinaus; er spielt mit einer Kopie des Spielstands.

Ohne Argumente liest das Spielprogramm `game_settings.txt` neben sich: die Pfade, die das Starterprogramm
für diesen Bau schreibt (`rom`, `extract`, `save`, `log`, `screenshots`, `textures`, `models`) und mit
`config=` die `config.json` des Spielers, deren Einstellungen danach kommen und damit gelten (siehe
„config.json“). Es öffnet das Fenster und schreibt sein Protokoll nach `data/logs/game-window.log`;
`Spielen.bat` startet es. Ohne Fenster zeichnet
`--resolution N` das 3D zusätzlich groß (ab `--resolution-at SEKUNDEN`), schreibt `last-hires.png` und
eine Zeile „3D high resolution“ in den Bericht, mit `--wide` auch in 16:9; der Testlauf des Starters tut
das in seinen letzten 15 s mit 4x und 16:9.

### Draufsicht im kleinen Bild

Seit 0.23 kann das kleine Bild statt des Touchscreens die 3D-Welt von oben zeigen, Mario in der Mitte
(V, R3 eine halbe Sekunde, F10: „Bild klein“, „Draufsicht“ nah/mittel/weit, „Ausrichtung“ dreht mit/fest;
`top_view=`, `top_zoom=`, `top_turn=`). Das Spiel zeichnet nichts doppelt: Die Geometrie-Engine rechnet
jeden Vertex ein zweites Mal für eine Kamera über Mario und baut daraus eine zweite Polygonliste
(`runtime/src/gpu3d.cpp`, `runtime/src/top_view.cpp`):

- Die Vertices kommen im Blickraum der Kamera des Spiels an: Die Modellmatrizen, die das Spiel schickt,
  enthalten schon dessen Blickmatrix (`gViewMtx`, die `CopyToViewMat` setzt). Die Matrix der Draufsicht
  macht diese Blickmatrix rückgängig (Inverse der 3x3-Drehung und der Verschiebung, in 1/8 der
  Welteinheiten wie `ToCameraUnits`) und schaut dann orthografisch von oben: Mario in der Mitte, die
  halbe Höhe 600, 1200 oder 2400 Welteinheiten (die Breite 4:3), oben auf dem Bild die Richtung von
  der Kamera zu ihrem Blickpunkt (waagerecht; „fest“: −Z der Welt), alles mehr als 400 Einheiten über
  Mario abgeschnitten (Decken), bis 8000 Einheiten unter ihm. Rechts ist oben im Uhrzeigersinn gedreht,
  so ist das Bild nicht gespiegelt und Vorder- und Rückseiten bleiben, was sie sind.
- In `update_clip` entsteht aus der Positionsmatrix mal dieser Matrix die Clip-Matrix der Draufsicht,
  nur bei perspektivischer Projektion (die W-Spalte der Projektion nicht (0, 0, 0, 1)): 2D-artige
  Zeichnungen gehören nicht hinein. Jeder Vertex bekommt seine Lage dort (in Gleitkomma, W = 1). Jedes
  Polygon geht vor der Prüfung gegen die Kamera des Spiels auch in die Liste der Draufsicht, wenn der
  Viewport der ganze Bildschirm ist: mit eigener Vorder-/Rückseite, gegen deren Sicht geklippt, bis zum
  Doppelten der Grenzen des DS. Beim Tausch der Puffer wird sie sortiert wie die des Spiels.
- `BOX_TEST` antwortet „innen“, wenn die Draufsicht die Kiste sieht, auch wo die Kamera des Spiels es
  nicht tut: So schickt das Spiel auch Modelle, die es sonst wegließe (`top_boxes` in der Statistik).
- Hooks (`config/overrides.txt`, mit der Lage aus dem Decomp von tangosdev): am Anfang von
  `dCamera_c::Render` (0x0200da04; in der Decomp-Konfiguration `Camera::Render`) die Kamera, ihr
  Blickpunkt (+0x80), ihre Lage (+0x8c) und Marios (+0x98, `mTargetPos`); am Anfang von `CopyToViewMat`
  (0x0200f470) die Matrix, die das Spiel nun nimmt. Nur die der Kamera (r0 = Kamera + 0x50, `viewMat`,
  die `Render` gerade aus diesen Punkten gebaut hat) setzt die Matrix der Draufsicht; jede andere setzt
  sie ungültig, bis zur nächsten der Kamera. Das Fenster zeigt die Draufsicht, solange die Kamera in
  dieser Szene in der letzten halben Sekunde gesehen wurde.
- Um `dActor_c::BeforeRender` (0x02010f78): Gibt sie 0 zurück, nur weil die Figur außerhalb der Kamera
  steht (`mFlags` +0xb0 mit 0x08 und 0x02, nicht 0x20; `shouldBeKilled` +0x0f null, `pauseFlags` +0x13
  ohne 8) und steht sie im Bereich der Draufsicht (waagerecht bis 1,5 mal die halbe Breite, senkrecht
  wie oben), gibt der Hook 1 zurück: Die Figur wird gezeichnet, das Spiel klippt sie aus seinem Bild,
  die Draufsicht sieht sie. Ihr Verhalten bleibt, wie das Spiel es will (das prüft `BeforeBehavior`).
- Der Thread der großen Bilder zeichnet die Liste mit dem Prozessor (`render3d_top`, eigene Puffer,
  ohne Nebel und ohne hintere Ebene) in der Größe des kleinen Bildes (1x bis 3x), auch ohne HD und auch,
  wenn die Grafikkarte das große Bild zeichnet. `gpu2d_vblank` legt sie über ein dunkles Grau
  (`top_screen`), das Fenster zeigt sie, solange der Touchscreen das kleine Bild ist; Berührungen auf
  ihr gehen nicht an den DS.

Nicht dabei: was das Spiel weiter weg gar nicht zeichnet; Billboards und Partikel drehen sich weiter zur
Kamera des Spiels; die Karte des Spiels und Berührungen im kleinen Bild, solange die Draufsicht zu sehen
ist. Am Ende eines Laufs stehen zwei Zeilen „3D top view: …“ im Protokoll.

### Sprache

Seit 0.24 starten Programm und Spiel auf Englisch; beides ist umstellbar.

- **Programm** (Englisch oder Deutsch): `runtime/src/lang.hpp` hat `tr(en, de)`, das nach `ui_lang()` wählt;
  alle Texte des Fensters (F10, Hinweise, Titel) und die Meldungen von `game_main.cpp` gehen dadurch. Die Schrift des Fensters (SDLs
  Debug-Schrift) kennt nur ASCII, darum stehen dort keine Umlaute. F10 „Language“/„Sprache“ wirkt sofort
  und speichert `language=en|de`; ohne Fenster `--ui-language`. Das Starterprogramm hat dasselbe für sich
  (`tools/common/tool_lang.hpp`, auch für Export und Modelle) und liest `"language"` aus `config.json`,
  oder `--language en|de`. Protokolle bleiben Englisch.
- **Spiel** (EN FR DE IT ES): Das Spiel liest die Sprache aus den Benutzereinstellungen der Firmware
  (+0x64: `Sprache | 3 << 4`, Firmware-Nummern 1 Englisch, 2 Französisch, 3 Deutsch, 4 Italienisch,
  5 Spanisch) nur beim Start: `OS_GetOwnerInfo` in `data_020a0f00`, `Message::LoadText` lädt einmal
  `msg_data_eng/frn/gmn/itl/spn.bin`, die Tabellen der Grafiken mit Schrift nehmen `GetLanguageIndex`. Eine
  andere Wahl in F10 „Game text“/„Spieltext“ (`game_language=`) startet das Spiel deshalb neu, sobald F10
  schließt: `frontend_restart_requested` meldet sie, `run_game` beendet den Lauf mit `kGameRestart` (4)
  ohne das Fenster zu schließen, `game_main.cpp` schreibt den Bericht ins Protokoll („----- started again
  -----“) und ruft `run_game` mit der neuen Firmware-Sprache noch einmal. Das zweite `frontend_open` findet
  das Fenster, setzt nur zurück, was zu einem Lauf gehört (Szenen, Tausch, Draufsicht, gehaltene Tasten),
  und zeigt „Game text: …“. Der Spielstand ist schon gespeichert: der Kartenbus schreibt jede Änderung
  sofort in die Datei. Zum Testen: `--restart-at BILD:SPRACHE`.

### config.json

Seit 0.25 stehen der Pfad des ROMs und alle Einstellungen in `config.json` neben `SM64DS-Recomp.exe`
(liegt im Paket, `tools/package_kit.py` erzeugt sie aus derselben Tabelle; fehlt sie, legt der Starter sie
an; mit `--data ORDNER` liegt sie dort, mit `--config DATEI` woanders). Ein flaches JSON-Objekt:
`runtime/src/config_json.cpp` hat die Tabelle der Schlüssel (`config_keys`: Name, Typ, Voreinstellung, ob
das Spiel ihn liest), den Leser und den Schreiber; Starter und Spiel nutzen dieselbe Datei.

- **Leser** (`parse_config`, `read_config`): nachsichtig mit Dateien von Hand: `//`- und `/* */`-Kommentare,
  ein Komma vor `}`, Byte-Order-Mark, Latin-1 (Notepads „ANSI“, wird UTF-8). Einfache Backslashes in
  Windows-Pfaden bleiben, wie sie dastehen: als Escape gelten nur `\\`, `\"`, `\/` und `\uXXXX`
  (`\n`, `\t` usw. nicht, `C:\neu` bleibt `C:\neu`), und `\"` vor dem Ende eines Werts ist ein Pfad, der mit
  `\` endet. Fehler mit Zeile, Spalte und Text in beiden Sprachen (`ConfigError`). Werte als Text: Zahlen wie
  geschrieben, `true`/`false` als `1`/`0`, `null` leer; Listen und Objekte werden übergangen.
- **Schreiber** (`save_config_settings`): ersetzt nur die Bytes des Werts (jedes Mitglied kennt seinen
  Bereich), ein neuer Schlüssel kommt hinter den letzten (mit dessen Einrückung, Zeilenende und Komma, auch
  hinter einen Kommentar am Zeilenende). Kommentare, Anordnung und von Hand geschriebene Pfade bleiben. Eine
  Datei, die sich nicht lesen lässt, bleibt unverändert (Rückgabe false mit dem Fehler), geschrieben wird über
  eine `.new`-Datei. Werte nach Typ des Schlüssels (`config_json_value`): an/aus als `true`/`false`, Zahlen
  ohne Anführungszeichen.
- **Starter**: liest sie bei jedem Start (`load_player_config`): `rom` (relativ zum Ordner der Datei; im
  Dateidialog gewählt wird er eingetragen, sobald das ROM als Super Mario 64 DS erkannt ist), `data`,
  `arm7_bios` (ebenso), `test_run_seconds`, `start_game` (ask/yes/no), `language`. Unbekannte Schlüssel und
  falsche Werte nennt der Bericht; Schlüssel mit `_` am Anfang sind Notizen. Eine kaputte Datei bricht mit
  Zeile und Spalte ab, ohne sie anzufassen. Ein `data`-Ordner von vor 0.25 (dessen `game_settings.txt` noch
  `volume=` usw. hat und kein `config=`): seine Werte kommen einmal in `config.json`, wo dort noch die
  Voreinstellung steht. Der Starter schreibt `config.json` sonst nicht.
- **Spiel**: `game_main.cpp` liest `game_settings.txt` und dann die genannte `config.json`; jeder Schlüssel
  des Spiels wird zur Option wie auf der Kommandozeile. `rom` aus `config.json` nimmt es nur, wenn das ROM
  aus `game_settings.txt` nicht mehr da ist. Lässt sich die Datei nicht lesen, startet es mit den
  Voreinstellungen und zeigt das im Fenster („config.json: error in line N“); F10 schreibt dann nicht.
- Tests: `config_json_*` (Leser, Fehler, Schreiber, neue Datei), `window_saves_into_config_json`,
  `launcher_test.py` (Sprache, alte Einstellungen), `launcher_build_test.py` (Datei des Starters gleich der
  des Pakets, von Hand geändert, vom Spiel gelesen, ROM aus der Datei, kaputte Datei).

## Texturen: Export und Ersetzen

**Export** (`tools/assets/`, im Starter als `--export-textures`, im Paket `Texturen-exportieren.bat`):
liest die Dateien des entpackten ROMs (dsd, `files_dir` aus dessen `config.yaml`) auf dem Rechner des
Nutzers und schreibt nach `data/textures/export`; nichts davon gehört ins Repository.
- Archive (`*.narc`, `narc.cpp`, nach GBATEK "NitroARC"): BTAF (Anfang und Ende je Datei), BTNF (Ordner-
  und Namenstabellen wie im ROM), GMIF (die Bytes). Ihre Dateien zählen wie Dateien in einem Ordner, der
  wie das Archiv heißt; ohne Namen heißen sie `0000.bin` usw. und werden als Modell versucht (nur mit
  Knochen und Display-Listen gezählt).
- Modelle (`*.bmd`, mit "LZ77"-Kennung gepackt oder nicht; `bmd.cpp`): Aufbau nach dem Decomp
  (`include/BMD_File.h`, `ModelComponents.cpp`, `Model4.cpp`): Knochen, Display-Listen je Material,
  Texturen, Paletten, Materialien, alle Verweise relativ zum Dateianfang und gegen die Dateigröße geprüft.
- Texturen: jede Kombination aus Textur, Palette und Farbe-0-Einstellung, die ein Material nennt, über
  `tex3d::Texture` dekodiert, also genau wie der Renderer. Texturen ohne Material bekommen die Palette
  gleichen Namens (oder `_pl`), sonst die erste (in der Übersicht als geraten markiert). Bei 4x4-Blöcken
  liegen die Blockindizes direkt hinter den Texeln (`LoadCompressedTextureToVram(data, size, data + size)`).
- OBJ: die Ruhepose wie `ModelComponents` (Knochenmatrix aus Skalierung, Drehung in 1/4096 Umdrehungen und
  Verschiebung, mal der des Elternknochens; gewichtete Matrizen in der Ruhepose Einheitsmatrizen), die
  Matrix-Slots der Display-Listen über die Transform-Tabelle, Vertices mal 2^scaleShift, Texturkoordinaten
  durch die Texturmatrix des Materials (Modus 1 wie `func_02044b30`), Dreiecke, Vierecke und Streifen. Alle
  Knochen mit Materialien, je Knochen ein Objekt: `ModelComponents::Render` zeichnet jeden; Bit 0 der
  Flags schickt ihn nur über `func_02044534` (Billboard: Ort des Knochens, Drehung nur in der Bildebene,
  ohne Skalierung; im OBJ zur z-Achse gewandt). Materialien mit Bit 31 an 0x24 zeichnet das Spiel nicht,
  der Export auch nicht.
- 2D: Kacheln (`_ncg`/`_icg`), Palette (`_ncl`/`_icl`) und Bildschirm (`_nsc`/`_isc`) desselben Ordners
  nach dem längsten gemeinsamen Namensanfang gepaart, oft ohne Kennung mit LZ77 gepackt (nur entpackt, wenn
  der Strom genau die Datei füllt). 4 oder 8 Bit nach dem Namen, sonst nach den Paletten-Nummern im
  Bildschirm. Kacheln ohne Bildschirm als Blatt mit 16 Kacheln je Zeile.

**Kennung** (`tex3d::identity`, `render3d_tex.hpp`): FNV-1a über Format, Größe, Farbe-0-Bit, die Bytes der
Texel (bei 4x4-Blöcken mit ihren Indizes) und die Paletteneinträge vom Anfang bis zum letzten benutzten,
unabhängig davon, wo die Textur im VRAM liegt. Export und Spiel rechnen sie mit derselben Funktion. Die
Dateinamen enden auf `__<16 Hex-Ziffern>.png`.

**Ersetzen** (`texture_pack.cpp`): `textures=` in `game_settings.txt` nennt den Ordner; Bilder in
`ersetzen/` (mit Unterordnern) werden beim Start gefunden und beim ersten Gebrauch dekodiert (eigener
PNG-Leser `png_codec.cpp`: alle Farbtypen, 1 bis 16 Bit, tRNS, Adam7). Der Textur-Cache fragt beim
Dekodieren jeder Textur nach einem Ersatz. Größere Bilder werden auf das 2-, 4-, 8- oder 16-fache der
Textur gebracht (höchstens 1024 je Seite, sonst mit Vormultiplikation des Alphas umgerechnet). Beide
Renderer lesen sie mit der feineren Auflösung: `Texture::shift`, auf der Grafikkarte in den unteren drei
Bits der Texturangabe am Vertex. Alpha bleibt wie das Format der Textur: Stufen bei A3I5/A5I3, sonst an
oder aus (damit undurchsichtige Polygone im selben Durchgang bleiben). Farben, die eine 5-Bit-Farbe ergibt,
werden wie vom DS auf 6 Bit erweitert, darum ändert ein unverändert zurückgelegtes Bild nichts. F5 im
Fenster sucht den Ordner neu (eine Generationsnummer lässt den Cache neu dekodieren). Mit
`texture_dump=1` schreibt das Spiel jede gezeichnete Textur einmal nach `gesehen/`, schon passend benannt.
Noch nicht: 2D-Grafik ersetzen.

## Eigene Modelle

**Umrechnen** (`tools/assets/mesh.cpp`, `replace.cpp`; im Starter als `--models`, im Paket
`Modelle-einbauen.bat`, auch bei jedem normalen Lauf): `data/modelle/<name>.dae|.obj` (oder ein Ordner
`<name>/` mit einer solchen Datei) ersetzt das Modell `<name>.bmd`, wo es unter den Dateien des ROMs liegt
(auch in Archiven). Ergebnis: `data/modelle/gebaut/<name>.smdl`, vorher Gebautes dort wird gelöscht.
- Lesen: COLLADA mit eigenem kleinem XML-Leser (`triangles`, `polylist`, `polygons` als Fächer; die
  Transformationen der Knoten: `matrix`, `translate`, `rotate`, `scale`; `instance_material` für die
  Materialnamen; Z_UP und X_UP auf Y nach oben). Geskinnte Modelle (`instance_controller`, `skin` mit
  `bind_shape_matrix`, Gelenken und Gewichten): die Ruhepose aus Gelenken und Gewichten, je Ecke das
  Gelenk mit dem größten Gewicht. Bilder aus `library_images`/`effect` (`diffuse` mit `texture` über
  `sampler2D`/`surface` oder direkt), sonst die Farbe von `diffuse`. OBJ: `v`, `vt`, `vn`, `f` mit
  negativen Indizes, `o`/`g`, `usemtl`, `mtllib` mit `newmtl`, `Kd`, `map_Kd`; ein Teil je Objekt und
  Material. Ein Bild wird neben der Modelldatei gesucht (relativer Pfad, sonst nur der Dateiname;
  `file://`, `%XX`, `\`).
- Teile, die einen früheren genau wiederholen (gleiche Dreiecke an gleicher Stelle), fallen weg. Danach die
  Varianten (`drop_variant_parts`): Objekte, deren Namen sich nur in Ziffern oder einem `.NNN`-Anhang
  unterscheiden (HandR01 … HandR06) und deren Kästen sich zu mindestens 60 % decken, sind Posen desselben
  Teils (in Modellen anderer Spiele für Hände oder Münder); nur das erste nach Nummer bleibt. Flache
  Kästen werden dafür um ein Millionstel ihrer größten Seite verdickt. Fehlende Normalen: je Ecke aus den
  Dreiecken darum, nach Fläche gewichtet, nach außen (nach dem Vorzeichen des Volumens).
- Original: Die Display-Listen des Modells (alle Knochen, Materialien ohne Bit 31) werden mit ihren Matrizen
  gelesen, wie `ModelComponents` sie zeichnet: Slot j einer Liste bekommt `transforms[transformBoneMap[id]]`
  der Ruhepose (`rest_pose`, bei gewichteten Matrizen die Einheitsmatrix) mal 2^scaleShift; jede Ecke liegt
  dann an `(roh/4096) · M(slot)`. Billboards zählen nicht mit.
- Platz: Steht das Original eher (Höhe · 3 ≥ längste Seite), wird das neue Modell so hoch wie es, mit
  denselben Füßen und derselben Mitte quer; sonst seine längste Seite wie die des Originals, Mitte auf
  Mitte. Entgegengesetzter Umlaufsinn (Vorzeichen des Volumens): die Ecken jedes Dreiecks umgedreht.
- Knochen: Jede Ecke des neuen Modells folgt dem Knochen der nächsten Ecke des Originals. Bei einem
  geskinnten Modell stimmen die Ecken eines Gelenks ab (Mehrheit). Heißt ein Gelenk wie ein Knochen des
  Originals, der gezeichnet wird, oder wie das Ende genau eines solchen Namens (nur Buchstaben und Ziffern,
  ohne Groß/Klein: `head` → `kinopio_head`, `FootR` → `kino_foot_r`), folgt es diesem, egal wo es liegt.
  Der Bericht zeigt `Gelenk -> Knochen` (`(nach Name)`), ohne Skin `n Ecken -> Knochen`.
- Listen: Gezeichnet wird in Listen des Originals, die einen Slot für den Knochen haben (Rangfolge: eigene
  Kennung vor geteilter, undurchsichtig, beleuchtet, Texturmodus 0/1, dann die meisten Ecken). Jedes Dreieck
  geht in die erste Liste, die alle seine Knochen hat, sonst in die mit den meisten; fehlende Ecken nehmen
  den Knochen einer anderen. Vor der ersten Ecke und bei jedem Wechsel des Knochens `MTX_RESTORE` mit dem
  Slot. Ecke: `(P − T) · R⁻¹ / Einheit` (über 16 Bit abgeschnitten, mit Hinweis), Normale mit dem
  zeilennormierten `R⁻¹`. Alle anderen Listen werden leer.
- Arten der Teile, in dieser Reihenfolge: ohne eigenes Bild mit der Textur des Originals (Texturkoordinaten
  durch die Umkehrung der Texturmatrix in Modus 1); "eye"/"auge" im Material dunkel (`DIF_AMB`, `SPE_EMI`,
  `COLOR`); in der Farbe des Materials (`TEXIMAGE_PARAM` 0, Farbe in `DIF_AMB` bzw. `COLOR`); mit eigenem
  Bild (`TEXIMAGE_PARAM` direkte Farben, Wiederholen, Größe; `PLTT_BASE` mit der Marke `0xC5000000` und der
  Nummer des Bildes ab Bit 13; weißes Licht, die Umgebungsfarbe des Materials bleibt). Die Koordinaten
  eines Dreiecks werden um ganze Wiederholungen verschoben, damit sie klein bleiben. Ändert eine Liste das
  Material, hat sie das Merkmal "Material"; das Spiel stellt es danach wieder her.
- Bilder: PNG, als Größe die nächste Zweierpotenz zur Seite (8 bis 1024; 482 → 512). Mehr als
  `kManyTriangles` (6000) Dreiecke geben einen Hinweis im Bericht.
- Datei (`encode_model_pack`): "SMDL", Version 2, Anzahl Bilder, Anzahl Listen. Je Bild Breite, Höhe,
  Größe des PNG und das PNG (auf 4 Byte aufgefüllt). Je Liste Kennung (FNV-1a über ihre Bytes, 8 Byte),
  Größe in Bytes, Merkmale (Bit 0: Material), Anzahl Wörter, die Wörter, Anzahl und Stellen der Wörter mit
  einer Bildnummer. Alles Little Endian, 32 Bit. Version 1 (ohne Bilder und Merkmale) wird weiter gelesen.

**Im Spiel** (`model_pack.cpp`): `models=` in `game_settings.txt` nennt den Ordner. Hooks am Anfang von
`MI_SendGXCommand` (ITCM, 0x01ffde98) und `MI_SendGXCommandAsync` (0x0205a358) in `config/overrides.txt`,
nach Adresse, weil die Namen im Decomp noch `func_...` sind. Mit diesen beiden schickt `ModelComponents` jede
Display-Liste (`func_0204488c`, `func_02044534` für Billboards). Ist die Größe (r2) eine, für die es einen
Ersatz gibt, wird die Kennung der Bytes ab r1 berechnet. Passt sie, gehen die Wörter des Ersatzes an den
GXFIFO, und r2 wird 0, womit beide Funktionen sofort zurückkehren (die asynchrone ruft vorher ihren
Rückruf, wie bei jeder leeren Liste). Material, Matrizen und Animation hat das Spiel vorher gesetzt. Hat die
Liste das Merkmal "Material", stehen vor und nach ihren Wörtern interne Befehle (0xFF mit zwei Kennwörtern,
`gpu3d_push_material`): die Geometrie merkt sich Textur, Palette, Farbe, Licht- und Glanzwerte und setzt sie
danach zurück, in der Reihenfolge des FIFO. Die Bilder einer Datei werden beim Laden (`model_pack_open`) als
direkte Farben umgerechnet (`texture_pack_convert`) und bei `texture_pack` als Bilder des Hosts eingetragen;
die Bildnummern in den Wörtern bekommen dabei einen Versatz je Datei. Ein `PLTT_BASE` mit der Marke lässt
die Marke stehen; der Textur-Cache nimmt dann das Bild des Hosts statt des VRAMs (fehlt es oder passt die
Größe nicht: grau). Solange
Ersatzmodelle geladen sind, nimmt die Geometrie 16-mal so viele Polygone und Ecken je Bild wie der DS
(`gpu3d_set_raised_limits`); `RAM_COUNT` zählt wie der DS höchstens bis zu dessen Grenzen.

## Challenge bei der Figur

Seit 0.27 (Zweig `mods`) schlägt der Toad in der Eingangshalle des Schlosses (oder die Figur, die ihn
ersetzt) nach seinem Text eine Challenge vor: König Bob-omb besiegen, ohne Schaden zu nehmen. Gewonnen gibt
er einen grünen Stern, den das Programm selbst zählt (`runtime/src/challenge.hpp`, `challenge.cpp`). Alles
läuft über Hooks (`config/overrides.txt`, nach Adresse, weil die Decomp-Konfiguration einige der Funktionen
anders nennt als das Decomp von tangosdev, aus dem die Lage stammt):

- `daKinopio_c::SetState` (ov085, 0x02129524, `Toad::SetState`): von Zustand 1 (Reden, `mState` +0x1fc) nach
  0 heißt, der Text ist zu Ende. In der Eingangshalle (`gCurrentSublevel` 0x0209f2f8 = 2) öffnet sich das
  Textfeld des Fensters, mit der Lage des Toads (+0x5c) und seinem Bereich (+0xcc) für den Stern.
- Das Textfeld zeichnet das Fenster (`frontend_sdl.cpp`, `draw_challenge`) in der Sprache des Programms,
  ASCII wie alle Texte dort. A und B antworten erst, nachdem beide einmal los waren (das A, das den Text des
  Spiels schloss, antwortet nicht mit). Solange es offen ist und während des Levelwechsels bekommt das
  Spiel keine Eingabe, und das A oder B der Antwort sieht es nicht, bis die Taste los ist.
- `daKinopio_c::Behavior` (0x02129878): Hier ruft die Challenge das Spiel auf, mitten in dessen Bild wie
  die Türen des Schlosses: `LoadLevelNoReturn(6, 0, 1, 0)` (0x0202acc0: Bob-omb-Schlacht, Eingang 0,
  Stern 1) und `StartExitFaderWipe(6)` (0x020298fc), oder `dActor_c::Spawn(0xb2, 0x28, …)` (0x02010e2c)
  für den grünen Stern, 0xc8000 über dem Toad. `call_game` sichert die CPU, legt Register und
  Stapelargumente (unter dem Stapel des Aufrufers) an, ruft die Funktion mit `recomp::call` und stellt
  alles wieder her bis auf r0.
- Sternauswahl überspringen: `dScStage_c::Behavior` (0x0202bbbc, `Stage::Behavior`) fordert beim Wechsel
  in ein anderes Level die Sternauswahl an (`SetSceneToSpawn(4)`, `gNextSceneId` 0x02092664), nur solange
  die Blende noch nicht läuft. Danach (Hook „after“) und im Szenen-Hook wird daraus die Bühne (3), solange
  der Levelwechsel der Challenge läuft. `gNextStarId` ist dann 1, wie nach der Auswahl des ersten Sterns.
- Schaden: Jede Änderung der Energie geht über `GiveHealth` (0x0202a814, nur von `daPly_c::Heal`
  gerufen); ein negativer Betrag in Bob-omb-Schlacht (6) beendet die Challenge.
- Sieg: `daBombking_c::EnterDefeated` (ov078, 0x02123a3c) läuft einmal, wenn König Bob-omb besiegt ist.
- Der grüne Stern ist ein normaler Stern (`daStar_c`, 0xb2) mit der Kennung 8 und der Art 2 (wie der eines
  Toads): Mit einer Kennung ab 8 überspringen `InitResources` und `Collect` den Spielstand (kein Bit,
  keine Münzbestleistung), der Spielstand bleibt also gleich. `Collect` (ov002, 0x020e8ef0) gibt 1
  zurück, wenn er eingesammelt ist (Hook davor merkt sich den Stern, „after“ zählt ihn). Um sein `Render`
  (0x020eacf4, `PowerStar::Render`) herum schaltet `gpu3d_set_tint` die Färbung ein und aus, als eigener
  Befehl in der Reihenfolge der Geometrie-Befehle: Die Farben der Vertices werden grün (Rot 72/256,
  Blau 96/256) und ein Polygon im Modus „Decal“ wird „Modulate“, damit die Textur die Farbe nicht
  verdeckt.
- Die Datei `green_stars.txt` liegt neben dem Spielstand (`data\saves`), nur im Fenster (der Testlauf
  bleibt, wie er war): `green_stars=`, `king_bobomb=open|won|claimed`. Ein Sieg wird sofort gespeichert,
  der Stern beim Einsammeln.
- Vor dem ersten Hook prüft `challenge_code_ok`, ob die Literal-Pools von `GiveHealth` und
  `LoadLevelNoReturn` `gPlayerHealth` (0x02092144) und `gCheckpointSublevel` (0x02092118) enthalten. Sonst
  bleibt die Challenge aus und das Protokoll sagt es.

Getestet ist das mit nachgebauten Spielfunktionen (`tests/runtime/challenge_test.cpp`, das Fenster in
`window_challenge_box`), noch nicht mit dem echten Spiel.

## Spiel-Host

`game.cpp` (`run_game`) verbindet alles: ROM laden, Runtime zurücksetzen, Module des übersetzten Codes
registrieren, Firmware-Start, Einsprung. Ein Ticker-Thread fordert im Paced-Modus jede Millisekunde einen Poll an,
damit Interrupts auch in langen Schleifen rechtzeitig ankommen. Zeit- und Bildlimit (`--seconds`,
`--frames`) beenden den Lauf geordnet. Am Ende steht ein Bericht: Bilder, Interrupts je Quelle, Threads,
ARM7-Nachrichten je Kanal, Kartenzugriffe, 3D-Befehle und Polygone, Register und die zuletzt betretenen Funktionen. Dafür setzt der
Recompiler an den Anfang jeder Funktion `RECOMP_ENTER`, das Modul und Adresse in einen Ring von 64 Einträgen
schreibt.

Zur Fehlersuche, wenn das Spiel hängen bleibt (seit 0.8):

- `rom_files.cpp` liest die Dateitabellen des ROMs (FNT, FAT, Overlay-Tabellen) und schreibt beim ersten
  Lesen jeder Datei `file: frame N, PFAD (GRÖSSE bytes)` ins Protokoll (erneut mit `again`, wenn sie nach
  mehr als 10 Sekunden wieder gelesen wird); der Bericht nennt die zuletzt gelesenen.
- Ändert sich 180 Bilder lang nichts auf den Bildschirmen (Prüfsumme beider Bilder) und kommt kein neues
  3D-Bild, schreibt der Host `stall:` mit jedem Thread (Startadresse, wie oft er lief, Stapelzeiger, seine
  letzten Funktionen und eine geratene Aufrufkette: Rücksprungadressen auf seinem Stapel hinter BL/BLX)
  und den Anzeige-Registern beider Engines, VRAMCNT und den Display-Captures. Der Bericht nennt die längste
  solche Pause; reicht sie bis zum Ende, meldet das Starterprogramm einen vermutlichen Hänger.
- `--shot-pairs` macht zu jedem Bildschirmfoto eines vom nächsten Bild (Spiele, die 3D abwechselnd auf
  beide Bildschirme legen), und der Bericht zeigt die letzten beiden Bilder.
- Im Fenster schreibt F12 dasselbe wie `stall:` ins Protokoll, mit einem Bildschirmfoto `f12_BILD.png` im
  Ordner von `--screenshots` (vom Starterprogramm: `data/screens/fenster`).

Ruft das Spiel Code auf, an dem keine übersetzte Funktion beginnt, schreibt der Host eine Zeile
`missing entry: MODULE ADRESSE arm|thumb after MODUL:ADRESSE` (dazu die Maschinenwörter um das Ziel und am
Anfang der zuletzt betretenen Funktion) und beendet den Lauf mit Code 1. Das Modul bestimmt `module_at`:
ein residentes Modul über seinen Adressbereich, ein Overlay nur, wenn es gerade geladen ist. Das
Starterprogramm lernt daraus den Einsprung (siehe RECOMPILER.md).

Stürzt das Programm hart ab (Speicherzugriffsfehler, Stapelüberlauf), schreibt `crash.cpp` noch Art des
Absturzes, Register und die letzten Funktionen nach stderr und beendet es mit Code 3. Dafür haben die
Koroutinen-Stacks unter Linux eine Schutzseite (Windows-Fibers haben sie ohnehin), und das Spielprogramm
bekommt unter Windows 16 MiB Stack für den ersten Thread statt 1 MiB.

    SM64DS-Game --rom DATEI [--extract ORDNER] [--save DATEI] [--seconds N] [--frames N]
                [--game-language en|fr|de|it|es] [--ui-language en|de] [--virtual] [--status N] [--dump ADRESSE ANZAHL]
                [--screenshots ORDNER] [--shot-every N] [--shot-pairs] [--window] [--scale N] [--fullscreen]
                [--input BILD+BILDER=WAS,...]

Das Starterprogramm baut dieses Programm auf dem PC des Nutzers (`tools/launcher/build_game.cpp`): unter
Windows mit llvm-mingw, das es einmalig lädt und per SHA-256 prüft; die Objekte werden parallel übersetzt
und über einen Schlüssel aus Quelltext, Headern, Flags und Compiler wiederverwendet. Liegt SDL3 im
Paket (`sdl3/`: Header, Importbibliothek, `SDL3.dll`), wird das Spiel mit Fenster gebaut und `SDL3.dll`
neben das Spiel kopiert.

## Tests

- `build/runtime_tests`: Unit-Tests für Speicherkarte, VRAM-Zuordnung, Divider, Wurzel, Timer,
  Anzeige-Timing, DMA, FIFO, Interrupt-Eintritt, CP15 und BIOS (LZ77-Daten von ndspy); 2D-Grafik mit
  selbst gebauten Grafikdaten, deren Pixel von Hand nach GBATEK berechnet sind, und ein Vergleich des
  schnellen OBJ-Wegs mit dem allgemeinen (300 zufällige OBJs); PNG-Prüfsummen und -Aufbau; Eingabe; mit
  SDL3 das Fenster auf SDLs Offscreen-Treiber (Bild zurückgelesen, Tasten, Gamepad, Maus, F12, Schließen).
  Die Dateitabellen des ROMs: Namen mit Unterordnern, Overlays, ein Ordner in sich selbst, Größen über das
  Ende hinaus und 300 zufällig beschädigte Tabellen.
  3D: Matrizen und Stapel, gepackte Befehle und DMA, Culling, Tiefe, Clipping, Texturen (auch
  4x4-komprimiert und perspektivisch), Transparenz, Swap erst in der VBlank, Licht, Tests, Streifen, Toon
  und Highlight, Nebel und Kanten, Schatten, Display-Capture, das 3D-Bild auf dem Bildschirm; die erwarteten
  Werte sind von Hand nach GBATEK berechnet. Absichtlich eingebaute Fehler (Vorzeichen beim Culling,
  Reihenfolge der Matrixmultiplikation, Streifen, lineare statt perspektivischer Interpolation, ...)
  finden sie alle.
  Ton: jede Kanalart der Sound-Hardware (Lautstärke, Panorama, Schleifen, ADPCM, PSG, Rauschen,
  Capture), die Tabellen des Treibers, Sequenzen mit Noten, Variablen, Schleifen und Aufrufen, Parameter
  über den FIFO in der Nummerierung von 2004, direkte Kanäle mit Timer und die Hüllkurve; eingebaute Fehler
  (vertauschte Befehlsnummern, falsche Hüllkurve) finden sie.
  Ersatztexturen: Umrechnen der Größen und des Alphas, Cache mit Ersatz, F5 (Bild weg: wieder das
  Original), ein Bild aus `gesehen/` unverändert zurückgelegt ergibt dieselben Texel, der Prozessor-
  Renderer zeichnet ein 4-mal so großes Bild mit der Kante an der richtigen Stelle (1x und 2x).
  Mit SDL3 bauen: `cmake -B build -DSDL3_DIR=.../lib/cmake/SDL3`.
- `build/assets_test`: der Export mit selbst gebauten Dateien: PNG-Dateien, die Pythons zlib erzeugt hat
  (`tests/assets/make_png_vectors.py`: alle Filter, Paletten mit tRNS, 1 und 16 Bit, Adam7), PNG und
  Deflate hin und zurück, LZ77 mit und ohne Kennung, ein Modell mit zwei Knochen (Texturen, Kennung gleich
  an anderer VRAM-Stelle, 4x4-Blöcke in allen Modi, OBJ mit von Hand gerechneten Positionen), 2D-Bilder,
  Billboards und ausgeblendete Materialien, NARC-Archive mit und ohne Namen, der ganze Export (auch mit
  Archiven); je 6000 beschädigte Modelle und Archive und 20000 beschädigte PNG/zlib-Daten (auch mit
  AddressSanitizer) stürzen nicht ab. Eigene Modelle: OBJ (Fächer, negative Indizes, Normalen nach
  außen), COLLADA (Knoten-Transformationen, Z_UP, polylist mit Viereck, doppelte Teile), 3000 beschädigte
  Dateien; der Ersatz (Platz und Größe, umgedrehter Umlaufsinn, `MTX_RESTORE`, Normalen, Texturkoordinaten
  in 1/16 Texel, dunkle Augen mit dem Material danach, zweite Liste leer), die Datei, und der Ordner
  `data/modelle` gegen ein gepacktes Modell und eines in einem Archiv.
- `build/runtime_tests` (Ersatzmodelle): eine Liste im RAM, deren Kennung eine Datei nennt, wird als deren
  Befehle gezeichnet (das Bild zeigt es) und die Länge der Sendung 0; eine gleich lange andere und eine
  anders lange gehen unverändert durch; mit Ersatz passen 3000 Polygone in ein Bild, ohne 2048.
- `build/runtime_tests` (Draufsicht): die Matrix mit einer Blickmatrix wie `G3i_LookAt_` (Mario in der Mitte,
  oben die Blickrichtung, rechts im Uhrzeigersinn, nicht gespiegelt, Schnitt über Mario und Tiefe darunter,
  „fest“, senkrecht nach unten, nicht umkehrbar); die zweite Liste nur aus perspektivischen Zeichnungen
  über den ganzen Bildschirm, ihr Bild von Hand berechnet, vom Thread der großen Bilder und über dem
  Hintergrund; ohne gültige Matrix und ausgeschaltet keine; `BOX_TEST` für sie; die Hooks mit einer
  Kamera und einer Figur im RAM (jede Bedingung von `BeforeRender`, außer Reichweite, nach einer halben
  Sekunde ohne Kamera); im Fenster V, das Bild erst nach der Kamera, keine Berührung darauf, die drei
  Zeilen in F10, R3 lang und kurz, gespeichert.
- `build/runtime_tests` (Sprache): die Zeilen „Language“ und „Game text“ in F10, sofort auf Deutsch, der
  Neustart erst beim Schließen und nur bei einer anderen Spielsprache, die Kommentare in der Datei auf
  Deutsch, ein zweites `frontend_open` behält das Fenster; das Lesen der Sprachnamen.
- `tests/assets/blender_import_test.py`: die exportierten OBJ/MTL/PNG in Blenders eigenem Importer (Blender
  als Python-Modul, `pip install bpy`, über `BPY_PYTHON`): Teile, Ecken, Flächen, Material, geladene Textur,
  Texturkoordinaten. Ohne bpy übersprungen.
- `build/render3d_gl_test`: zusätzlich Ersatztexturen auf beiden Renderern; wo sie sich unterscheiden, nur
  um einen Nachbartexel an Texelgrenzen.
- `tests/runtime_asm_test.py`: zwei Assemblerprogramme, recompiliert und auf der Runtime ausgeführt.
  `boot.s` macht, was ein SDK-Spiel beim Start macht (CP15, IRQ-Stack und -Handler, Warteschleife auf
  einen Zähler aus dem Handler, BIOS-Waits aus ARM und Thumb, Divider, Wurzel, DMA, Timer). `threads.s`
  ist ein kleines SDK-Thread-System: drei Threads (einer in Thumb), erst abwechselnd über
  `ARMSaveContext`/`ARMRestoreContext`, dann per Timer-Interrupt unterbrochen.
- Die Differenztests (`tests/difftest.py`) laufen auf dem Speichersystem der Runtime.
- `tests/rom_boot_test.py`: `tests/asm/rom/game.s` als kleines `.nds` mit SDK-artigem Start: Handshake, Uhr,
  ROM-Lesen per CPU und per DMA, Spielstand schreiben und in einem zweiten Lauf wieder lesen, Sound-Listen
  und Alarme, eine Sequenz mit Bank und Wellenarchiv (die WAV-Datei muss sie mit der erwarteten Länge,
  dem erwarteten Einsatz und Pegel enthalten), VBlank-Zähler, Firmware-Werte, Eingaben nach Zeitplan; einmal mit verschlüsselter Secure
  Area. Das Spiel färbt beide Bildschirme und zeichnet oben ein grünes 3D-Dreieck (über GXFIFO); die
  Bildschirmfotos (mit zlib dekodiert, auch die Bildpaare) und das Textbild müssen es zeigen. Das ROM hat
  ein kleines Dateisystem; das Protokoll muss die gelesene Datei nennen und der Bericht Anzeige und Threads.
  Ein Lauf über 260 Bilder muss das stehende Bild der Endschleife als `stall:` melden, mit der Aufrufkette.
  Mit SDL3 läuft es zusätzlich einmal im (Offscreen-)Fenster. Ein Lauf mit `--restart-at 30:de` startet
  mitten im Lauf neu, im selben Fenster, und das Spiel sieht danach Deutsch in der Firmware (vorher
  Englisch); den Spielstand liest es wieder.
- `tests/launcher_build_test.py`: das Starterprogramm baut dasselbe Spiel und startet es (zweiter Lauf
  verwendet alles wieder), mit SDL3 auch für sich aus `game_settings.txt` und `config.json` im Fenster; mit
  `MINGW_CXX` zusätzlich als Windows-Programm gebaut, mit `MINGW_SDL3` mit Fenster. Erst auf Englisch; mit
  `"language": "de"` in der von Hand geänderten `config.json` spricht der zweite Lauf Deutsch und lässt die
  Datei, wie sie ist. Dazu das ROM aus `config.json` und eine kaputte Datei.
- `tests/launcher_test.py`: Prüfung, Recompilation, Fehlerwege, Export und Modelle auf Englisch, dazu
  `--language de` und `language=de` aus der Datei des Spiels.

## Noch offen

- **Grafik:** Kantenglättung (Anti-Aliasing) und die genauen Kantenregeln der 3D-Hardware; im 2D Mosaik
  und Main-Memory-Display. Auf der Grafikkarte: Vierecke als zwei Dreiecke (nur sichtbar, wenn ihre
  Attribute nicht in einer Ebene liegen), Kanten auch dort, wo sich Polygone verschiedener IDs schneiden;
  die 2D-Mischung des großen Bildes läuft noch auf dem Prozessor.
- **Ton:** Capture im Modus „addieren“, das Mikrofon; die Befehlsnummern von 2004 am echten Spiel bestätigen;
  Feinheiten, die erst beim Hören auffallen.
- **Das echte Spiel:** was der Testlauf mit dem ROM zeigt (unbekannte Anfragen, fehlende Register,
  die zwei unaufgelösten Sprünge im ITCM).
