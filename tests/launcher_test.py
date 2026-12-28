#!/usr/bin/env python3
"""Tests for the launcher (SM64DS-Recomp), using the overlay project of difftest.py as a stand-in ROM.

1. The module hashes the launcher compares (dsd's fxhash64) are checked against dsd itself:
   `dsd check modules` must accept hashes computed by this script's fxhash64.
2. The launcher (Linux build) runs on the extracted test project: config check, recompilation, report.
3. Error paths: a config that does not fit (dsd init fails), a file that is no DS ROM for dsd, a ROM of
   another game, a broken header.

    .venv/bin/python tests/launcher_test.py          (needs build/SM64DS-Recomp and tools/bin/dsd)
"""

import pathlib
import json
import re
import shutil
import struct
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import difftest  # noqa: E402

ROOT = difftest.ROOT
WORK = difftest.BUILD / "launcher-test"
LAUNCHER = difftest.BUILD / "SM64DS-Recomp"
M64 = (1 << 64) - 1


def fxhash64(data):
    """Rust's fxhash::hash64(&[u8]): the length, then 8-byte words, one 4-byte word, single bytes."""
    def word(h, w):
        return ((((h << 5) | (h >> 59)) & M64) ^ w) * 0x517CC1B727220A95 & M64

    h = word(0, len(data))
    i = 0
    while len(data) - i >= 8:
        h = word(h, int.from_bytes(data[i:i + 8], "little"))
        i += 8
    if len(data) - i >= 4:
        h = word(h, int.from_bytes(data[i:i + 4], "little"))
        i += 4
    for b in data[i:]:
        h = word(h, b)
    return h


def crc16_modbus(data):
    crc = 0xFFFF
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc


def fake_rom(path, game_code=b"ASMP", break_crc=False):
    """A 64 KiB file with a DS header (made-up title, real layout); not a playable ROM."""
    header = bytearray(0x200)
    header[0:12] = b"SM64DS TEST\0"
    header[0x0C:0x10] = game_code
    header[0x10:0x12] = b"01"
    header[0x1E] = 1
    crc = crc16_modbus(header[:0x15E]) ^ (1 if break_crc else 0)
    header[0x15E:0x160] = struct.pack("<H", crc)
    path.write_bytes(bytes(header) + bytes(range(256)) * 254)


def module_binaries(work):
    extract = work / "extract"
    out = {"main": extract / "arm9/arm9.bin", "itcm": extract / "arm9/itcm.bin"}
    for name, _, _, ov in difftest.OVERLAY_MODULES:
        if ov is not None:
            out[name] = extract / "arm9_overlays" / f"{name}.bin"
    return out


def write_hashes(config, binaries, wrong=()):
    """Fills in the module hashes (one per module, in file order) and points `object` at the binaries."""
    lines, name = [], None
    for line in config.read_text().splitlines():
        m = re.match(r"(\s*(?:- )?)name: (\S+)", line)
        if m:
            name = m.group(2)
        if re.match(r"\s*hash: ", line):
            h = fxhash64(binaries[name].read_bytes()) ^ (1 if name in wrong else 0)
            line = re.sub(r"hash: \S+", f"hash: {h:016x}", line)
        if re.match(r"\s*object: ", line):
            line = re.sub(r"object: \S+", "object: " + str(binaries[name].resolve()), line)
        lines.append(line)
    config.write_text("\n".join(lines) + "\n")


def launcher(*args, expect):
    p = subprocess.run([str(LAUNCHER), *map(str, args), "--yes", "--no-build"], capture_output=True, text=True,
                       stdin=subprocess.DEVNULL)
    out = p.stdout + p.stderr
    if p.returncode != expect:
        print(out)
        sys.exit(f"launcher exited with {p.returncode}, expected {expect}: {' '.join(map(str, args))}")
    return out


def expect_text(out, *needles):
    for n in needles:
        if n not in out:
            print(out)
            sys.exit(f"missing in launcher output: {n!r}")


