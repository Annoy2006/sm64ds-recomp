#!/usr/bin/env python3
"""Boot test with a synthetic ROM: tests/asm/rom/game.s is put into a small .nds file, recompiled, linked
with the runtime and the game program (runtime/src/game_main.cpp) and started like the real game:
firmware boot from the ROM file, the ARM9 entry point, the replaced ARM7. Its result words must match.
It runs three times: twice with the same save file (the second run must read what the first one saved),
and once from a ROM whose secure area is encrypted, with the decrypted copy from a dsd extract folder.

    python3 tests/rom_boot_test.py
"""

import pathlib
import struct
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from difftest import BUILD, ROOT, elf_symbols, run  # noqa: E402

WORK = BUILD / "rom-boot"
BASE = 0x02000000
ENTRY = 0x02000800
RESULTS = 0x02200000
ROM_SIZE = 0x20000
DATA = 0x10000  # card test data in the ROM
CHIP_ID = 0xC2  # Macronix, 1 MiB or less


def pattern(i):
    return (i * 7 + (i >> 8) * 3 + 0x5A) & 0xFF


def make_rom(arm9, secure_area_override=None):
    rom = bytearray(b"\xff" * ROM_SIZE)
    header = bytearray(0x200)
    header[0:12] = b"SYNTHTEST".ljust(12, b"\0")
    header[0x0C:0x10] = b"TEST"
    header[0x10:0x12] = b"01"
    arm7_offset = 0x8000
    struct.pack_into("<8I", header, 0x20, 0x4000, ENTRY, BASE, len(arm9), arm7_offset, 0x02380000, 0x02380000, 0x100)
    struct.pack_into("<I", header, 0x80, ROM_SIZE)
    rom[0:0x200] = header
    rom[0x200:0x4000] = bytes(0x3E00)
    rom[0x4000:0x4000 + len(arm9)] = arm9
    if secure_area_override is not None:
        rom[0x4000:0x4800] = secure_area_override
    rom[arm7_offset:arm7_offset + 0x100] = bytes(range(256))
    for i in range(0x1000):
        rom[DATA + i] = pattern(i)
    # A file system: the card test data is data/pattern.bin (file 0), for the runtime's file log.
    fnt, fat = 0x9000, 0x9100
    root_sub, data_sub = b"\x84data\x01\xf0\x00", b"\x0bpattern.bin\x00"
    rom[fnt:fnt + 16] = struct.pack("<IHHIHH", 16, 0, 2, 16 + len(root_sub), 0, 0xF000)
    rom[fnt + 16:fnt + 16 + len(root_sub) + len(data_sub)] = root_sub + data_sub
    rom[fat:fat + 8] = struct.pack("<II", DATA, DATA + 0x1000)
    struct.pack_into("<4I", rom, 0x40, fnt, 16 + len(root_sub) + len(data_sub), fat, 8)
    return bytes(rom)


def word_sum(offset, count):
    return sum(int.from_bytes(bytes(pattern(offset - DATA + 4 * k + b) for b in range(4)), "little")
               for k in range(count)) & 0xFFFFFFFF


def bcd_ok(v, lo, hi):
    return (v & 0xF) <= 9 and (v >> 4) <= 9 and lo <= (v >> 4) * 10 + (v & 0xF) <= hi


INPUT_SCRIPT = "25+10=A&RIGHT&Y"


