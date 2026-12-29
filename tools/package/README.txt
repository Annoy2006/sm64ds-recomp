SM64DS-Recomp {VERSION}
===================

A private experiment: Super Mario 64 DS as a native PC program, by static recompilation.
This package contains NO game. It only works with your own dump of your own cartridge.

Language: the program and the game start in English. To switch, press F10 in the game's
window: "Language" (the program: English or Deutsch) and "Game text" (the game: EN FR DE IT ES).
Or in config.json: "language": "de" and "game_language": "de". The German version of this file is
LIESMICH.txt; it also lists what changed in earlier versions.

Paths and settings: config.json next to SM64DS-Recomp.exe (section "config.json" below).


Legal
-----
- SM64DS-Recomp is an unofficial fan project. It is not affiliated with Nintendo and not supported
  or reviewed by Nintendo.
- "Super Mario 64 DS", "Nintendo DS", "Nintendo" and the game's names and characters are
  trademarks of Nintendo. They are named here only to say which game the program works with.
- This package contains no game and nothing from it: no code, graphics, music or other data of
  Nintendo. It only works with a dump of your own cartridge. Do not download ROMs from the
  internet.
- Everything the program makes from your ROM (the folder data\: extracted files, translated code,
  the built game, screenshots, save files and anything exported) is protected by copyright and only
  for you. Do not pass it on or upload it. The same goes for models and pictures from other games.
- The program is free. If you paid for it, you were cheated.
- SM64DS-Recomp's code is under the MIT license (LICENSE.txt). Third-party parts have their own
  licenses (folder licenses\): SDL3 (zlib), dsd (MIT) and the configuration of the SM64DS decomp
  project (MIT). No warranty: use at your own risk.
- This is not legal advice. What is allowed with dumps depends on the country.


What the program does
---------------------
1. It reads config.json next to it (in the package; if it is missing, it makes it). If the path of your dump of
   Super Mario 64 DS (.nds, "rom") is in it, it takes it without asking; otherwise it asks with
   a file dialog and puts the path in.
2. It checks the dump: game code, region, revision, header checksum.
3. It extracts it with dsd (tools\dsd.exe).
4. It checks whether the configuration of the SM64DS decomp project (function boundaries and
   function names) fits your ROM. If not, it makes its own with "dsd init" (a few minutes).
5. It translates all of the game's code (main program, ITCM, DTCM, all overlays) to C++.
6. It builds the game program from it (data\build\SM64DS-Game.exe). For that it downloads the
   free C++ compiler llvm-mingw from GitHub the first time (181 MB, about 690 MB unpacked in the
   folder tools\). It asks first, and checks the download by its SHA-256 checksum. The first
   build takes a few minutes; after that, unchanged files are reused.
7. It starts the game for a test run of 60 seconds without a window and takes a screenshot of
   both screens every 5 seconds, plus one of the frame after it (data\screens\). To get past
   the title screen, the test run touches the lower screen or presses A or Start half a second
   after each screenshot. It plays with a copy of your save file (data\saves\testlauf.sav); your
   real save file stays as it is. If the game calls code at a place the recompiler did not
   know, the program remembers the place (data\learned_entries.txt), translates and builds
   again (only changed files) and starts once more, up to 40 times.
8. It writes a report to data\report.txt: how far the game got in the test run, with a rough
   text picture of the screens.
9. It asks whether to start the game in the window now ("start_game" in config.json: also without
   asking, or not at all). Later you start it directly with Spielen.bat ("play", next to
   SM64DS-Recomp.exe), without translating and building.

