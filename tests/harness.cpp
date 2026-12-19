// Test runtime for the differential tests: a flat memory, the runtime functions recompiled code needs
// (the dispatcher comes from runtime/src/dispatch.cpp), and a loop that runs test cases read from stdin.
//
//   harness SETUP < cases
//
// SETUP lines:      load <addr> <file>           loaded once at start
//                   variant <k> <addr> <file>    loaded before every case that selects variant k
// Each input line:  <function addr|thumb> <r0..r14> <flags nzcvq> <memory seed> [<variant>]    (hex)
// Each output line: <r0..r14> <flags nzcvq> <crc32 of data + stack>                          (hex)
// Memory layout and fill pattern must match tests/difftest.py.

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#include "recomp/dispatch.hpp"

extern const recomp::ModuleInfo* const recomp_modules[];
extern const size_t recomp_module_count;

namespace {

constexpr uint32_t kRamBase = 0x02000000, kRamSize = 0x00400000;
constexpr uint32_t kItcmBase = 0x01FF8000, kItcmSize = 0x00008000;
constexpr uint32_t kDataBase = 0x02100000, kDataSize = 0x00040000;
constexpr uint32_t kStackBase = 0x02200000, kStackSize = 0x00004000;

std::vector<uint8_t> ram(kRamSize);
std::vector<uint8_t> itcm(kItcmSize);
uint32_t current_function = 0;

[[noreturn]] void fail(const char* what, uint32_t a) {
    std::printf("ERROR %s %08x in function %08x\n", what, a, current_function);
    std::fflush(stdout);
    std::exit(3);
}

uint8_t* at(uint32_t a, uint32_t len) {
    if (a >= kRamBase && uint64_t{a} + len <= uint64_t{kRamBase} + kRamSize) return &ram[a - kRamBase];
    if (a >= kItcmBase && uint64_t{a} + len <= uint64_t{kItcmBase} + kItcmSize) return &itcm[a - kItcmBase];
    fail("access", a);
}

struct Image {
    uint32_t addr;
    std::vector<uint8_t> bytes;
};

Image read_image(uint32_t addr, const char* path) {
    FILE* f = std::fopen(path, "rb");
    if (!f) {
        std::perror(path);
        std::exit(2);
    }
    Image img{addr, {}};
    uint8_t buf[4096];
    for (size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) img.bytes.insert(img.bytes.end(), buf, buf + n);
    std::fclose(f);
    return img;
}

void place(const Image& img) {
    if (!img.bytes.empty()) std::memcpy(at(img.addr, static_cast<uint32_t>(img.bytes.size())), img.bytes.data(), img.bytes.size());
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

[[noreturn]] void dispatch_failed(recomp::Cpu&, uint32_t target) { fail("call", target); }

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
        std::fprintf(stderr, "usage: harness SETUP < cases\n");
        return 2;
    }
    FILE* setup = std::fopen(argv[1], "r");
    if (!setup) {
        std::perror(argv[1]);
        return 2;
    }
    std::map<uint32_t, Image> variants;
    char line[1024];
    while (std::fgets(line, sizeof line, setup)) {
        char kind[16], path[900];
        unsigned k = 0, addr = 0;
        if (std::sscanf(line, "load %x %899s", &addr, path) == 2) place(read_image(addr, path));
        else if (std::sscanf(line, "variant %x %x %899s", &k, &addr, path) == 3) variants[k] = read_image(addr, path);
        else if (std::sscanf(line, "%15s", kind) == 1) {
            std::fprintf(stderr, "bad setup line: %s", line);
            return 2;
        }
    }
    std::fclose(setup);

    recomp::register_modules(recomp_modules, recomp_module_count);
    recomp::set_dispatch_failed(dispatch_failed);

    while (std::fgets(line, sizeof line, stdin)) {
        uint32_t v[19];
        int n = 0;
        for (char* p = std::strtok(line, " \n"); p && n < 19; p = std::strtok(nullptr, " \n"))
            v[n++] = static_cast<uint32_t>(std::strtoul(p, nullptr, 16));
        if (n != 18 && n != 19) continue;
        if (n == 19) {
            auto it = variants.find(v[18]);
            if (it == variants.end()) fail("no variant", v[18]);
            place(it->second);
        }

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

        recomp::GameFunction f = recomp::find_function(cpu, v[0]);
        if (!f) fail("no function", v[0]);
        f(cpu);

        uint32_t crc = crc32(&ram[kDataBase - kRamBase], kDataSize, 0);
        crc = crc32(&ram[kStackBase - kRamBase], kStackSize, crc);
        for (int i = 0; i < 15; ++i) std::printf("%08x ", cpu.r[i]);
        std::printf("%02x %08x\n", (cpu.n << 4) | (cpu.z << 3) | (cpu.c << 2) | (cpu.v << 1) | cpu.q, crc);
    }
    return 0;
}