def expected(first_run, scripted=False):
    alarm = 7 | ((2 | (0x55 << 8)) << 6)
    return [
        ("secure area ID", lambda v: v == 0xE7FFDEFF),
        ("secure area marker", lambda v: v == 0x5EC0DE01),
        ("game code in the header copy", lambda v: v == int.from_bytes(b"TEST", "little")),
        ("PXI handshake rounds", lambda v: v == 7),
        ("PXI tags the ARM7 serves", lambda v: v == 0x7FF8),
        ("RTC reply", lambda v: v == 0x40005),
        ("RTC date (BCD month and day)", lambda v: bcd_ok((v >> 8) & 0xFF, 1, 12) and bcd_ok((v >> 16) & 0xFF, 1, 31)),
        ("card read by CPU: sum", lambda v: v == word_sum(DATA, 128)),
        ("card read by CPU: words", lambda v: v == 128),
        ("card read by DMA: sum", lambda v: v == word_sum(DATA + 0x200, 128)),
        ("ROMCTRL after the transfer", lambda v: v & 0x80800000 == 0),
        ("chip ID from the card", lambda v: v == CHIP_ID),
        ("chip ID the firmware stored", lambda v: v == CHIP_ID),
        ("CARD reply", lambda v: v == 0x2B),
        ("CARD_REQ_INIT result", lambda v: v == 0),
        ("save data before writing", (lambda v: v == 0xFFFFFFFF) if first_run else (lambda v: v == 0x11223344)),
        ("save write result", lambda v: v == 0),
        ("save data read back (first word)", lambda v: v == 0x11223344),
        ("save data read back (last word)", lambda v: v == 0xDDEEFF00),
        ("sound: finishCommandTag after one list", lambda v: v == 1),
        ("sound: finishCommandTag after two lists", lambda v: v == 2),
        ("sound: first alarm message", lambda v: v == alarm),
        ("sound: third alarm message", lambda v: v == alarm),
        ("VBlank counter step", lambda v: v == 1),
        ("X/Y buttons", lambda v: v == 0x2C00),
        ("language English (the default), brightest backlight", lambda v: v == 0x31),
        ("MAC address", lambda v: v == 0x45BF0900),
        ("callback in the middle of a function (learned entry)", lambda v: v == 0x1EA4ED00),
        ("end marker", lambda v: v == 0x600DF00D),
        ("KEYINPUT at frame 30" + (" (A and Right held)" if scripted else ""),
         lambda v: v == (0x3EE if scripted else 0x3FF)),
        ("X/Y buttons at frame 30" + (" (Y held)" if scripted else ""),
         lambda v: v == (0x2400 if scripted else 0x2C00)),
    ]


def assemble(work):
    """Assembles the stand-in game: writes work/game.bin and work/symbols.txt (dsd format), returns the binary."""
    src = ROOT / "tests/asm/rom/game.s"
    obj, elf, binary = work / "game.o", work / "game.elf", work / "game.bin"
    run(["clang", "--target=armv5te-none-eabi", "-c", str(src), "-o", str(obj)])
    run(["ld.lld", f"-Ttext={BASE:#x}", "-e", "0", str(obj), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(binary)])
    lines = [f"{sym} kind:function({'thumb' if value & 1 else 'arm'},size={size:#x}) addr:{value & ~1:#010x}"
             for sym, value, size, typ, bind, _ in elf_symbols(elf) if typ == "FUNC" and bind == "GLOBAL"]
    (work / "symbols.txt").write_text("\n".join(lines) + "\n")
    return binary.read_bytes()


def learned_entries(work):
    """The entry point the game reaches only through a computed address, as the launcher would learn it."""
    mid = next(value for sym, value, *_ in elf_symbols(work / "game.elf") if sym == "helper_mid")
    return f"main {mid:#010x} arm  # after main:02000bc8\n"


def sdl3_lib():
    """The lib folder of the SDL3 the CMake build found (-DSDL3_DIR=.../lib/cmake/SDL3), or None."""
    cache = BUILD / "CMakeCache.txt"
    for line in cache.read_text().splitlines() if cache.exists() else []:
        if line.startswith("SDL3_DIR:") and not line.endswith("NOTFOUND"):
            lib = pathlib.Path(line.split("=", 1)[1]).parent.parent
            return lib if any(lib.glob("libSDL3.*")) else None
    return None


