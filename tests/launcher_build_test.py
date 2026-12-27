#!/usr/bin/env python3
"""End-to-end test of the launcher's build step: the stand-in game of rom_boot_test.py (tests/asm/rom/game.s)
is put into a .nds file that looks like the EU release (game code ASMP, valid header checksum), with an
extract folder and a dsd config whose module hash fits. The launcher (Linux build, copied into a kit folder
like the Windows package) then recompiles it, builds the game program from runtime/src and the generated
code with the given compiler, and starts it for a short test run. The stand-in game calls a computed address
in the middle of a function, which no symbol names: the launcher must learn it from the game's log, build
again and start again. Checked: the report shows the build, the learned entry and a run up to the time
limit; a second run learns nothing new and reuses every object and the link.

If the CMake build has SDL3 (rom_boot_test.sdl3_lib), the kit gets it as sdl3/: the game is built with the
window, and then started by itself from the game_settings.txt the launcher wrote, on SDL's offscreen driver.

With MINGW_CXX set to an x86_64-w64-mingw32-clang++ (llvm-mingw), the game is also cross-built for Windows
through the same code path (not run); with MINGW_SDL3 set to SDL3's x86_64-w64-mingw32 folder (from
SDL3-devel-*-mingw.zip), with the window.

    python3 tests/launcher_build_test.py
"""

import os
import pathlib
import shutil
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rom_boot_test  # noqa: E402
from difftest import BUILD, ROOT, run  # noqa: E402
from launcher_test import crc16_modbus, fxhash64  # noqa: E402

WORK = BUILD / "launcher-build"


def make_project(work):
    """ROM, extract folder and dsd config for the stand-in game. Returns (rom, extract, config)."""
    arm9 = rom_boot_test.assemble(work)
    rom = bytearray(rom_boot_test.make_rom(arm9))
    rom[0x0C:0x10] = b"ASMP"
    rom[0x15E:0x160] = struct.pack("<H", crc16_modbus(rom[:0x15E]))
    rom_path = work / "Super Mario 64 DS (Test).nds"
    rom_path.write_bytes(rom)

    extract = work / "extract"
    (extract / "arm9").mkdir(parents=True)
    (extract / "arm9/arm9.bin").write_bytes(arm9)
    (extract / "arm9/arm9.yaml").write_text(f"base_address: {rom_boot_test.BASE}\nentry_function: {rom_boot_test.ENTRY}\n")
    (extract / "config.yaml").write_text("arm9_bin: arm9/arm9.bin\narm9_config: arm9/arm9.yaml\n")

    config = work / "config"
    config.mkdir()
    shutil.copy(work / "symbols.txt", config / "symbols.txt")
    (config / "relocs.txt").write_text("")
    (config / "delinks.txt").write_text("")
    (config / "config.yaml").write_text(
        "rom_config: ../extract/config.yaml\nmain_module:\n  name: main\n"
        f"  object: {(extract / 'arm9/arm9.bin').resolve()}\n  hash: {fxhash64(arm9):016x}\n"
        "  delinks: delinks.txt\n  symbols: symbols.txt\n  relocations: relocs.txt\nautoloads: []\noverlays: []\n")
    return rom_path, extract, config / "config.yaml"


def launcher(kit, *args):
    p = subprocess.run([str(kit / "SM64DS-Recomp"), *map(str, args), "--yes"], capture_output=True, text=True,
                       stdin=subprocess.DEVNULL, timeout=900)
    return p.returncode, p.stdout + p.stderr


def expect(out, *needles):
    missing = [n for n in needles if n not in out]
    if missing:
        print(out)
        sys.exit(f"missing in the launcher output: {missing}")