New in 0.27: a challenge at the figure in the main hall, with green stars.
  - Talk to the Toad (or your own figure that replaces it) in the castle's main hall. When its text
    is over, a text box opens: it offers you a challenge, beat King Bob-omb without taking damage.
  - The DS's A (keyboard D) = "Yes, let's go!": the program sends you straight into Bob-omb
    Battlefield, to the first star (King Bob-omb), without the star select. The DS's B (keyboard S)
    = "No": nothing happens. The text box names the buttons as your gamepad has them: with the "DS"
    layout the DS's A is the right button, "B" on Xbox pads and the ROG Ally.
  - In Bob-omb Battlefield any damage (a hit, fire, a fall that costs health) ends the challenge; a
    notice says so. Leaving the course before the win stops it.
  - Beat King Bob-omb without damage and a notice says "Done!". Collect the game's star as always.
    Back in the main hall, talk to the figure again: it gives you a green star. It appears above the
    figure; collect it.
  - The green stars are a collection of their own: the program counts them in
    data\saves\green_stars.txt and shows the number in the main hall at the top in the middle. Your
    save file (ASMP.sav) and your stars in the game stay as they are. On collecting it the game
    shows its star message and asks about saving; that is harmless.
  - Each challenge has one green star. So far there is one; you can play it again, but get its star
    only once.
  - If the game's code is not as expected (another version than the European one), the challenge
    stays off; the log (data\logs) says so. The game then runs as before.

New in 0.26: own figures with their pictures and bones, for example another Toad.
  - Put the figure and its picture into a folder named like the model it is to replace. Toad is
    called kinopio in the game:
      data\modelle\kinopio\npc.dae
      data\modelle\kinopio\texture.png
    Then run Modelle-einbauen.bat (or SM64DS-Recomp.exe) and start the game again.
  - This replaces EVERY Toad, not only the one in the entrance hall: the game draws them all with the
    same model.
  - Pictures and colors: the figure gets the pictures (textures) and colors of its materials from its
    file (.dae; for .obj from the .mtl beside it). The picture must be beside the model file or in the
    subfolder the file names. PNG up to 1024 pixels; other sizes are stretched to the next power of
    two (482 to 512). If a picture is missing, the report says so, and those parts get the original's
    texture.
  - Bones: the figure moves with the original (Toad turns its head, moves arms and feet). Each part
    follows the original's bone nearest to it. If the figure has a skeleton (an armature in Blender),
    each joint follows one bone. A joint named like a bone of the original, or like the end of its
    name ("head" for "kinopio_head"), follows exactly that one. The report shows the mapping
    ("head -> ..."). If one is wrong, rename the joint in Blender and convert again. You see the
    bones' names in the exported model (kinopio.obj from Texturen-exportieren.bat): each part there is
    named like its bone.
  - Size and place: a figure higher than wide is made as high as the original and stands on the same
    ground.
  - Poses: if the figure has several versions of the same part (HandR00 to HandR06 for different hand
    poses), only the first is taken; the report names those left out. The figure's own animations are
    not taken, only the original's movements.
  - Triangles: your figure has about 21,000, a DS Toad a few hundred. That costs time in every picture
    (measured here: about 10 ms per figure on a fast processor), and the game can get slower in that
    room. If it is too slow, make the figure smaller in Blender with the "Decimate" modifier (e.g.
    ratio 0.2) and export it again. From 6000 triangles on, the report says so.
  - New and only checked with test data and a rebuilt Toad skeleton, not with your game and not on
    Windows: send me the report's lines about kinopio and tell me what you see.