def build(work):
    assemble(work)
    binary = work / "game.bin"
    gen = work / "gen"
    for f in gen.glob("*.cpp") if gen.exists() else []:
        f.unlink()
    entries = work / "learned_entries.txt"
    entries.write_text(learned_entries(work))
    print(run([str(BUILD / "recomp"), "--module", "main", "--binary", str(binary), "--base", hex(BASE),
               "--symbols", str(work / "symbols.txt"), "--entries", str(entries), "--out", str(gen)]).strip())
    game = work / "game"
    run(["clang++", "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
         "-fsanitize-trap=undefined", "-I", str(ROOT / "runtime/include"), "-I", str(ROOT / "runtime/src"),
         str(ROOT / "runtime/src/game_main.cpp"), *map(str, sorted(gen.glob("*.cpp"))),
         str(BUILD / "librecomp_runtime.a"), str(BUILD / "librecomp_runtime_core.a"), "-o", str(game),
         *([f"-L{sdl3_lib()}", "-lSDL3", f"-Wl,-rpath,{sdl3_lib()}"] if sdl3_lib() else [])])
    return game, binary.read_bytes()


def start(game, rom, save, extract=None, extra=()):
    args = [str(game), "--rom", str(rom), "--virtual", "--frames", "40", "--status", "0", "--save", str(save),
            "--dump", f"{RESULTS:x}", "31", *extra]
    if extract:
        args += ["--extract", str(extract)]
    p = subprocess.run(args, capture_output=True, text=True, timeout=120)
    return p.returncode, [int(x, 16) for x in p.stdout.split()], p.stderr


def check_sound(wav, log):
    """The sequence the ROM starts, as the WAV file has it: silence until the driver's first interval
    (0x10000 * 64 cycles, 0.125 s), then the wave (+-0x40 as PCM8: +-16384) at 0 dB, half to each side."""
    ok = True
    good = "sound: player 0 starts a sequence at" in log and "(1 instruments)" in log
    print(f"  {'ok  ' if good else 'FAIL'} sound: the sequence start in the log")
    ok &= good
    data = wav.read_bytes() if wav.exists() else b""
    good = len(data) > 44 and data[:4] == b"RIFF" and data[8:16] == b"WAVEfmt " and \
        struct.unpack_from("<HHI", data, 20) == (1, 2, 32728) and data[36:40] == b"data"
    print(f"  {'ok  ' if good else 'FAIL'} sound: WAV file (PCM, stereo, 32728 Hz)")
    if not good:
        return False
    samples = struct.unpack_from(f"<{(len(data) - 44) // 2}h", data, 44)
    frames = len(samples) // 2
    first = next((i for i in range(frames) if samples[2 * i] or samples[2 * i + 1]), None)
    peak = max(abs(v) for v in samples)
    # 40 frames of 560190 cycles at 1024 cycles per sound frame.
    good = 38 * 560190 // 1024 <= frames <= 41 * 560190 // 1024 and first is not None and 0.12 < first / 32728 < 0.14 and peak == 8192
    print(f"  {'ok  ' if good else 'FAIL'} sound: {frames} frames, the first audible at "
          f"{(first or 0) / 32728:.3f} s, peak {peak} (8192 expected)")
    ok &= good
    good = "sound output:" in log and "channel starts (channels used 0010)" in log
    print(f"  {'ok  ' if good else 'FAIL'} sound: summary in the report (channel 4 used)")
    return ok & good


def check(name, returncode, values, log, checks):
    failures = 0
    if returncode != 0:
        print(f"  FAIL exit code {returncode}")
        failures += 1
    for i, (what, ok) in enumerate(checks):
        if i >= len(values):
            print(f"  FAIL {what}: no value")
            failures += 1
            continue
        good = ok(values[i])
        failures += not good
        print(f"  {'ok  ' if good else 'FAIL'} {what}: {values[i]:#x}")
    if failures:
        print(log)
    print(f"{name}: {'ok' if failures == 0 else f'{failures} FAILED'}")
    return failures == 0


def png_pixels(path):
    """RGB rows of a PNG as written by the runtime (8-bit RGB, filter 0), decoded with zlib."""
    import zlib
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, width, height = 8, b"", 0, 0
    while pos < len(data):
        n = int.from_bytes(data[pos:pos + 4], "big")
        kind, body = data[pos + 4:pos + 8], data[pos + 8:pos + 8 + n]
        assert zlib.crc32(data[pos + 4:pos + 8 + n]) == int.from_bytes(data[pos + 8 + n:pos + 12 + n], "big"), kind
        if kind == b"IHDR":
            width, height = struct.unpack(">II", body[:8])
            assert body[8:13] == bytes([8, 2, 0, 0, 0])
        elif kind == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = 1 + 3 * width
    rows = [raw[y * stride + 1:(y + 1) * stride] for y in range(height)]
    assert all(raw[y * stride] == 0 for y in range(height))
    return width, height, rows