def main():
    # The launcher's own file helpers (place_copy for SDL3.dll).
    files_test = difftest.BUILD / "files_test"
    if subprocess.run([str(files_test), str(WORK / "files")]).returncode != 0:
        sys.exit("files_test failed")
    dsd = ROOT / "tools/bin/dsd"
    if not dsd.exists():
        sys.exit("tools/bin/dsd missing: run python3 tools/fetch_dsd.py")
    difftest.run(["cmake", "--build", str(difftest.BUILD), "--target", "launcher", "recomp_runtime_core"])
    if WORK.exists():
        shutil.rmtree(WORK)
    WORK.mkdir(parents=True)
    difftest.build_overlay_project(WORK)
    binaries = module_binaries(WORK)
    config = WORK / "config/config.yaml"

    # 1. Our fxhash64 against dsd's.
    write_hashes(config, binaries)
    p = subprocess.run([str(dsd), "check", "modules", "-c", str(config), "-f"], capture_output=True, text=True)
    if p.returncode != 0 or p.stdout.count("OK") + p.stderr.count("OK") != len(binaries):
        print(p.stdout, p.stderr)
        sys.exit("dsd check modules does not accept the hashes")
    print(f"fxhash64: {len(binaries)} modules match dsd")

    rom = WORK / "test.nds"
    fake_rom(rom)
    data = WORK / "data"
    common = ["--rom", rom, "--data", data, "--extracted", WORK / "extract", "--dsd", dsd]

    # 2. Config fits: recompile everything.
    out = launcher(*common, "--decomp-config", config, expect=0)
    expect_text(out, "Language: English", "Game code:       ASMP (Europe), Revision 1", "Header checksum: ok",
                f"Modules with the same checksum: {len(binaries)} of {len(binaries)}", "It fits your ROM",
                "Modules:                         5", "Functions:                       20",
                "Extra entries:                   3", "Calls to unknown addresses:      2")
    gen = data / "gen"
    if not (gen / "modules.cpp").exists() or not (data / "report.txt").exists():
        sys.exit("launcher wrote no modules.cpp or report.txt")
    stale = gen / "old_000.cpp"
    stale.write_text("// stale\n")
    launcher(*common, "--decomp-config", config, expect=0)
    if stale.exists():
        sys.exit("launcher kept a stale generated file")
    harness = difftest.build_harness(WORK, gen, [])  # the generated code compiles
    print(f"launcher: config check and recompilation ok ({harness.name} built)")

    # 3a. Config does not fit: dsd init runs (and fails on this partial layout).
    wrong = WORK / "config/wrong.yaml"
    shutil.copy(config, wrong)
    write_hashes(wrong, binaries, wrong={"ov001"})
    out = launcher(*common, "--decomp-config", wrong, expect=1)
    expect_text(out, "Modules with the same checksum: 4 of 5", "Different: ov001", "It does not fit",
                "dsd init failed")

    # 3b. dsd cannot extract a file that only has a header.
    out = launcher("--rom", rom, "--data", WORK / "data2", "--dsd", dsd, expect=1)
    expect_text(out, "dsd could not extract the ROM")

    # 3c. Another game, and a broken header.
    other = WORK / "other.nds"
    fake_rom(other, game_code=b"AMCE")
    expect_text(launcher("--rom", other, "--data", WORK / "data3", expect=1), "This is not Super Mario 64 DS")
    broken = WORK / "broken.nds"
    fake_rom(broken, break_crc=True)
    expect_text(launcher("--rom", broken, *common[2:], "--decomp-config", config, expect=0),
                "WARNING: The header is damaged")
    print("launcher: error paths ok")

    # 3d. German: chosen with --language, or in config.json (by hand or with F10 in the game; with --data the
    # file is in that folder). Only "language" in it: the rest are the defaults.
    out = launcher("--rom", broken, *common[2:], "--decomp-config", config, "--language", "de", expect=0)
    expect_text(out, "Sprache: Deutsch", "Spielcode:       ASMP (Europa)", "WARNUNG: Der Header ist beschädigt",
                "Sie passt zu deinem ROM", "Funktionen:                      20")
    (WORK / "data3/config.json").write_text('{"language": "de"}\n')
    expect_text(launcher("--rom", other, "--data", WORK / "data3", expect=1), "Das ist kein Super Mario 64 DS",
                f"Einstellungen: {WORK / 'data3/config.json'}\n")
    expect_text(launcher("--rom", other, "--data", WORK / "data3", "--language", "en", expect=1), "This is not Super Mario 64 DS")
    if (WORK / "data3/config.json").read_text() != '{"language": "de"}\n':
        sys.exit("the launcher rewrote config.json")
    # A data folder from before 0.25: its settings (game_settings.txt, settings.txt) go into the new config.json.
    old = WORK / "data4"
    (old / "build").mkdir(parents=True)
    (old / "build/game_settings.txt").write_text("rom=/somewhere/old.nds\nlanguage=de\nvolume=55\ntop_view=1\nlog=/x\n")
    out = launcher("--rom", other, "--data", old, expect=1)
    expect_text(out, "Das ist kein Super Mario 64 DS", f"Einstellungen: {old / 'config.json'} (eben angelegt",
                "Die Einstellungen einer älteren Version (data\\build\\game_settings.txt) stehen jetzt in config.json.")
    made = json.loads((old / "config.json").read_text())
    if made.get("language") != "de" or made.get("volume") != 55 or made.get("top_view") is not True \
            or made.get("rom") != "/somewhere/old.nds" or "log" in made or made.get("pad") != "ds":
        sys.exit(f"the old settings did not go into config.json: {made}")
    # The same with the package's config.json already there (all defaults, the ROM's path put in by hand):
    # only what is still the default is taken over, once.
    old = WORK / "data5"
    (old / "build").mkdir(parents=True)
    (old / "build/game_settings.txt").write_text("rom=/somewhere/old.nds\nvolume=55\npad=xbox\n")
    sys.path.insert(0, str(ROOT / "tools"))
    import package_kit
    (old / "config.json").write_bytes(package_kit.default_config().replace('"rom": ""', '"rom": "mine.nds"')
                                      .replace('"pad": "ds",', '"pad": "ds", // mine').encode())
    out = launcher("--rom", other, "--data", old, expect=1)
    expect_text(out, "This is not Super Mario 64 DS", "The settings of an older version")
    text = (old / "config.json").read_bytes().decode()  # with its CRLF
    made = json.loads(re.sub(r" // mine", "", text))
    if made.get("rom") != "mine.nds" or made.get("volume") != 55 or made.get("pad") != "xbox" or "// mine" not in text \
            or "\r\n" not in text:
        sys.exit(f"the old settings did not go into the package's config.json as they should:\n{text}")
    out = launcher("--rom", other, "--data", old, expect=1)
    if "older version" in out or (old / "config.json").read_bytes().decode() != text:
        sys.exit("the old settings were taken over a second time")
    print("launcher: German and config.json ok")

    # 4. Version 1.x has no tools for textures and models: their options are unknown.
    for option in ("--export-textures", "--models"):
        out = launcher(*common, option, expect=1)
        expect_text(out, f"Unknown option: {option}")
    print("launcher: no texture or model tools ok")

if __name__ == "__main__":
    main()