In 0.25: config.json. All paths and settings are now in one file next to SM64DS-Recomp.exe
(section "config.json" below). It is in the package already; any text editor can change it.
  - Put the path of your dump in ("rom"), and SM64DS-Recomp.exe starts without questions. If you
    choose it in the file dialog, the program puts it in by itself.
  - "start_game": "yes" starts the game after building without asking; with "test_run_seconds": 0
    there is no test run either. Only what changed is built.
  - The game (also through Spielen.bat) reads its settings from config.json at its start, and F10
    saves into it. Your comments (// ...) and your layout stay as they are.
  - If the file has an error, SM64DS-Recomp.exe says in which line and column and changes nothing.
    The game then starts with the defaults and says so in the window.
  - The settings used to be in data\build\game_settings.txt. It is still there, but only with the
    paths the program writes itself. If you start 0.25 with a data\ folder of an older version,
    it takes that folder's settings into config.json once (those still at their default there).
  - New and only checked with test data, not with your game and not on Windows itself.

In 0.24: languages. The program and the game start in English now; both can be switched.
  - The program's language: English or German. In F10 the row "Language" ("Sprache" in German).
    It applies at once to the settings panel, the notes in the window and the window title, and
    from the next start to SM64DS-Recomp.exe as well (questions, report).
    For one run:  SM64DS-Recomp.exe --language de
  - The game's language: English, French, German, Italian or Spanish (texts, menus, star names).
    In F10 the row "Game text" ("Spieltext"): EN FR DE IT ES. The game reads its language only
    when it starts, as on the DS. So it starts again when you close F10: in the same window, from
    the beginning as when switched on. What you did in the game since you last saved is lost then;
    the save file itself stays. While the restart is pending, F10 says so in orange.
  - In config.json: "language": "en" or "de", "game_language": "en", "fr", "de", "it" or "es".
  - The folders in the package and in data\ keep their German names (Spielen.bat, data\modelle,
    data\textures\ersetzen ...).
  - New and only checked with test data, not with your game: whether the game's texts really
    change language shows only with your dump.

What else is in it (see LIESMICH.txt for each version's details):
  - 2D and 3D graphics, sound, keyboard, mouse and gamepad, in a window or fullscreen.
  - The 3D picture at up to 8 times the DS's resolution, drawn by the graphics card (OpenGL 3.3)
    or the processor, and in true 16:9: the camera shows more at the sides.
  - One big picture with the touchscreen small at the bottom right (in menus and minigames the
    touchscreen is big), or both screens one above the other.
  - The small picture can show a top view instead: the 3D world from above around Mario.
  - The left stick steers Mario steplessly, the right stick turns and zooms the camera.
  - Textures can be exported (Texturen-exportieren.bat) and replaced with your own, larger ones
    (data\textures\ersetzen); own 3D models (.dae, .obj) can replace the game's
    (data\modelle, then Modelle-einbauen.bat).


Controls in the window
----------------------
Keyboard (by the keys' places):
  Arrow keys          D-pad
  D / S / W / A       A / B / X / Y  (arranged like the DS's buttons: right, bottom, top, left)
  Q / E               L / R
  Enter               Start
  Backspace           Select
  Tab                 swap the big and the small picture (until the next scene)
  V                   small picture: touchscreen or top view (the 3D world from above)
  F10                 settings: 3D resolution (auto, 1x to 8x), 3D drawn by (graphics card or
                      processor), layout, 16:9 or 4:3, size of the small picture, fullscreen,
                      gamepad buttons, stick (stepless or 8 directions), running with the stick,
                      camera (normal or inverted), small picture (touchscreen or top view), the
                      top view's reach and alignment, the program's language (English/Deutsch)
                      and the game's (EN FR DE IT ES; the game then starts again on closing).
                      Arrows up/down: row, left/right or the mouse: change. F10, Enter or Esc
                      closes (the choice stays saved)
  F5                  load own textures from data\textures\ersetzen again
  F11                 fullscreen on/off (Esc: fullscreen off)
  F12                 write the game's state to the log, with a screenshot (to find faults)
  M                   sound off/on (volume: "volume" in config.json)
Mouse: left button on the touchscreen's picture (small at the bottom right or big) = touchscreen.
Gamepad (XInput like Xbox pads and the ROG Ally, PlayStation, Switch and others SDL knows):
  the four buttons on the right by their place as on the DS (right A, bottom B, top X, left Y)
  or, switched in F10 under "Gamepad", by their letters (A = A, B = B, X = X, Y = Y).
  Shoulder buttons and triggers = L/R, Start/Menu = Start, Back/View = Select, D-pad = D-pad.
  Left stick: stepless in the courses (lightly = walk, all the way = run), like the D-pad in
  menus; switchable to 8 directions in F10 under "Stick" (then all the way: run, holds Y as
  well). Right stick: sideways turns the camera, the further the faster (F10: "Camera"); up
  brings it closer, down moves it further away (near, far, Mario's eyes).
  Press the left stick = settings (the D-pad chooses, A or B closes), press the right stick =
  swap the pictures, hold the right stick for half a second = top view on/off.
Quitting: close the game's window. The black console window next to it belongs to it (please
leave it open); the log is in data\logs\game-window.log.


Use
---
1. Unpack the whole ZIP file, e.g. to Documents\SM64DS-Recomp.
   Not to "C:\Program Files": the program may not make files there.
2. Double-click SM64DS-Recomp.exe.
   Windows SmartScreen may say "Windows protected your PC" because the program is not signed:
   "More info", then "Run anyway".
3. Choose your dump in the file dialog. Or put its path into config.json first ("rom", see
   below).
4. At the next start the program takes the dump from config.json without asking.
   You choose another dump with:  SM64DS-Recomp.exe --choose-rom  (or in config.json)

Moving from an older version: move the folder tools\{LLVM_MINGW}\ from the old folder into the
new version's tools\ folder, then the compiler is not downloaded again. The file
data\learned_entries.txt can go into the new data\ folder (make the folder first); then nothing
needs to be learned again. Your save file is data\saves\ASMP.sav. From 0.25 on, copy your
config.json over the new version's; then the ROM's path and your settings stay.


Your data
---------
Everything made from the ROM is in the folder data\ next to the program:
  data\extract\   the extracted ROM
  data\gen\       the translated game code (C++)
  data\build\     the built game program, its intermediate files and game_settings.txt (paths)
  data\saves\     save files (e.g. ASMP.sav; testlauf.sav is the copy for the test run)
  data\config\    an own configuration (only if needed)
  data\logs\      logs of dsd, of building, of the test run (game.log, with its sound as
                  testlauf.wav) and of playing in the window (game-window.log)
  data\screens\   screenshots of the last test run (last-hires.png: the last frame at 4x);
                  in fenster\ those from playing in the window (F12 and the last frame on quitting)
  data\textures\  export\: the exported textures, ersetzen\: your replacements
  data\modelle\   your own models; gebaut\: converted for the game
  data\learned_entries.txt  entries learned in the test run (may be deleted)
  data\report.txt the report
These files come from your game: please do not pass them on.
You can delete the folder data\ at any time; the program makes it again. config.json is not in
it and stays.


config.json: paths and settings
-------------------------------
config.json is next to SM64DS-Recomp.exe (with --data FOLDER in that folder), every setting at its
default; if it is missing, the program makes it. Change it with any text editor (e.g. right click,
"Open with", Notepad). SM64DS-Recomp.exe reads it at every start, the game too, and F10 in the game
writes its changes into it. This is what it looks like (shortened):

  {
    "rom": "C:/Users/Name/Downloads/Super Mario 64 DS (Europe).nds",
    "data": "data",
    "test_run_seconds": 60,
    "start_game": "ask",

    "language": "en",
    "volume": 100,
    "fullscreen": false
  }

Rules:
  - Text in quotes, numbers without, on and off as true and false.
  - A comma after every entry but the last.
  - Paths with / or with a double \\ ("C:\\Games\\Mario.nds"); single \ mostly work as well.
    Relative paths start at config.json's folder ("Mario.nds" = next to the program).
  - Comments with // or /* */ are allowed and stay.
  - An error (a missing comma, quote ...): SM64DS-Recomp.exe names the line and column and changes
    nothing. Deleted, the program makes the file again with the defaults.
  - Options at the start (--rom, --data, --language, --game-seconds) count for that start only.

For SM64DS-Recomp.exe:
  rom               the path of your dump (.nds). Empty: the program asks and puts it in.
  data              the folder for everything made from the ROM (default "data").
  arm7_bios         the path of your console's ARM7 BIOS, only for encrypted dumps.
  test_run_seconds  the test run's length in seconds (60; 0 = no test run).
  start_game        start the game after building: "ask", "yes" or "no".
For the game (all but scale, volume, touch_scenes and texture_dump also in F10):
  language          the program's language: "en" or "de"
  game_language     the game's language: "en", "fr", "de", "it" or "es"
  fullscreen        fullscreen: true or false
  scale             window size at the start: 1, 2, 3 ... (0 = to fit the screen)
  volume            volume in percent (0 = no sound, up to 400)
  resolution        3D resolution: 1 to 8 (times the DS's) or "auto" (to fit the window)
  renderer          3D drawn by: "gpu" (graphics card) or "cpu" (processor)
  layout            "single" (one big picture, the other small at the bottom right) or "dual"
  aspect            the big picture: "16:9" or "4:3"
  map_size          the small picture's height in percent of the window's (15 to 50)
  touch_scenes      scenes with a big touchscreen (empty = the default; see LIESMICH.txt, 0.13)
  pad               gamepad buttons: "ds" (by their place) or "xbox" (by their letters)
  analog            left stick stepless (true) or in 8 directions (false)
  stick_run         with "analog": false the stick pushed all the way runs (true) or not (false)
  camera_invert     the right stick turns the camera the other way (true) or normally (false)
  top_view          small picture: top view (true) or touchscreen (false)
  top_zoom          the top view's reach: "near", "middle" or "far"
  top_turn          the top view turns with the camera (true) or stays fixed (false)
  texture_dump      write every texture drawn to data\textures\gesehen (true/false)
Entries starting with _ (like "_info") are notes. Unknown names (misspelt?) are named in the
report and left out.


If something goes wrong
-----------------------
- The report (data\report.txt) and the logs in data\logs\ say what happened.
- Downloading the compiler needs an internet connection to github.com. If it fails, just start
  the program again.
- Building can be slower while the virus scanner checks the new files.
- "The ROM is encrypted": some dumps contain the secure area encrypted. Then the program asks
  for the ARM7 BIOS of your own console (e.g. biosnds7.rom, saved from your console with
  GodMode9 or a DS dumper) and puts its path into config.json ("arm7_bios").


Contents and licences
---------------------
SM64DS-Recomp.exe   this project (the launcher with the recompiler built in)
README.txt          this file; LIESMICH.txt is the German version
config.json         the path of your dump and all settings (see above), with any text editor
runtime\            this project: the runtime's source code, from which the game program is built
Spielen.bat         made at the first build: starts data\build\SM64DS-Game.exe
Texturen-exportieren.bat
                    gets textures, models and 2D graphics from your ROM (data\textures\export)
Modelle-einbauen.bat
                    converts your own models from data\modelle for the game
sdl3\               SDL {SDL3_VERSION} (window, input), unchanged, zlib licence
                    https://github.com/libsdl-org/SDL
                    licenses\SDL3-LICENSE.txt
                    SDL3.dll is copied next to the built game program.
tools\dsd.exe       dsd {DSD_VERSION} by Aetias, unchanged, MIT licence
                    https://github.com/AetiasHax/ds-decomp
                    licenses\dsd-LICENSE.txt
decomp\config\      configuration of the SM64DS decomp project (as of {DECOMP_COMMIT}), MIT licence
                    https://github.com/tangOS-decomps/sm64ds-decomp
                    licenses\sm64ds-decomp-LICENSE.txt
                    Holds only addresses, sizes and names, no game code.
tools\{LLVM_MINGW}\
                    downloaded only at the first build: llvm-mingw by Martin Storsjö,
                    https://github.com/mstorsjo/llvm-mingw (LLVM: Apache-2.0 with LLVM exception;
                    mingw-w64: its own free licences; licence texts in the downloaded folder).
                    The built game program contains parts of its runtime libraries.
