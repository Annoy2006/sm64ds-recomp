// Test runtime for the differential tests: a flat memory, the runtime functions recompiled code needs,
// and a loop that runs test cases read from stdin.
//
//   harness CODE.bin < cases
//
// Each input line:  <function addr|thumb> <r0..r14> <flags nzcvq> <memory seed>    (hex)
// Each output line: <r0..r14> <flags nzcvq> <crc32 of data + stack>                (hex)
// Memory layout and fill pattern must match tests/difftest.py.

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "recomp/ops.hpp"

extern const recomp::FunctionEntry recomp_table_test[];
extern const size_t recomp_table_test_size;

namespace {

constexpr uint32_t kRamBase = 0x02000000, kRamSize = 0x00400000;
constexpr uint32_t kDataBase = 0x02100000, kDataSize = 0x00040000;
constexpr uint32_t kStackBase = 0x02200000, kStackSize = 0x00004000;

std::vector<uint8_t> ram(kRamSize);
uint32_t current_function = 0;

[[noreturn]] void fail(const char* what, uint32_t a) {
    std::printf("ERROR %s %08x in function %08x\n", what, a, current_function);
    std::fflush(stdout);
    std::exit(3);
}

uint8_t* at(uint32_t a, uint32_t len) {
    if (a < kRamBase || uint64_t{a} + len > uint64_t{kRamBase} + kRamSize) fail("access", a);
    return &ram[a - kRamBase];
}

uint32_t fill_word(uint32_t i, uint32_t seed) {
    uint32_t x = i * 0x9E3779B1u + seed * 0x85EBCA77u;
    x ^= x >> 15;
    x *= 0x2C1B3C6Du;
    x ^= x >> 12;
    return x;
}

uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc) {
    static std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < n; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

recomp::GameFunction lookup(uint32_t target) {
    const uint32_t a = target & ~1u;
    const recomp::FunctionEntry* end = recomp_table_test + recomp_table_test_size;
    const recomp::FunctionEntry* it =
        std::lower_bound(recomp_table_test, end, a, [](const recomp::FunctionEntry& e, uint32_t v) { return e.addr < v; });
    return it != end && it->addr == a ? it->fn : nullptr;
}

}  // namespace

namespace recomp {

uint8_t read8(Cpu&, uint32_t a) { return *at(a, 1); }
uint16_t read16(Cpu&, uint32_t a) {
    uint16_t v;
    std::memcpy(&v, at(a & ~1u, 2), 2);
    return v;
}
uint32_t read32(Cpu&, uint32_t a) {
    uint32_t v;
    std::memcpy(&v, at(a & ~3u, 4), 4);
    return v;
}
void write8(Cpu&, uint32_t a, uint8_t v) { *at(a, 1) = v; }
void write16(Cpu&, uint32_t a, uint16_t v) { std::memcpy(at(a & ~1u, 2), &v, 2); }
void write32(Cpu&, uint32_t a, uint32_t v) { std::memcpy(at(a & ~3u, 4), &v, 4); }

void call(Cpu& cpu, uint32_t target) {
    GameFunction f = lookup(target);
    if (!f) fail("call", target);
    f(cpu);
}
void jump(Cpu& cpu, uint32_t target) { call(cpu, target); }
void exception_return(Cpu&, uint32_t target) { fail("exception_return", target); }
void poll(Cpu&) {}
void swi(Cpu& cpu, uint32_t number) { cpu.r[0] += number; }  // test convention, mirrored in difftest.py
void undefined(Cpu&, uint32_t addr, uint32_t) { fail("undefined", addr); }

uint32_t read_cpsr(Cpu& cpu) {
    return (cpu.n << 31) | (cpu.z << 30) | (cpu.c << 29) | (cpu.v << 28) | (cpu.q << 27) | cpu.cpsr_ctrl;
}
void write_cpsr(Cpu& cpu, uint32_t value, uint32_t mask) {
    if (mask & 0xFF000000u) {
        cpu.n = value >> 31;
        cpu.z = (value >> 30) & 1;
        cpu.c = (value >> 29) & 1;
        cpu.v = (value >> 28) & 1;
        cpu.q = (value >> 27) & 1;
    }
}
uint32_t read_spsr(Cpu& cpu) { return cpu.spsr; }
void write_spsr(Cpu& cpu, uint32_t value, uint32_t mask) { cpu.spsr = (cpu.spsr & ~mask) | (value & mask); }
uint32_t cp15_read(Cpu&, uint32_t, uint32_t crn, uint32_t, uint32_t) { fail("cp15_read", crn); }
void cp15_write(Cpu&, uint32_t, uint32_t crn, uint32_t, uint32_t, uint32_t) { fail("cp15_write", crn); }

}  // namespace recomp

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: harness CODE.bin < cases\n");
        return 2;
    }
    FILE* code = std::fopen(argv[1], "rb");
    if (!code) {
        std::perror(argv[1]);
        return 2;
    }
    const size_t code_size = std::fread(ram.data(), 1, kDataBase - kRamBase, code);
    std::fclose(code);
    (void)code_size;

    char line[512];
    while (std::fgets(line, sizeof line, stdin)) {
        uint32_t v[18];
        int n = 0;
        for (char* p = std::strtok(line, " \n"); p && n < 18; p = std::strtok(nullptr, " \n"))
            v[n++] = static_cast<uint32_t>(std::strtoul(p, nullptr, 16));
        if (n != 18) continue;

        current_function = v[0];
        recomp::Cpu cpu;
        for (int i = 0; i < 15; ++i) cpu.r[i] = v[1 + i];
        const uint32_t flags = v[16];
        cpu.n = (flags >> 4) & 1;
        cpu.z = (flags >> 3) & 1;
        cpu.c = (flags >> 2) & 1;
        cpu.v = (flags >> 1) & 1;
        cpu.q = flags & 1;
        for (uint32_t i = 0; i < kDataSize / 4; ++i) {
            const uint32_t w = fill_word(i, v[17]);
            std::memcpy(&ram[kDataBase - kRamBase + 4 * i], &w, 4);
        }
        std::memset(&ram[kStackBase - kRamBase], 0, kStackSize);

        recomp::GameFunction f = lookup(v[0]);
        if (!f) fail("no function", v[0]);
        f(cpu);

        uint32_t crc = crc32(&ram[kDataBase - kRamBase], kDataSize, 0);
        crc = crc32(&ram[kStackBase - kRamBase], kStackSize, crc);
        for (int i = 0; i < 15; ++i) std::printf("%08x ", cpu.r[i]);
        std::printf("%02x %08x\n", (cpu.n << 4) | (cpu.z << 3) | (cpu.c << 2) | (cpu.v << 1) | cpu.q, crc);
    }
    return 0;
}