def check_screenshots(shots, log):
    """The game colors the top screen red with a green 3D triangle ((64, 144), (192, 144), (128, 48)) and
    the bottom one blue: every 16 frames, the frame after each, and at the end."""
    names = sorted(f.name for f in shots.glob("*.png"))
    want = ["frame_00016.png", "frame_00017.png", "frame_00032.png", "frame_00033.png", "last.png"]
    good = names == want
    print(f"  {'ok  ' if good else 'FAIL'} screenshots: {', '.join(names) or 'none'}")
    if good:
        width, height, rows = png_pixels(shots / "last.png")
        red, green, blue = bytes([0xFB, 0, 0]), bytes([0, 0xFB, 0]), bytes([0, 0, 0xFB])
        px = lambda x, y: rows[y][3 * x:3 * x + 3]
        triangle_ok = px(128, 100) == green and px(70, 140) == green and px(60, 140) == red \
            and px(128, 40) == red and px(128, 150) == red
        top_ok = all(rows[y] == red * 256 for y in list(range(48)) + list(range(144, 192))) and triangle_ok
        pixels_ok = (width, height) == (256, 384) and top_ok \
            and all(rows[y] == blue * 256 for y in range(192, 384))
        print(f"  {'ok  ' if pixels_ok else 'FAIL'} last.png: {width}x{height}, top red with the green 3D triangle,"
              f" bottom blue")
        good &= pixels_ok
    text_ok = "screens at frame" in log and "top screen: 2 colors; most common: #fb0000" in log \
        and "#00fb00" in log and "bottom screen: 1 colors; most common: #0000fb 100%" in log
    print(f"  {'ok  ' if text_ok else 'FAIL'} text picture in the report")
    return good and text_ok


