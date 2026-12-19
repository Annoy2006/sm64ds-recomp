#!/usr/bin/env python3
"""Integration test of the runtime with recompiled code: tests/asm/runtime/boot.s is assembled, recompiled,
linked with the runtime (BIOS included) and run; its result words must match.

    python3 tests/runtime_asm_test.py
"""

import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
from difftest import BUILD, ROOT, elf_symbols, run  # noqa: E402

WORK = BUILD / "runtime-asm"
BASE = 0x02000000
RESULTS = 0x02200000

EXPECTED = [  # (description, check)
    ("VCOUNT after VBlankIntrWait", lambda v: v == 192),
    ("VBlank count after the busy loop and two waits", lambda v: v == 5),
    ("divider quotient 1000 / -7", lambda v: v == (-142 & 0xFFFFFFFF)),
    ("divider remainder", lambda v: v == 6),
    ("square root of 1000000", lambda v: v == 1000),
    ("last word copied by DMA", lambda v: v == 0x44444444),
    ("timer 0 interrupts", lambda v: v == 2),
    ("VBlanks during the timer waits continue", lambda v: v > 5),
    ("end marker", lambda v: v == 0x600DF00D),
]


def main():
    run(["cmake", "--build", str(BUILD), "--target", "recomp", "recomp_runtime"])
    WORK.mkdir(parents=True, exist_ok=True)
    src = ROOT / "tests/asm/runtime/boot.s"
    obj, elf, binary = WORK / "boot.o", WORK / "boot.elf", WORK / "boot.bin"
    run(["clang", "--target=armv5te-none-eabi", "-c", str(src), "-o", str(obj)])
    run(["ld.lld", f"-Ttext={BASE:#x}", "-e", "0", str(obj), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(binary)])
    lines, entry = [], None
    for name, value, size, typ, bind, _ in elf_symbols(elf):
        if typ == "FUNC" and bind == "GLOBAL":
            lines.append(f"{name} kind:function({'thumb' if value & 1 else 'arm'},size={size:#x}) addr:{value & ~1:#010x}")
            if name == "entry":
                entry = value
    (WORK / "symbols.txt").write_text("\n".join(lines) + "\n")
    gen = WORK / "gen"
    for f in gen.glob("*.cpp") if gen.exists() else []:
        f.unlink()
    print(run([str(BUILD / "recomp"), "--module", "main", "--binary", str(binary), "--base", hex(BASE),
               "--symbols", str(WORK / "symbols.txt"), "--out", str(gen)]).strip())
    host = WORK / "asm_host"
    run(["clang++", "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined",
         "-fsanitize-trap=undefined", "-I", str(ROOT / "runtime/include"), "-I", str(ROOT / "runtime/src"),
         str(ROOT / "tests/runtime/asm_host.cpp"), *map(str, sorted(gen.glob("*.cpp"))),
         str(BUILD / "librecomp_runtime.a"), str(BUILD / "librecomp_runtime_core.a"), "-o", str(host)])
    out = run([str(host), str(binary), f"{entry:x}", f"{RESULTS:x}", str(len(EXPECTED))]).split("\n")
    failures = 0
    for (what, check), line in zip(EXPECTED, out):
        value = int(line, 16)
        ok = check(value)
        failures += not ok
        print(f"  {'ok  ' if ok else 'FAIL'} {what}: {value:#x}")
    print(out[len(EXPECTED)])
    print("runtime asm test:", "ok" if failures == 0 else f"{failures} FAILED")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