def main():
    run(["cmake", "--build", str(BUILD), "--target", "launcher", "recomp"])
    if WORK.exists():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True)
    rom, extract, config = make_project(WORK)
    kit = WORK / "kit"
    kit.mkdir()
    shutil.copy(BUILD / "SM64DS-Recomp", kit / "SM64DS-Recomp")
    shutil.copy(ROOT / "config/overrides.txt", kit / "overrides.txt")
    sdl3 = rom_boot_test.sdl3_lib()
    if sdl3:
        (kit / "sdl3").mkdir()
        for sub in ("include", "lib"):
            (kit / "sdl3" / sub).symlink_to(sdl3.parent / sub)
    cxx = shutil.which("clang++")
    common = ["--rom", rom, "--extracted", extract, "--decomp-config", config, "--runtime", ROOT / "runtime"]

    code, out = launcher(kit, *common, "--cxx", cxx, "--game-seconds", "3")
    if code != 0:
        print(out)
        sys.exit(f"launcher exited with {code}")
    mid = next(value for sym, value, *_ in rom_boot_test.elf_symbols(WORK / "game.elf") if sym == "helper_mid")
    # English by default.
    expect(out, "Language: English", "Game code:       ASMP (Europe)", "It fits your ROM", "Building the game", "Compiler: " + cxx,
           "Test run", f"Round 1: learned entry main {mid:#010x} (ARM), entered last: main:",
           "    code at ", "Result: The game ran until the time limit", "boot: ", "end: time limit reached (3 s)",
           "----- report -----", "Screenshots", "last.png", "screens at frame",
           "Sound: ", "0.5 s of it audible, loudest point -12.0 dB.", "1 pieces of music and sounds (sequences) started, 1 notes",
           "Recording to listen to: ", "testlauf.wav")
    if "Nothing was to be heard in the test run" in out or not (kit / "data/logs/testlauf.wav").exists():
        sys.exit("the test run's sound is missing")
    if sdl3:
        expect(out, "Playing", "Keys:   arrow keys = D-pad", "(\"Language\": English or Deutsch, at once)")
    else:
        expect(out, "Built without SDL3")
    if "Round 2" in out:
        print(out)
        sys.exit("more than one round of learning")
    learned = (kit / "data/learned_entries.txt").read_text()
    if f"main {mid:#010x} arm  # after main:" not in learned:
        sys.exit(f"learned_entries.txt does not hold the entry:\n{learned}")
    game = kit / "data/build/SM64DS-Game"
    if not game.exists():
        sys.exit("no game program built")
    # The test run presses buttons by itself: it plays on a copy of the save file, the real one stays untouched.
    save, test_save = kit / "data/saves/ASMP.sav", kit / "data/saves/testlauf.sav"
    if not test_save.exists() or test_save.stat().st_size != 512:
        sys.exit(f"test run save file missing or wrong size: {test_save}")
    if save.exists():
        sys.exit(f"the test run wrote the real save file: {save}")
    expect(out, "touches the lower screen or presses A or Start half a", "data\\saves\\testlauf.sav")
    if not (kit / "data/screens/last.png").exists():
        sys.exit("no screenshot from the test run")
    # The 3D frame drawn at 4x as well (the whole run: it is short), its cost in the report, its picture.
    expect(out, "3D at 4x resolution and 16:9 (1368 x 768), as a trial in the whole test run: on average", "last-hires.png")
    hires_png = kit / "data/screens/last-hires.png"
    if not hires_png.exists():
        sys.exit("no high-resolution picture from the test run")
    size = struct.unpack(">II", hires_png.read_bytes()[16:24])
    if size != (1368, 768):
        sys.exit(f"the high-resolution picture is not 16:9 at 4x: {size}")
    settings = (kit / "data/build/game_settings.txt").read_text()
    if f"rom={rom}" not in settings or "log=" not in settings or "volume=100" not in settings \
            or "resolution=auto" not in settings or "layout=single\n" not in settings or "aspect=16:9\n" not in settings \
            or "map_size=30\n" not in settings or "touch_scenes=\n" not in settings or "pad=ds\n" not in settings \
            or "stick_run=1\n" not in settings or "fullscreen=0\n" not in settings or "analog=1\n" not in settings \
            or "renderer=gpu\n" not in settings or "language=en\n" not in settings or "game_language=en\n" not in settings \
            or "top_zoom=middle\n" not in settings or "# The game's language: en, fr, de, it or es" not in settings:
        sys.exit(f"game_settings.txt is incomplete:\n{settings}")
    # The player's choices (here: 3D at 3x, volume 70, 4:3, the small picture at 40%, the Xbox buttons, the
    # stick in eight directions, no running with it, the program in German, the game in French) stay when the
    # launcher writes the file again; the launcher speaks German then.
    (kit / "data/build/game_settings.txt").write_text(
        settings.replace("resolution=auto", "resolution=3").replace("volume=100", "volume=70")
        .replace("aspect=16:9", "aspect=4:3").replace("map_size=30", "map_size=40").replace("pad=ds", "pad=xbox")
        .replace("stick_run=1", "stick_run=0").replace("analog=1", "analog=0").replace("\nlanguage=en\n", "\nlanguage=de\n")
        .replace("\ngame_language=en\n", "\ngame_language=fr\n"))
    print("launcher build: first run ok (built, learned the computed entry, rebuilt, ran to the time limit)")

    # The game by itself, as Spielen.bat starts it: no arguments, the settings file, the window.
    if sdl3:
        with open(kit / "data/build/game_settings.txt", "a") as f:
            f.write("seconds=2\n")
        p = subprocess.run([str(game)], capture_output=True, text=True, timeout=60,
                           env={**os.environ, "SDL_VIDEO_DRIVER": "offscreen", "SDL_AUDIO_DRIVER": "dummy"})
        log = (kit / "data/logs/game-window.log").read_text() if (kit / "data/logs/game-window.log").exists() else ""
        if p.returncode != 0 or "window: " not in log or "end: time limit reached (2 s)" not in log \
                or "sound: 32728 Hz stereo to the default device, volume 70%" not in log \
                or "window: 3D resolution 3x (768x576)" not in log or "3D high resolution: 3x, 1 frames drawn" not in log \
                or "layout single 4:3, small picture 40% of the height, gamepad xbox, stick 8 directions, 3D by the " not in log \
                or "SM64DS-Recomp läuft" not in p.stdout:
            print(p.stdout, p.stderr, log)
            sys.exit(f"the game did not run by itself in a window (exit {p.returncode})")
        print("launcher build: game started by itself in a window with sound (settings file, offscreen and dummy drivers) ok")
    else:
        print("launcher build: window skipped (this build has no SDL3)")

    stamp = game.stat().st_mtime_ns
    marker = bytes([0xA5]) * 512
    save.write_bytes(marker)
    code, out = launcher(kit, *common, "--cxx", cxx, "--game-seconds", "1")
    if code != 0:
        print(out)
        sys.exit(f"second launcher run exited with {code}")
    expect(out, "Sprache: Deutsch", "Spielcode:       ASMP (Europa)", "Gelernte Einsprünge (learned_entries.txt): 1",
           "Spiel ist aktuell (alle", "end: time limit reached (1 s)", "Ergebnis: Das Spiel lief bis zum Zeitlimit")
    settings = (kit / "data/build/game_settings.txt").read_text()
    if "resolution=3\n" not in settings or "volume=70\n" not in settings or settings.count("resolution=") != 1 \
            or "aspect=4:3\n" not in settings or "map_size=40\n" not in settings or settings.count("map_size=") != 1 \
            or "pad=xbox\n" not in settings or "stick_run=0\n" not in settings or settings.count("pad=") != 1 \
            or "analog=0\n" not in settings or [l[:7] for l in settings.splitlines()].count("analog=") != 1 \
            or "language=de\n" not in settings or "game_language=fr\n" not in settings \
            or [l[:9] for l in settings.splitlines()].count("language=") != 1 or "# Sprache des Spiels" not in settings:
        sys.exit(f"the launcher did not keep the player's settings:\n{settings}")
    if "Durchlauf" in out:
        sys.exit("the second run learned again")
    if game.stat().st_mtime_ns != stamp:
        sys.exit("the game program was linked again although nothing changed")
    copy = test_save.read_bytes()
    if save.read_bytes() != marker or copy[:0x10] != marker[:0x10] or copy[0x20:] != marker[0x20:] or copy == marker:
        sys.exit("the test run did not start from a copy of the save file, or changed the real one")
    print("launcher build: second run ok (all objects and the link reused)")

    mingw = os.environ.get("MINGW_CXX")
    if mingw:
        data = WORK / "data-win"
        mingw_sdl3 = os.environ.get("MINGW_SDL3")
        extra = ["--sdl3", mingw_sdl3] if mingw_sdl3 else []
        code, out = launcher(kit, *common, "--data", data, "--cxx", mingw, "--game-seconds", "0", *extra)
        if code != 0:
            print(out)
            sys.exit(f"Windows cross build exited with {code}")
        exe = data / "build/SM64DS-Game.exe"
        if not exe.exists() or exe.read_bytes()[:2] != b"MZ":
            sys.exit("no Windows game program built")
        if mingw_sdl3 and (b"SDL3.dll" not in exe.read_bytes() or not (data / "build/SDL3.dll").exists()):
            sys.exit("the Windows game does not use SDL3.dll, or SDL3.dll was not copied next to it")
        if mingw_sdl3:
            # A data folder taken over from an older version: another SDL3.dll next to the game, newer than the
            # kit's. It is replaced (0.13 stopped here with "File exists"), and a second run leaves it alone.
            dll = data / "build/SDL3.dll"
            dll.write_bytes(b"MZ an SDL3.dll from another version")
            later = pathlib.Path(mingw_sdl3, "bin/SDL3.dll").stat().st_mtime + 86400
            os.utime(dll, (later, later))
            for state in ("replaced", "kept"):
                code, out = launcher(kit, *common, "--data", data, "--cxx", mingw, "--game-seconds", "0", *extra)
                if code != 0:
                    print(out)
                    sys.exit(f"Windows cross build with an older SDL3.dll exited with {code}")
                if dll.read_bytes() != pathlib.Path(mingw_sdl3, "bin/SDL3.dll").read_bytes() or \
                        pathlib.Path(str(dll) + ".new").exists():
                    sys.exit(f"SDL3.dll next to the game was not {state} as it should be")
        print(f"launcher build: Windows cross build ok ({exe.stat().st_size // 1024} KiB"
              f"{', with the window (SDL3), an older SDL3.dll replaced' if mingw_sdl3 else ', without SDL3'})")
    else:
        print("launcher build: Windows cross build skipped (MINGW_CXX not set)")


if __name__ == "__main__":
    main()