def main():
    run(["cmake", "--build", str(BUILD), "--target", "recomp", "recomp_runtime"])
    WORK.mkdir(parents=True, exist_ok=True)
    game, arm9 = build(WORK)
    rom = WORK / "test.nds"
    rom.write_bytes(make_rom(arm9))
    save = WORK / "saves" / "test.sav"
    save.unlink(missing_ok=True)
    ok = True

    shots = WORK / "screens"
    for f in shots.glob("*.png"):
        f.unlink()
    wav = WORK / "sound.wav"
    wav.unlink(missing_ok=True)
    code, values, log = start(game, rom, save,
                              extra=("--screenshots", str(shots), "--shot-every", "16", "--shot-pairs",
                                     "--input", INPUT_SCRIPT, "--wav", str(wav)))
    ok &= check("first run", code, values, log, expected(True, scripted=True))
    ok &= check_sound(wav, log)
    good = "input: frame 25, A+RIGHT+Y for 10 frames" in log
    print(f"  {'ok  ' if good else 'FAIL'} scripted input in the log")
    ok &= good
    good = "arm7: sound shared work at 02100c00 (command 29: NitroSDK 3 and later)" in log
    print(f"  {'ok  ' if good else 'FAIL'} sound shared work and SDK numbering in the log")
    ok &= good
    good = "] file: frame 0, data/pattern.bin (4096 bytes)" in log and "files read: 1 of " in log \
        and "data/pattern.bin (0)" in log
    print(f"  {'ok  ' if good else 'FAIL'} file log (data/pattern.bin)")
    ok &= good
    good = "display:\n  POWCNT1 820f (engine A on the top screen)" in log and "VRAMCNT A-I:" in log \
        and "threads:\n  thread 0 (the first): running" in log
    print(f"  {'ok  ' if good else 'FAIL'} display registers and threads in the report")
    ok &= good
    ok &= check_screenshots(shots, log)
    data = save.read_bytes() if save.exists() else b""
    want = bytearray(b"\xff" * 512)
    want[0x10:0x20] = bytes.fromhex("44332211 88776655 ccbbaa99 00ffeedd".replace(" ", ""))
    good = data == bytes(want)
    print(f"  {'ok  ' if good else 'FAIL'} save file: {len(data)} bytes")
    ok &= good

    code, values, log = start(game, rom, save)
    ok &= check("second run (same save file)", code, values, log, expected(False))

    # The window (a build with SDL3), on SDL's offscreen video driver: the game runs the same in it.
    if sdl3_lib():
        import os
        os.environ["SDL_VIDEO_DRIVER"] = "offscreen"
        save.unlink(missing_ok=True)
        code, values, log = start(game, rom, save, extra=("--window", "--scale", "1"))
        del os.environ["SDL_VIDEO_DRIVER"]
        # The default layout: one picture in 16:9 (342x192 at scale 1), the other one small at the bottom right.
        good = "window: 342x192" in log and "layout single 16:9" in log and "end: frame limit reached" in log
        print(f"  {'ok  ' if good else 'FAIL'} window opened, game ran to the frame limit")
        ok &= check("in a window", code, values, log, expected(True)) and good
    else:
        print("in a window: skipped (this build has no SDL3)")

    # Another game language, as the window asks for it when its panel closes: the run ends at frame 30 and
    # the game boots again in German, in the same window, with the save file the first boot wrote.
    window = ("--window", "--scale", "1") if sdl3_lib() else ()
    if window:
        import os
        os.environ["SDL_VIDEO_DRIVER"] = "offscreen"
    save.unlink(missing_ok=True)
    code, values, log = start(game, rom, save, extra=("--restart-at", "30:de", *window))
    if window:
        del os.environ["SDL_VIDEO_DRIVER"]
    good = "end: the game starts again in another language (Deutsch)" in log and "----- started again -----" in log \
        and log.count("end: ") == 2 and "end: frame limit reached" in log
    if window:
        good &= log.count("window: 342x192") == 1 and "window: kept for the game started again, in Deutsch" in log
    print(f"  {'ok  ' if good else 'FAIL'} started again in German{' in the same window' if window else ''}")
    checks = [(what.replace("English (the default)", "German (after the restart)"), (lambda v: v == 0x33) if what.startswith("language") else test)
              for what, test in expected(False)]
    ok &= check("another game language", code, values, log, checks) and good

    # Encrypted secure area: the dump has other bytes there; dsd's extract has the decrypted ones.
    encrypted = WORK / "encrypted.nds"
    encrypted.write_bytes(make_rom(arm9, bytes((i * 13 + 1) & 0xFF for i in range(0x800))))
    extract = WORK / "extract"
    (extract / "arm9").mkdir(parents=True, exist_ok=True)
    (extract / "arm9" / "arm9.bin").write_bytes(arm9)
    save.unlink(missing_ok=True)
    code, values, log = start(game, encrypted, save, extract)
    ok &= check("encrypted secure area", code, values, log, expected(True))

    # The game stops changing its screens (its final loop): after 3 seconds the log says so, with the threads.
    code, _, log = start(game, rom, save, extra=("--frames", "260"))
    good = code == 0 and "stall: nothing changed on the screens and no new 3D frame since frame" in log \
        and "calls on the stack (innermost first, a guess): main:02000800+0x" in log and "(until the end)" in log \
        and "stall over" not in log
    if not good:
        print(log)
    print(f"stall detection: {'ok' if good else 'FAILED'}")
    ok &= good

    # A hard crash (a fault, a stack overflow) ends with exit code 3 and says where the game was.
    for kind in ("segv", "stack"):
        code, _, log = start(game, rom, save, extra=("--crash-test", kind))
        good = code == 3 and "CRASH:" in log and "last functions entered" in log and "main:02000800" in log
        if not good:
            print(log)
        print(f"crash report ({kind}): {'ok' if good else f'FAILED (exit {code})'}")
        ok &= good
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
