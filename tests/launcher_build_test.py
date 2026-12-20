#!/usr/bin/env python3
"""End-to-end test of the launcher's build step: the stand-in game of rom_boot_test.py (tests/asm/rom/game.s)
is put into a .nds file that looks like the EU release (game code ASMP, valid header checksum), with an
extract folder and a dsd config whose module hash fits. The launcher (Linux build, copied into a kit folder
like the Windows package) then recompiles it, builds the game program from runtime/src and the generated
code with the given compiler, and starts it for a short test run. The stand-in game calls a computed address
in the middle of a function, which no symbol names: the launcher must learn it from the game's log, build
again and start again. Checked: the report shows the build, the learned entry and a run up to the time
limit; a second run learns nothing new and reuses every object and the link.

With MINGW_CXX set to an x86_64-w64-mingw32-clang++ (llvm-mingw), the game is also cross-built for Windows
through the same code path (not run).

    python3 tests/launcher_build_test.py
"""

import os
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
    cxx = shutil.which("clang++")
    common = ["--rom", rom, "--extracted", extract, "--decomp-config", config, "--runtime", ROOT / "runtime"]

    code, out = launcher(kit, *common, "--cxx", cxx, "--game-seconds", "3")
    if code != 0:
        print(out)
        sys.exit(f"launcher exited with {code}")
    mid = next(value for sym, value, *_ in rom_boot_test.elf_symbols(WORK / "game.elf") if sym == "helper_mid")
    expect(out, "Spielcode:       ASMP (Europa)", "Sie passt zu deinem ROM", "Spiel bauen", "Compiler: " + cxx,
           "Testlauf", f"Durchlauf 1: Einsprung main {mid:#010x} (ARM), zuletzt betreten: main:",
           "    code at ", "Ergebnis: Das Spiel lief bis zum Zeitlimit", "boot: ", "end: time limit reached (3 s)",
           "----- report -----")
    if "Durchlauf 2" in out:
        print(out)
        sys.exit("more than one round of learning")
    learned = (kit / "data/learned_entries.txt").read_text()
    if f"main {mid:#010x} arm  # after main:" not in learned:
        sys.exit(f"learned_entries.txt does not hold the entry:\n{learned}")
    game = kit / "data/build/SM64DS-Game"
    if not game.exists():
        sys.exit("no game program built")
    save = kit / "data/saves/ASMP.sav"
    if not save.exists() or save.stat().st_size != 512:
        sys.exit(f"save file missing or wrong size: {save}")
    print("launcher build: first run ok (built, learned the computed entry, rebuilt, ran to the time limit)")

    stamp = game.stat().st_mtime_ns
    code, out = launcher(kit, *common, "--cxx", cxx, "--game-seconds", "1")
    if code != 0:
        print(out)
        sys.exit(f"second launcher run exited with {code}")
    expect(out, "Gelernte Einsprünge (learned_entries.txt): 1", "Spiel ist aktuell (alle", "end: time limit reached (1 s)")
    if "Durchlauf" in out:
        sys.exit("the second run learned again")
    if game.stat().st_mtime_ns != stamp:
        sys.exit("the game program was linked again although nothing changed")
    print("launcher build: second run ok (all objects and the link reused)")

    mingw = os.environ.get("MINGW_CXX")
    if mingw:
        data = WORK / "data-win"
        code, out = launcher(kit, *common, "--data", data, "--cxx", mingw, "--game-seconds", "0")
        if code != 0:
            print(out)
            sys.exit(f"Windows cross build exited with {code}")
        exe = data / "build/SM64DS-Game.exe"
        if not exe.exists() or exe.read_bytes()[:2] != b"MZ":
            sys.exit("no Windows game program built")
        print(f"launcher build: Windows cross build ok ({exe.stat().st_size // 1024} KiB)")
    else:
        print("launcher build: Windows cross build skipped (MINGW_CXX not set)")


if __name__ == "__main__":
    main()
