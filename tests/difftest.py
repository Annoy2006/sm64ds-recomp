#!/usr/bin/env python3
"""Differential tests for the recompiler.

Each suite is a small ARM9 binary (random instruction sequences, or hand-written assembly). The binary
is recompiled to C++, built together with tests/harness.cpp, and run on many register states. The same
states run in Unicorn (ARM926 model, ARMv5TE like the DS's ARM946E-S). Registers, flags and memory must
match exactly.

    .venv/bin/python tests/difftest.py [--seed N] [--functions N] [--cases N] [--suite NAME]
"""

import argparse
import pathlib
import random
import re
import shutil
import struct
import subprocess
import sys
import zlib

from unicorn import UC_ARCH_ARM, UC_HOOK_INTR, UC_MODE_ARM, Uc, UcError
from unicorn.arm_const import (UC_ARM_REG_CPSR, UC_ARM_REG_PC, UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2,
                               UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5, UC_ARM_REG_R6, UC_ARM_REG_R7,
                               UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11, UC_ARM_REG_R12,
                               UC_ARM_REG_R13, UC_ARM_REG_R14, UC_CPU_ARM_926)

ROOT = pathlib.Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
WORK = BUILD / "difftest"

# Memory layout, shared with tests/harness.cpp.
RAM_BASE, RAM_SIZE = 0x02000000, 0x00400000
CODE_BASE = 0x02000000
DATA_BASE, DATA_SIZE = 0x02100000, 0x00040000
STACK_BASE, STACK_SIZE = 0x02200000, 0x00004000
ITCM_BASE, ITCM_SIZE = 0x01FF8000, 0x00008000
SENTINEL = 0x02300000  # initial LR: execution ends when it returns there
DATA_MID = DATA_BASE + DATA_SIZE // 2
MEM_SEEDS = 4

REGS = [UC_ARM_REG_R0, UC_ARM_REG_R1, UC_ARM_REG_R2, UC_ARM_REG_R3, UC_ARM_REG_R4, UC_ARM_REG_R5,
        UC_ARM_REG_R6, UC_ARM_REG_R7, UC_ARM_REG_R8, UC_ARM_REG_R9, UC_ARM_REG_R10, UC_ARM_REG_R11,
        UC_ARM_REG_R12, UC_ARM_REG_R13, UC_ARM_REG_R14]
M32 = 0xFFFFFFFF


def fill_word(i, seed):
    x = (i * 0x9E3779B1 + seed * 0x85EBCA77) & M32
    x ^= x >> 15
    x = (x * 0x2C1B3C6D) & M32
    x ^= x >> 12
    return x


