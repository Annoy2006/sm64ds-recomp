#!/usr/bin/env python3
"""Integration tests of the runtime with recompiled code: each program in tests/asm/runtime is assembled,
recompiled, linked with the runtime (BIOS included) and run; its result words must match.

    python3 tests/runtime_asm_test.py [boot|threads]...
"""

import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from difftest import BUILD, ROOT, elf_symbols, run  # noqa: E402

WORK = BUILD / "runtime-asm"
BASE = 0x02000000
RESULTS = 0x02200000

def log_word(start):
    """Four bytes of the threads' turn log 0 1 2 0 1 2 ... from index `start`, as a word."""
    return sum((((start + i) % 3) if start + i < 15 else 0) << (8 * i) for i in range(4))


PROGRAMS = {  # name: (overrides, [(description, check)])
    "boot": (None, [
        ("VCOUNT after VBlankIntrWait", lambda v: v == 192),
        ("VBlank count after the busy loop and two waits", lambda v: v == 5),
        ("divider quotient 1000 / -7", lambda v: v == (-142 & 0xFFFFFFFF)),
        ("divider remainder", lambda v: v == 6),
        ("square root of 1000000", lambda v: v == 1000),
        ("last word copied by DMA", lambda v: v == 0x44444444),
        ("timer 0 interrupts", lambda v: v == 2),
        ("VBlanks during the timer waits continue", lambda v: v > 5),
        ("end marker", lambda v: v == 0x600DF00D),
    ]),
    "threads": ("overrides.txt", [
        ("turn log bytes 0-3", lambda v: v == log_word(0)),
        ("turn log bytes 4-7", lambda v: v == log_word(4)),
        ("turn log bytes 8-11", lambda v: v == log_word(8)),
        ("turn log bytes 12-15", lambda v: v == log_word(12)),
        ("thread 1 (ARM) ran preempted", lambda v: v >= 1000),
        ("thread 2 (Thumb) ran preempted", lambda v: v >= 1000),
        ("main thread ran between", lambda v: v > 0),
        ("timer interrupts", lambda v: v > 3),
        ("end marker", lambda v: v == 0x600DF00D),
    ]),
    "scenes": ("scenes_overrides.txt", [
        ("the game's BeforeBehavior ran each time", lambda v: v == 3),
        ("r0 as the game's code left it", lambda v: v == 0),
        ("end marker", lambda v: v == 0x600DF00D),
    ]),
    "after": ("after_overrides.txt", [
        ("the game's code ran each time", lambda v: v == 3),
        ("F1's result as its code left it", lambda v: v == 0),
        ("F2's result as its code left it", lambda v: v == 0),
        ("F1's result, called through a register", lambda v: v == 0),
        ("end marker", lambda v: v == 0x600DF00D),
    ]),
}
# The scenes the runtime saw (asm_host's "scenes" line), for the programs that have scene hooks.
SCENES = {"scenes": "scenes SceneA_c,SceneB_c::sub_c", "after": "scenes SceneB_c,SceneA_c,SceneC_c,SceneB_c"}


def run_program(name, overrides, expected):
    work = WORK / name
    work.mkdir(parents=True, exist_ok=True)
    src = ROOT / f"tests/asm/runtime/{name}.s"
    obj, elf, binary = work / "code.o", work / "code.elf", work / "code.bin"
    run(["clang", "--target=armv5te-none-eabi", "-c", str(src), "-o", str(obj)])
    run(["ld.lld", f"-Ttext={BASE:#x}", "-e", "0", str(obj), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(binary)])
    lines, entry = [], None
    for sym, value, size, typ, bind, _ in elf_symbols(elf):
        if typ == "OBJECT" and bind == "GLOBAL":
            lines.append(f"{sym} kind:data(any) addr:{value:#010x}")
        if typ == "FUNC" and bind == "GLOBAL":
            lines.append(f"{sym} kind:function({'thumb' if value & 1 else 'arm'},size={size:#x}) addr:{value & ~1:#010x}")
            if sym == "entry":
                entry = value
    (work / "symbols.txt").write_text("\n".join(lines) + "\n")
    gen = work / "gen"
    for f in gen.glob("*.cpp") if gen.exists() else []:
        f.unlink()
    extra = ["--overrides", str(ROOT / "tests/asm/runtime" / overrides)] if overrides else []
    print(run([str(BUILD / "recomp"), "--module", "main", "--binary", str(binary), "--base", hex(BASE),
               "--symbols", str(work / "symbols.txt"), *extra, "--out", str(gen)]).strip())
    host = work / "asm_host"
    run(["clang++", "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
         "-fsanitize-trap=undefined", "-I", str(ROOT / "runtime/include"), "-I", str(ROOT / "runtime/src"),
         str(ROOT / "tests/runtime/asm_host.cpp"), *map(str, sorted(gen.glob("*.cpp"))),
         str(BUILD / "librecomp_runtime.a"), str(BUILD / "librecomp_runtime_core.a"), "-o", str(host)])
    out = run([str(host), str(binary), f"{entry:x}", f"{RESULTS:x}", str(len(expected))]).split("\n")
    failures = 0
    for (what, check), line in zip(expected, out):
        value = int(line, 16)
        ok = check(value)
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} {what}: {value:#x}")
    print(" ", out[len(expected)])
    if name in SCENES:
        ok = out[len(expected) + 1] == SCENES[name]
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} {out[len(expected) + 1]}")
    print(f"{name}: {'ok' if failures == 0 else f'{failures} FAILED'}")
    return failures == 0


def main():
    run(["cmake", "--build", str(BUILD), "--target", "recomp", "recomp_runtime"])
    wanted = sys.argv[1:] or list(PROGRAMS)
    ok = True
    for name in wanted:
        overrides, expected = PROGRAMS[name]
        ok &= run_program(name, overrides, expected)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