def memory_image(seed):
    return struct.pack(f"<{DATA_SIZE // 4}I", *(fill_word(i, seed) for i in range(DATA_SIZE // 4)))


# --------------------------------------------------------------------------------------------------------
# Random ARM instruction sequences. Register roles keep every memory access inside the data area:
#   r0-r7  free (results); r8 word/doubleword base (8-aligned); r9 halfword base (even);
#   r10 byte base; r11 LDM/STM and SWP base (4-aligned); r12 small offset (multiple of 8).
# Random instructions only write r0-r7, except base writeback, which keeps each base's alignment.
# --------------------------------------------------------------------------------------------------------

class ArmGen:
    def __init__(self, rng):
        self.r = rng

    def cond(self):
        return 0xE if self.r.random() < 0.5 else self.r.randrange(14)

    def src(self):
        return self.r.randrange(13)

    def dst(self):
        return self.r.randrange(8)

    def dp(self):
        r = self.r
        op = r.randrange(16)
        s = 1 if 8 <= op <= 11 else r.randrange(2)
        rd = 0 if 8 <= op <= 11 else self.dst()
        rn = 0 if op in (13, 15) else self.src()
        form = r.randrange(5)
        if form == 0:  # rotated immediate
            op2 = (1 << 25) | (r.randrange(16) << 8) | r.randrange(256)
        elif form == 1:  # small unrotated immediate: often equal to small register values
            op2 = (1 << 25) | r.randrange(64)
        elif form == 2:  # plain register, often the same as Rn (CMP r3, r3 / SUBS r1, r2, r2)
            op2 = rn if r.random() < 0.4 else self.src()
        elif form == 3:  # shift by immediate
            op2 = (r.randrange(32) << 7) | (r.randrange(4) << 5) | self.src()
        else:  # shift by register
            op2 = (self.src() << 8) | (r.randrange(4) << 5) | 0x10 | self.src()
        return (self.cond() << 28) | (op << 21) | (s << 20) | (rn << 16) | (rd << 12) | op2

    def mul(self):
        r = self.r
        rd = self.dst()
        rm = r.choice([x for x in range(13) if x != rd])
        acc = r.randrange(2)
        rn = self.src() if acc else 0  # MUL: Rn field should be zero
        return ((self.cond() << 28) | (acc << 21) | (r.randrange(2) << 20) | (rd << 16)
                | (rn << 12) | (self.src() << 8) | 0x90 | rm)

    def mull(self):
        r = self.r
        lo, hi = r.sample(range(8), 2)
        rm = r.choice([x for x in range(13) if x not in (lo, hi)])
        return ((self.cond() << 28) | 0x00800090 | (r.randrange(2) << 22) | (r.randrange(2) << 21)
                | (r.randrange(2) << 20) | (hi << 16) | (lo << 12) | (self.src() << 8) | rm)

    def dsp(self):
        r = self.r
        kind = r.randrange(6)
        c = self.cond() << 28
        if kind < 4:  # SMLAxy, SMLAWy/SMULWy, SMLALxy, SMULxy
            x, y = r.randrange(2), r.randrange(2)
            d, n = self.dst(), self.src()
            if kind == 2:
                n, d = r.sample(range(8), 2)
            if kind == 3 or (kind == 1 and x):
                n = 0
            return c | 0x01000080 | (kind << 21) | (d << 16) | (n << 12) | (self.src() << 8) | (y << 6) | (x << 5) | self.src()
        if kind == 4:  # QADD, QSUB, QDADD, QDSUB
            return c | 0x01000050 | (r.randrange(4) << 21) | (self.src() << 16) | (self.dst() << 12) | self.src()
        return c | 0x016F0F10 | (self.dst() << 12) | self.src()  # CLZ

    def ldst(self):
        r = self.r
        byte, load = r.randrange(2), r.randrange(2)
        base = 10 if byte else 8
        pre = r.randrange(2)
        wb = r.randrange(2) if pre else 0
        writeback = (not pre) or wb
        ins = (self.cond() << 28) | (1 << 26) | (pre << 24) | (r.randrange(2) << 23) | (byte << 22) | (wb << 21)
        ins |= (load << 20) | (base << 16) | (self.dst() << 12)
        if r.random() < 0.3:  # register offset: r12, LSL #0..2
            ins |= (1 << 25) | (r.randrange(3) << 7) | 12
        elif byte:
            ins |= r.randrange(1024 if writeback else 4096)
        else:
            ins |= r.randrange(128) * 8 if writeback else r.randrange(1024) * 4
        return ins

    def ldst_extra(self):
        r = self.r
        kind = r.choice(["ldrh", "strh", "ldrsb", "ldrsh", "ldrd", "strd"])
        load, sh = {"ldrh": (1, 1), "strh": (0, 1), "ldrsb": (1, 2), "ldrsh": (1, 3), "ldrd": (0, 2), "strd": (0, 3)}[kind]
        base = {"ldrsb": 10, "ldrd": 8, "strd": 8}.get(kind, 9)
        pre = r.randrange(2)
        wb = r.randrange(2) if pre else 0
        rd = r.choice([0, 2, 4, 6]) if kind in ("ldrd", "strd") else self.dst()
        ins = (self.cond() << 28) | (pre << 24) | (r.randrange(2) << 23) | (wb << 21) | (load << 20)
        ins |= (base << 16) | (rd << 12) | 0x90 | (sh << 5)
        if r.random() < 0.3:
            ins |= 12  # register offset r12
        else:
            if kind in ("ldrd", "strd"):
                imm = r.randrange(32) * 8
            elif kind == "ldrsb":
                imm = r.randrange(256)
            else:
                imm = r.randrange(128) * 2
            ins |= (1 << 22) | ((imm >> 4) << 8) | (imm & 0xF)
        return ins

    def block(self):
        r = self.r
        regs = r.randrange(1, 256)
        return ((self.cond() << 28) | (4 << 25) | (r.randrange(2) << 24) | (r.randrange(2) << 23)
                | (r.randrange(2) << 21) | (r.randrange(2) << 20) | (11 << 16) | regs)

    def swp(self):
        byte = self.r.randrange(2)
        return (self.cond() << 28) | 0x01000090 | (byte << 22) | ((10 if byte else 11) << 16) | (self.dst() << 12) | self.dst()

    def literal(self, addr, func_end):
        off = func_end - (addr + 8) + 4 * self.r.randrange(16)
        return (self.cond() << 28) | 0x059F0000 | (self.dst() << 12) | off

    def swi(self):
        return (self.cond() << 28) | 0x0F000000 | (self.r.randrange(256) << 16)

    def function(self, base, length):
        r = self.r
        end = base + 4 * (length + 1)
        words = []
        for i in range(length):
            addr = base + 4 * i
            pick = r.random()
            if pick < 0.40:
                w = self.dp()
            elif pick < 0.47:
                w = self.mul()
            elif pick < 0.52:
                w = self.mull()
            elif pick < 0.60:
                w = self.dsp()
            elif pick < 0.72:
                w = self.ldst()
            elif pick < 0.80:
                w = self.ldst_extra()
            elif pick < 0.86:
                w = self.block()
            elif pick < 0.89:
                w = self.swp()
            elif pick < 0.93:
                w = self.literal(addr, end)
            elif pick < 0.95:
                w = self.swi()
            else:  # forward branch to a later instruction or the final BX LR
                target = base + 4 * r.randrange(i + 1, length + 1)
                w = (self.cond() << 28) | 0x0A000000 | (((target - addr - 8) >> 2) & 0xFFFFFF)
            words.append(w)
        words.append(0xE12FFF1E)  # bx lr
        return struct.pack(f"<{len(words)}I", *words)


# --------------------------------------------------------------------------------------------------------
# Random Thumb sequences: r0-r6 free, r7 data base (8-aligned, never written), r8-r12 free (hi registers).
# --------------------------------------------------------------------------------------------------------

class ThumbGen:
    def __init__(self, rng):
        self.r = rng

    def lo(self):
        return self.r.randrange(8)

    def dst(self):
        return self.r.randrange(7)

    def function(self, base, length):
        r = self.r
        end = base + 2 * (length + 1)
        hs = []
        for i in range(length):
            addr = base + 2 * i
            pick = r.random()
            if pick < 0.12:  # shift by immediate
                h = (r.randrange(3) << 11) | (r.randrange(32) << 6) | (self.lo() << 3) | self.dst()
            elif pick < 0.22:  # add/sub register or imm3
                h = 0x1800 | (r.randrange(2) << 10) | (r.randrange(2) << 9) | (self.lo() << 6) | (self.lo() << 3) | self.dst()
            elif pick < 0.32:  # mov/cmp/add/sub imm8
                op = r.randrange(4)
                h = 0x2000 | (op << 11) | ((self.lo() if op == 1 else self.dst()) << 8) | r.randrange(256)
            elif pick < 0.52:  # ALU
                op = r.randrange(16)
                h = 0x4000 | (op << 6) | (self.lo() << 3) | (self.lo() if op in (8, 10, 11) else self.dst())
            elif pick < 0.60:  # hi register add/cmp/mov, at least one hi register
                op = r.randrange(3)
                while True:
                    rs = r.randrange(13)
                    rd = r.randrange(13) if op == 1 else r.choice([0, 1, 2, 3, 4, 5, 6, 8, 9, 10, 11, 12])
                    if rs >= 8 or rd >= 8:
                        break
                h = 0x4400 | (op << 8) | ((rd >> 3) << 7) | ((rs >> 3) << 6) | ((rs & 7) << 3) | (rd & 7)
            elif pick < 0.74:  # load/store with immediate offset from r7
                kind = r.randrange(3)
                load = r.randrange(2)
                rd = self.dst() if load else self.lo()
                if kind == 0:
                    h = 0x6000 | (load << 11) | (r.randrange(32) << 6) | (7 << 3) | rd
                elif kind == 1:
                    h = 0x7000 | (load << 11) | (r.randrange(32) << 6) | (7 << 3) | rd
                else:
                    h = 0x8000 | (load << 11) | (r.randrange(32) << 6) | (7 << 3) | rd
            elif pick < 0.78:  # SP-relative
                load = r.randrange(2)
                h = 0x9000 | (load << 11) | ((self.dst() if load else self.lo()) << 8) | r.randrange(256)
            elif pick < 0.81:  # literal beyond the end of the function
                first = ((end - ((addr + 4) & ~3)) + 3) // 4
                h = 0x4800 | (self.dst() << 8) | (first + r.randrange(16))
            elif pick < 0.84:  # add rd, pc/sp, #imm
                h = 0xA000 | (r.randrange(2) << 11) | (self.dst() << 8) | r.randrange(256)
            elif pick < 0.86:  # add/sub sp
                h = 0xB000 | (r.randrange(2) << 7) | r.randrange(17)
            elif pick < 0.91:  # push {list, lr?} / pop {list} (no pc, never r7)
                if r.randrange(2):
                    h = 0xB400 | (r.randrange(2) << 8) | r.randrange(1, 256)
                else:
                    h = 0xBC00 | r.randrange(1, 128)
            elif pick < 0.93:  # swi
                h = 0xDF00 | r.randrange(256)
            else:  # forward conditional or unconditional branch
                target = base + 2 * r.randrange(i + 1, length + 1)
                off = (target - addr - 4) >> 1
                if r.randrange(2):
                    h = 0xD000 | (r.randrange(14) << 8) | (off & 0xFF)
                else:
                    h = 0xE000 | (off & 0x7FF)
            hs.append(h)
        hs.append(0x4770)  # bx lr
        return struct.pack(f"<{len(hs)}H", *hs)


# --------------------------------------------------------------------------------------------------------

class Suite:
    def __init__(self, name, code, functions, register_roles):
        self.name = name
        self.code = code            # bytes loaded at CODE_BASE
        self.functions = functions  # list of (name, addr, size, thumb)
        self.roles = register_roles


def fuzz_suite(name, rng, count, thumb):
    gen = ThumbGen(rng) if thumb else ArmGen(rng)
    code = bytearray()
    functions = []
    for i in range(count):
        addr = CODE_BASE + len(code)
        body = gen.function(addr, rng.randrange(4, 24))
        functions.append((f"fuzz_{i:04d}", addr, len(body), thumb))
        code += body
        code += bytes((-len(code)) % 8)
    code += bytes(rng.randrange(256) for _ in range(4096))  # literal loads may read past the last function
    return Suite(name, bytes(code), functions, "thumb" if thumb else "arm")


def asm_suite(name, source):
    work = WORK / name
    work.mkdir(parents=True, exist_ok=True)
    obj, elf, binary = work / "code.o", work / "code.elf", work / "code.bin"
    run(["clang", "--target=armv5te-none-eabi", "-c", str(source), "-o", str(obj)])
    run(["ld.lld", f"-Ttext={CODE_BASE:#x}", "-e", "0", str(obj), "-o", str(elf)])
    run(["llvm-objcopy", "-O", "binary", str(elf), str(binary)])
    functions = []
    for line in run(["llvm-readelf", "-sW", str(elf)]).splitlines():
        f = line.split()
        if len(f) >= 8 and f[3] == "FUNC":
            value, size = int(f[1], 16), int(f[2], 0)
            functions.append((f[7], value & ~1, size, bool(value & 1)))
    functions.sort(key=lambda f: f[1])
    return Suite(name, binary.read_bytes(), functions, "asm")


def run(cmd, **kw):
    p = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if p.returncode != 0:
        sys.exit(f"command failed: {' '.join(map(str, cmd))}\n{p.stdout}{p.stderr}")
    return p.stdout


def random_value(rng):
    pick = rng.random()
    if pick < 0.5:
        return rng.getrandbits(32)
    if pick < 0.7:
        return rng.randrange(64)
    if pick < 0.8:
        return (-rng.randrange(1, 64)) & M32
    return rng.choice([0, 1, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF, 0xFFFF, 0x8000, 0x7FFF, 0x10000, 0x80, 0xFF])


def make_cases(suite, rng, per_function):
    cases = []
    for (_, addr, _, thumb) in suite.functions:
        for _ in range(per_function):
            r = []
            for _ in range(15):  # reuse earlier values now and then: equal operands hit edge cases (CMP equal, ...)
                r.append(rng.choice(r) if r and rng.random() < 0.3 else random_value(rng))
            if suite.roles == "thumb":
                r[7] = DATA_MID + 8 * rng.randrange(256)
            else:
                r[8] = DATA_MID + 8 * rng.randrange(256)
                r[9] = DATA_MID + 2 * rng.randrange(1024)
                r[10] = DATA_MID + rng.randrange(2048)
                r[11] = DATA_MID + 4 * rng.randrange(512)
                r[12] = 8 * rng.randrange(64)
            r[13] = STACK_BASE + STACK_SIZE // 2
            r[14] = SENTINEL
            cases.append((addr | int(thumb), r, rng.randrange(32), rng.randrange(MEM_SEEDS)))
    return cases


class Reference:
    """Runs cases in Unicorn."""

    def __init__(self, loads, variants=None):
        """loads: [(addr, bytes)] written once; variants: {k: (addr, bytes)} written for cases that select k."""
        self.uc = Uc(UC_ARCH_ARM, UC_MODE_ARM)
        self.uc.ctl_set_cpu_model(UC_CPU_ARM_926)
        self.uc.mem_map(RAM_BASE, RAM_SIZE)
        self.uc.mem_map(ITCM_BASE, ITCM_SIZE)
        for addr, data in loads:
            self.uc.mem_write(addr, data)
        self.variants = variants or {}
        self.loaded_variant = None
        self.images = [memory_image(s) for s in range(MEM_SEEDS)]
        self.zero_stack = bytes(STACK_SIZE)
        self.uc.hook_add(UC_HOOK_INTR, self._interrupt)

    def _interrupt(self, uc, intno, _user):
        if intno != 2:  # EXCP_SWI
            uc.emu_stop()
            self.error = f"exception {intno}"
            return
        pc = uc.reg_read(UC_ARM_REG_PC)
        if uc.reg_read(UC_ARM_REG_CPSR) & 0x20:
            number = uc.mem_read(pc - 2, 1)[0]
        else:
            number = uc.mem_read(pc - 2, 1)[0]  # bits 23:16 of the SWI word
        uc.reg_write(UC_ARM_REG_R0, (uc.reg_read(UC_ARM_REG_R0) + number) & M32)

    def run(self, case):
        target, regs, flags, seed = case[:4]
        uc = self.uc
        self.error = None
        if len(case) > 4 and case[4] != self.loaded_variant:
            addr, data = self.variants[case[4]]
            uc.mem_write(addr, data)
            uc.ctl_remove_cache(addr, addr + len(data))  # Unicorn keeps translated blocks of the old code
            self.loaded_variant = case[4]
        uc.mem_write(DATA_BASE, self.images[seed])
        uc.mem_write(STACK_BASE, self.zero_stack)
        cpsr = ((flags >> 4 & 1) << 31) | ((flags >> 3 & 1) << 30) | ((flags >> 2 & 1) << 29) | ((flags >> 1 & 1) << 28)
        cpsr |= (flags & 1) << 27 | 0x1F
        uc.reg_write(UC_ARM_REG_CPSR, cpsr)
        for reg, value in zip(REGS, regs):
            uc.reg_write(reg, value)
        try:
            uc.emu_start(target, SENTINEL, count=200000)
        except UcError as e:
            return f"ERROR unicorn {e} at {uc.reg_read(UC_ARM_REG_PC):08x}"
        if self.error:
            return "ERROR " + self.error
        if uc.reg_read(UC_ARM_REG_PC) != SENTINEL:
            return f"ERROR did not return (pc {uc.reg_read(UC_ARM_REG_PC):08x})"
        out = [uc.reg_read(r) for r in REGS]
        c = uc.reg_read(UC_ARM_REG_CPSR)
        f = (c >> 27) & 0x1F
        crc = zlib.crc32(uc.mem_read(STACK_BASE, STACK_SIZE), zlib.crc32(uc.mem_read(DATA_BASE, DATA_SIZE)))
        return " ".join(f"{v:08x}" for v in out) + f" {f:02x} {crc:08x}"


def disassemble(code, base, addr, size, thumb):
    """One line per instruction; each is disassembled on its own so addresses stay aligned."""
    triple = "thumbv5te-none-eabi" if thumb else "armv5te-none-eabi"
    lines, a, end = [], addr, addr + size
    while a < end:
        n = 2 if thumb else 4
        raw = code[a - base: a - base + n]
        if thumb and (raw[1] & 0xF8) == 0xF0:  # BL/BLX prefix: disassemble the pair
            n = 4
            raw = code[a - base: a - base + n]
        p = subprocess.run(["llvm-mc", "--disassemble", f"-triple={triple}"], input=" ".join(f"0x{b:02x}" for b in raw),
                           capture_output=True, text=True)
        text = " ".join(l.strip() for l in p.stdout.splitlines() if l.strip() and not l.strip().startswith(".")) or "<invalid>"
        word = int.from_bytes(raw, "little")
        lines.append(f"    {a:08x}: {word:0{2 * n}x}  {text}")
        a += n
    return "\n".join(lines)


def build_harness(work, gen, harness_flags):
    """The generated code plus tests/harness.cpp, linked with the runtime (without its BIOS)."""
    harness = work / "harness"
    run(["clang++", "-std=c++20", "-O1", "-g", "-Wall", "-Wextra", "-Werror", *harness_flags,
         "-I", str(ROOT / "runtime/include"), "-I", str(ROOT / "runtime/src"), str(ROOT / "tests/harness.cpp"),
         *map(str, sorted(gen.glob("*.cpp"))), str(BUILD / "librecomp_runtime_core.a"), "-o", str(harness)])
    return harness


def case_line(case):
    t, r, fl, seed = case[:4]
    line = f"{t:x} " + " ".join(f"{v:x}" for v in r) + f" {fl:x} {seed:x}"
    return line + (f" {case[4]:x}\n" if len(case) > 4 else "\n")


def compare(name, cases, harness, setup, ref, describe):
    """Runs the cases natively and in Unicorn; describe(case) returns (title, listing) for a mismatch."""
    native = subprocess.run([str(harness), str(setup)], input="".join(map(case_line, cases)), capture_output=True,
                            text=True)
    native_out = native.stdout.splitlines()
    failures = 0
    for i, case in enumerate(cases):
        expected = ref.run(case)
        got = native_out[i] if i < len(native_out) else f"ERROR harness stopped: {native.stderr.strip()}"
        if got == expected:
            continue
        failures += 1
        if failures <= 5:
            title, listing = describe(case)
            print(f"\nMISMATCH in {title} case {i}")
            variant = f" variant {case[4]}" if len(case) > 4 else ""
            print("  input   ", " ".join(f"{v:08x}" for v in case[1]), f"flags {case[2]:02x} seed {case[3]}{variant}")
            print("  unicorn ", expected)
            print("  recomp  ", got)
            if not got.startswith("ERROR") and not expected.startswith("ERROR"):
                e, g = expected.split(), got.split()
                names = [f"r{n}" for n in range(15)] + ["flags", "memory"]
                print("  differs:", ", ".join(n for n, a, b in zip(names, e, g) if a != b))
            if listing:
                print(listing)
        if got.startswith("ERROR harness"):
            break
    status = "ok" if failures == 0 else f"{failures} FAILED"
    print(f"{name}: {len(cases)} cases, {status}")
    return failures == 0


def check(suite, cases, harness_flags):
    work = WORK / suite.name
    gen = work / "gen"
    if gen.exists():
        shutil.rmtree(gen)
    work.mkdir(parents=True, exist_ok=True)
    (work / "code.bin").write_bytes(suite.code)
    with open(work / "symbols.txt", "w") as f:
        for name, addr, size, thumb in suite.functions:
            f.write(f"{name} kind:function({'thumb' if thumb else 'arm'},size={size:#x}) addr:{addr:#010x}\n")

    print(run([str(BUILD / "recomp"), "--module", "test", "--binary", str(work / "code.bin"), "--base", hex(CODE_BASE),
               "--symbols", str(work / "symbols.txt"), "--out", str(gen)]).strip())
    (work / "setup.txt").write_text(f"load {CODE_BASE:x} {work / 'code.bin'}\n")
    harness = build_harness(work, gen, harness_flags)

    by_addr = {addr: (name, size, thumb) for name, addr, size, thumb in suite.functions}

    def describe(case):
        name, size, thumb = by_addr[case[0] & ~1]
        return f"{name} ({'thumb' if thumb else 'arm'})", disassemble(suite.code, CODE_BASE, case[0] & ~1, size, thumb)

    return compare(suite.name, cases, harness, work / "setup.txt", Reference([(CODE_BASE, suite.code)]), describe)


# --------------------------------------------------------------------------------------------------------
# Overlay suite: a small dsd project built from tests/asm/overlay. Main module, ITCM and three overlays;
# ov0 and ov1 share 0x02080000. Each case runs with ov0 or ov1 loaded (the case's variant). Checks the
# project reader, relocations, extra entry points (mid-function calls, dsd labels) and the dispatcher.

OVERLAY_SRC = ROOT / "tests/asm/overlay"
OVERLAY_MODULES = [  # name, source, base, overlay id (None: resident)
    ("main", "main.s", 0x02000000, None),
    ("itcm", "itcm.s", ITCM_BASE, None),
    ("ov000", "ov0.s", 0x02080000, 0),
    ("ov001", "ov1.s", 0x02080000, 1),
    ("ov002", "ov2.s", 0x02090000, 2),
]
RELOC_DEST = {"main": "main", "itcm": "itcm", "ov2": "overlay(2)", "ov01": "overlays(0,1)"}
SLOT_BASE, SLOT_OVERLAYS = 0x02080000, {0: "ov000", 1: "ov001"}  # variant k loads overlay k into the slot


def elf_symbols(path):
    """(name, value, size, type, bind, section) of every named symbol."""
    out = []
    for line in run(["llvm-readelf", "-sW", str(path)]).splitlines():
        f = line.split()
        if len(f) >= 8 and f[0].endswith(":") and f[0][:-1].isdigit():
            out.append((f[7], int(f[1], 16), int(f[2], 0), f[3], f[4], f[6]))
    return out


def build_overlay_project(work):
    """Assembles and links the modules (twice: the second link knows every module's addresses), then writes
    the extracted-ROM layout and the dsd config the recompiler reads. Returns {name: (base, bytes, symbols)}."""
    objs = {}
    for name, src, base, _ in OVERLAY_MODULES:
        obj = work / f"{name}.o"
        run(["clang", "--target=armv5te-none-eabi", "-c", f"-Wa,-I{OVERLAY_SRC}", str(OVERLAY_SRC / src), "-o", str(obj)])
        objs[name] = obj

    def link(addresses):
        result = {}
        for name, _, base, _ in OVERLAY_MODULES:
            undefined = [s[0] for s in elf_symbols(objs[name]) if s[5] == "UND"]
            elf = work / f"{name}.elf"
            defsyms = [f"--defsym={u}={addresses.get(u, base):#x}" for u in undefined]
            run(["ld.lld", f"-Ttext={base:#x}", "-e", "0", *defsyms, str(objs[name]), "-o", str(elf)])
            result[name] = elf
        return result

    elfs = link({})
    addresses = {}
    for name, elf in elfs.items():
        for sym, value, size, typ, bind, sec in elf_symbols(elf):
            if typ == "FUNC" and bind == "GLOBAL":
                addresses[sym] = value
    elfs = link(addresses)

    modules = {}
    for name, _, base, _ in OVERLAY_MODULES:
        binary = work / f"{name}.bin"
        run(["llvm-objcopy", "-O", "binary", str(elfs[name]), str(binary)])
        modules[name] = (base, binary.read_bytes(), elf_symbols(elfs[name]))

    # Extracted ROM, as `dsd rom extract` (ds-rom) writes it.
    rom = work / "extract"
    (rom / "arm9").mkdir(parents=True, exist_ok=True)
    (rom / "arm9_overlays").mkdir(parents=True, exist_ok=True)
    (rom / "config.yaml").write_text(
        "header: header.yaml\narm9_bin: arm9/arm9.bin\narm9_config: arm9/arm9.yaml\n"
        "arm7_bin: arm7/arm7.bin\narm7_config: arm7/arm7.yaml\n"
        "itcm:\n  bin: arm9/itcm.bin\n  config: arm9/itcm.yaml\n"
        "dtcm:\n  bin: arm9/dtcm.bin\n  config: arm9/dtcm.yaml\n"
        "unknown_autoloads: []\narm9_overlays: arm9_overlays/overlays.yaml\nbanner: banner/banner.yaml\n")
    (rom / "arm9/arm9.bin").write_bytes(modules["main"][1])
    (rom / "arm9/arm9.yaml").write_text(
        f"base_address: {modules['main'][0]}\nentry_function: {modules['main'][0]}\n"
        "build_info:\n  bss_start: 0\nencrypted: false\ncompressed: false\n")
    (rom / "arm9/itcm.bin").write_bytes(modules["itcm"][1])
    (rom / "arm9/itcm.yaml").write_text(f"base_address: {ITCM_BASE}\ncode_size: {len(modules['itcm'][1])}\n"
                                         "bss_size: 0\nkind: Itcm\n")
    lines = ["table_signed: false", "overlays:"]
    for name, _, base, ov in OVERLAY_MODULES:
        if ov is None:
            continue
        (rom / "arm9_overlays" / f"{name}.bin").write_bytes(modules[name][1])
        lines += [f"- id: {ov}", f"  base_address: {base:#x}", f"  code_size: {len(modules[name][1])}",
                  "  bss_size: 0", "  ctor_start: 0", "  ctor_end: 0", f"  file_id: {ov}", "  compressed: false",
                  "  signed: false", f"  file_name: {name}.bin  # comment"]
    (rom / "arm9_overlays/overlays.yaml").write_text("\n".join(lines) + "\n")

    # dsd project config, symbols and relocations.
    cfg = work / "config"
    yaml = ["rom_config: ../extract/config.yaml", "build_path: ../build", "delinks_path: ../build/delinks"]
    autoloads, overlays = [], []
    for name, _, base, ov in OVERLAY_MODULES:
        d = cfg if name == "main" else cfg / name if ov is None else cfg / "overlays" / name
        d.mkdir(parents=True, exist_ok=True)
        rel = d.relative_to(cfg)
        prefix = "" if str(rel) == "." else f"{rel}/"
        entry = [f"name: {name}", f"object: ../build/{name}.bin", "hash: 0000000000000000",
                 f"delinks: {prefix}delinks.txt", f"symbols: {prefix}symbols.txt", f"relocations: {prefix}relocs.txt"]
        if name == "main":
            yaml += ["main_module:"] + [f"  {e}" for e in entry]
        elif ov is None:
            autoloads.append(["kind: Itcm"] + entry)
        else:
            overlays.append([f"id: {ov}"] + entry)

        base_, code, syms = modules[name]
        funcs = {v & ~1 for s, v, size, t, b, sec in syms if t == "FUNC" and b == "GLOBAL"}
        thumb_at = {}
        for s, v, size, t, b, sec in syms:
            if t == "FUNC":
                thumb_at[v & ~1] = bool(v & 1)
        sym_lines, reloc_lines = ["// generated by tests/difftest.py"], []
        for s, v, size, t, b, sec in syms:
            if t == "FUNC" and b == "GLOBAL":
                mode = "thumb" if v & 1 else "arm"
                sym_lines.append(f"{s} kind:function({mode},size={size:#x}) addr:{v & ~1:#010x}")
            elif s.startswith("E_"):
                sym_lines.append(f"{s} kind:label(arm) addr:{v:#010x}  // entry only data refers to")
            elif s.startswith("R_") or s.startswith("RL_"):
                dest = RELOC_DEST[s.split("_")[1]]
                if s.startswith("RL_"):
                    to = int.from_bytes(code[v - base_: v - base_ + 4], "little")
                    reloc_lines.append(f"from:{v:#010x} kind:load to:{to:#010x} module:{dest}")
                else:
                    host = max(a for a in funcs if a <= v)
                    word = int.from_bytes(code[v - base_: v - base_ + 4], "little")
                    kind = "thumb_call" if thumb_at[host] else ("arm_branch" if (word >> 24) & 0xF == 0xA else "arm_call")
                    reloc_lines.append((v, kind, dest))
        resolved = []
        for item in reloc_lines:
            if isinstance(item, str):
                resolved.append(item)
                continue
            v, kind, dest = item
            word = int.from_bytes(code[v - base_: v - base_ + 4], "little")
            to = (v + 8 + (((word & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4) & M32
            resolved.append(f"from:{v:#010x} kind:{kind} to:{to:#010x} module:{dest}")
        (d / "symbols.txt").write_text("\n".join(sym_lines) + "\n")
        (d / "relocs.txt").write_text("\n".join(resolved) + ("\n" if resolved else ""))
    yaml += ["autoloads:"] + ["  - " + "\n    ".join(a) for a in autoloads]
    yaml += ["overlays:"] + ["  - " + "\n    ".join(o) for o in overlays]
    (cfg / "config.yaml").write_text("\n".join(yaml) + "\n")
    return modules


def check_overlays(rng, per_function, harness_flags):
    work = WORK / "overlay"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    modules = build_overlay_project(work)
    gen = work / "gen"
    print(run([str(BUILD / "recomp"), "--project", str(work / "config/config.yaml"), "--out", str(gen)]).strip())
    harness = build_harness(work, gen, harness_flags)

    # Variant images cover the whole slot, so no bytes of the other overlay stay behind.
    slot_size = max(len(modules[n][1]) for n in SLOT_OVERLAYS.values())
    variants = {k: (SLOT_BASE, modules[n][1].ljust(slot_size, b"\0")) for k, n in SLOT_OVERLAYS.items()}
    resident = [(modules[n][0], modules[n][1]) for n in ("main", "itcm", "ov002")]
    setup = [f"load {a:x} {work / (n + '.bin')}" for n, (a, _) in zip(("main", "itcm", "ov002"), resident)]
    for k, (a, data) in variants.items():
        (work / f"variant{k}.bin").write_bytes(data)
        setup.append(f"variant {k} {a:x} {work / f'variant{k}.bin'}")
    (work / "setup.txt").write_text("\n".join(setup) + "\n")

    functions = []  # (module, name, addr, size, thumb)
    for name, (base, code, syms) in modules.items():
        for s, v, size, t, b, sec in syms:
            if t == "FUNC" and b == "GLOBAL":
                functions.append((name, s, v & ~1, size, bool(v & 1)))
    cases = []
    for module, name, addr, size, thumb in functions:
        allowed = [k for k, n in SLOT_OVERLAYS.items() if n == module] or list(SLOT_OVERLAYS)
        for _ in range(per_function):
            r = [random_value(rng) for _ in range(15)]
            r[13] = STACK_BASE + STACK_SIZE // 2
            r[14] = SENTINEL
            cases.append((addr | int(thumb), r, rng.randrange(32), rng.randrange(MEM_SEEDS), rng.choice(allowed)))

    info = {addr: (module, name, size, thumb) for module, name, addr, size, thumb in functions}

    def describe(case):
        variant = case[4]
        module, name, size, thumb = info[case[0] & ~1]
        if module in SLOT_OVERLAYS.values():
            module = SLOT_OVERLAYS[variant]
        base, code, _ = modules[module]
        return f"{module}:{name} ({'thumb' if thumb else 'arm'})", disassemble(code, base, case[0] & ~1, size, thumb)

    return compare("overlay", cases, harness, work / "setup.txt", Reference(resident, variants), describe)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--functions", type=int, default=300, help="random functions per fuzz suite")
    ap.add_argument("--cases", type=int, default=8, help="register states per function")
    ap.add_argument("--suite", action="append", help="only these suites (arm, thumb, asm, overlay)")
    ap.add_argument("--no-sanitize", action="store_true", help="build the harness without UBSan")
    args = ap.parse_args()

    run(["cmake", "--build", str(BUILD), "--target", "recomp", "recomp_runtime_core"])
    # UBSan in trap mode: needs no runtime library, stops the harness on undefined behaviour.
    flags = [] if args.no_sanitize else ["-fsanitize=undefined", "-fsanitize-trap=undefined"]
    wanted = set(args.suite or ["arm", "thumb", "asm", "overlay"])
    rng = random.Random(args.seed)
    suites = []
    if "arm" in wanted:
        suites.append(fuzz_suite("arm", rng, args.functions, thumb=False))
    if "thumb" in wanted:
        suites.append(fuzz_suite("thumb", rng, args.functions, thumb=True))
    if "asm" in wanted:
        suites.append(asm_suite("asm", ROOT / "tests/asm/control.s"))
    ok = True
    for suite in suites:
        ok &= check(suite, make_cases(suite, rng, args.cases), flags)
    if "overlay" in wanted:
        ok &= check_overlays(rng, 4 * args.cases, flags)
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
