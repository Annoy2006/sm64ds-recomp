// BIOS functions (SWI): waits, memory, math, CRC16, unpacking and decompression. The LZ77 data comes from
// ndspy's compressor (independent of this code); Huffman and RLE streams are built by hand.

#include <cstring>
#include <string>
#include <vector>

#include "fixtures.hpp"
#include "hw.hpp"
#include "memory.hpp"
#include "recomp/ops.hpp"
#include "test.hpp"

using namespace recomp;
using namespace fixtures;

namespace {

void put(Cpu& cpu, uint32_t addr, const std::vector<uint8_t>& bytes) {
    for (size_t i = 0; i < bytes.size(); ++i) write8(cpu, addr + static_cast<uint32_t>(i), bytes[i]);
}
std::vector<uint8_t> get(Cpu& cpu, uint32_t addr, size_t n) {
    std::vector<uint8_t> v(n);
    for (size_t i = 0; i < n; ++i) v[i] = read8(cpu, addr + static_cast<uint32_t>(i));
    return v;
}
std::vector<uint8_t> bytes(const std::string& s) { return {s.begin(), s.end()}; }

// ndspy.lz10.compress of: (i*7 ^ i>>3) & 0xFF for i < 300, "ABC"*60, 40 zero bytes (520 bytes).
const std::vector<uint8_t> kLzData = {
    0x10, 0x08, 0x02, 0x00, 0x00, 0x00, 0x07, 0x0e, 0x15, 0x1c, 0x23, 0x2a, 0x31, 0x00, 0x39, 0x3e, 0x47, 0x4c, 0x55, 0x5a, 0x63, 0x68, 0x00, 0x72,
    0x75, 0x7c, 0x87, 0x8e, 0x91, 0x98, 0xa3, 0x00, 0xab, 0xac, 0xb5, 0xbe, 0xc7, 0xc8, 0xd1, 0xda, 0x04, 0xe4, 0xe3, 0xea, 0xf1, 0xf8, 0x00, 0x23,
    0x1d, 0x1a, 0x10, 0x23, 0x28, 0x31, 0x00, 0x23, 0x56, 0x51, 0x58, 0x63, 0x41, 0x6a, 0x00, 0x23, 0x8f, 0x88, 0x91, 0x9a, 0xa3, 0x00, 0x23, 0x00,
    0xc8, 0xcf, 0xc6, 0xdd, 0xd4, 0xeb, 0xe2, 0xf9, 0x00, 0xf1, 0xf6, 0x0f, 0x04, 0x1d, 0x12, 0x2b, 0x20, 0x00, 0x3a, 0x3d, 0x34, 0x4f, 0x46, 0x59,
    0x50, 0x6b, 0x00, 0x63, 0x64, 0x7d, 0x76, 0x8f, 0x80, 0x99, 0x92, 0x04, 0xac, 0xab, 0xa2, 0xb9, 0xb0, 0x00, 0x23, 0xd5, 0xd2, 0x10, 0xeb, 0xe0,
    0xf9, 0x00, 0x23, 0x1e, 0x19, 0x10, 0x2b, 0x41, 0x22, 0x00, 0x23, 0x47, 0x40, 0x59, 0x52, 0x6b, 0x00, 0x23, 0x00, 0x90, 0x97, 0x9e, 0x85, 0x8c,
    0xb3, 0xba, 0xa1, 0x00, 0xa9, 0xae, 0xd7, 0xdc, 0xc5, 0xca, 0xf3, 0xf8, 0x00, 0xe2, 0xe5, 0xec, 0x17, 0x1e, 0x01, 0x08, 0x33, 0x00, 0x3b, 0x3c,
    0x25, 0x2e, 0x57, 0x58, 0x41, 0x4a, 0x04, 0x74, 0x73, 0x7a, 0x61, 0x68, 0x00, 0x23, 0x8d, 0x8a, 0x10, 0xb3, 0xb8, 0xa1, 0x00, 0x23, 0xc6, 0xc1,
    0xc8, 0xf3, 0x41, 0xfa, 0x00, 0x23, 0x1f, 0x18, 0x01, 0x0a, 0x33, 0x00, 0x23, 0x00, 0x58, 0x5f, 0x56, 0x4d, 0x44, 0x7b, 0x72, 0x69, 0x00, 0x61,
    0x66, 0x9f, 0x94, 0x8d, 0x82, 0xbb, 0xb0, 0x00, 0xaa, 0xad, 0xa4, 0xdf, 0xd6, 0xc9, 0xc0, 0xfb, 0x00, 0xf3, 0xf4, 0xed, 0xe6, 0x1f, 0x10, 0x09,
    0x02, 0x04, 0x3c, 0x3b, 0x32, 0x29, 0x20, 0x00, 0x23, 0x45, 0x42, 0x10, 0x7b, 0x70, 0x69, 0x00, 0x23, 0x8e, 0x89, 0x80, 0xbb, 0x41, 0xb2, 0x00,
    0x23, 0xd7, 0xd0, 0xc9, 0xc2, 0xfb, 0x00, 0x23, 0x00, 0x20, 0x27, 0x2e, 0x35, 0x3c, 0x03, 0x0a, 0x11, 0x00, 0x19, 0x1e, 0x67, 0x6c, 0x75, 0x7a,
    0x43, 0x48, 0x00, 0x52, 0x55, 0x5c, 0xa7, 0xae, 0xb1, 0xb8, 0x83, 0x00, 0x8b, 0x8c, 0x95, 0x9e, 0xe7, 0xe8, 0xf1, 0xfa, 0x04, 0xc4, 0xc3, 0xca,
    0xd1, 0xd8, 0x00, 0x23, 0x3d, 0x3a, 0x07, 0x03, 0x08, 0x41, 0x42, 0x43, 0x00, 0x02, 0x30, 0x05, 0x90, 0x0b, 0xff, 0xf0, 0x17, 0xf0, 0x29, 0xf0,
    0x3b, 0xf0, 0x4d, 0xf0, 0x5f, 0xf0, 0x71, 0xf0, 0x83, 0xf0, 0x95, 0x8f, 0x90, 0xa7, 0x00, 0x00, 0x00, 0x00, 0x02, 0x30, 0x05, 0x90, 0x0b, 0xd0,
    0x17,
};
std::vector<uint8_t> lz_plain() {
    std::vector<uint8_t> v;
    for (int i = 0; i < 300; ++i) v.push_back(static_cast<uint8_t>((i * 7 ^ (i >> 3)) & 0xFF));
    for (int i = 0; i < 60; ++i) v.insert(v.end(), {'A', 'B', 'C'});
    v.resize(v.size() + 40, 0);
    return v;
}

// Callbacks of SWI 12h/13h/15h, reading the compressed data from main RAM as a game's file reader would.
uint32_t callback_calls = 0;
void cb_open(Cpu& cpu) {  // r0 = source, r1 = dest, r2 = param; returns the header word
    ++callback_calls;
    cpu.r[0] = read32(cpu, cpu.r[0] + cpu.r[2]);  // param: offset of the data
}
uint32_t g_param = 0;
void cb_get8(Cpu& cpu) { ++callback_calls; cpu.r[0] = read8(cpu, cpu.r[0] + g_param); }
void cb_get32(Cpu& cpu) { ++callback_calls; cpu.r[0] = read32(cpu, cpu.r[0] + g_param); }
void cb_close(Cpu& cpu) { cpu.r[0] = 0; }
constexpr uint32_t kOpen = 0x02002000, kGet8 = 0x02002010, kGet32 = 0x02002020, kClose = 0x02002030;
constexpr uint32_t kCallbacks = 0x02003000;

Cpu with_callbacks() {
    Cpu cpu = fresh();
    register_functions({{kOpen, cb_open, 0, 0}, {kGet8, cb_get8, 0, 0}, {kGet32, cb_get32, 0, 0}, {kClose, cb_close, 0, 0}});
    write32(cpu, kCallbacks + 0, kOpen);
    write32(cpu, kCallbacks + 4, kClose);
    write32(cpu, kCallbacks + 8, kGet8);
    write32(cpu, kCallbacks + 16, kGet32);
    callback_calls = 0;
    return cpu;
}

}  // namespace

TEST(bios_lz77_wram_and_callback) {
    Cpu cpu = fresh();
    const std::vector<uint8_t> plain = lz_plain();
    put(cpu, 0x02080000, kLzData);
    cpu.r[0] = 0x02080000;
    cpu.r[1] = 0x02090000;
    swi(cpu, 0x11);
    CHECK(get(cpu, 0x02090000, plain.size()) == plain);

    // 16-bit writes into VRAM through the callbacks (the data sits 0x100 bytes after the "source").
    cpu = with_callbacks();
    put(cpu, 0x02080100, kLzData);
    write8(cpu, 0x04000240, 0x80);  // bank A: LCDC
    g_param = 0x100;
    cpu.r[0] = 0x02080000;
    cpu.r[1] = 0x06800000;
    cpu.r[2] = 0x100;
    cpu.r[3] = kCallbacks;
    cpu.r[12] = 0x1212;
    cpu.r[14] = 0x0200AAAA;
    swi(cpu, 0x12);
    CHECK_EQ(cpu.r[0], plain.size());
    CHECK(get(cpu, 0x06800000, plain.size()) == plain);
    CHECK(callback_calls > 100);
    CHECK_EQ(cpu.r[12], 0x1212u);  // kept across the callbacks
    CHECK_EQ(cpu.r[14], 0x0200AAAAu);
}

TEST(bios_rle_huffman_diff) {
    Cpu cpu = fresh();
    // RLE: 0x82 'A' = 5 x 'A'; 0x02 = 3 literal bytes.
    put(cpu, 0x02080000, {0x30, 8, 0, 0, 0x82, 'A', 0x02, 'x', 'y', 'z'});
    cpu.r[0] = 0x02080000;
    cpu.r[1] = 0x02090000;
    swi(cpu, 0x14);
    CHECK(get(cpu, 0x02090000, 8) == bytes("AAAAAxyz"));

    // Huffman, 8-bit symbols: a = 0, b = 10, c = 11. Tree (size byte 3 = 8 bytes): [3] root 0x80
    // (node0 'a' is a leaf, children at 2/3), 'a', node 0xC0 (children at 4/5, both leaves), 'b', 'c', pad.
    // "abcab" = 0 10 11 0 10 -> 0x5A000000.
    cpu = with_callbacks();
    g_param = 0;
    put(cpu, 0x02080000, {0x28, 5, 0, 0, 3, 0x80, 'a', 0xC0, 'b', 'c', 0, 0, 0x00, 0x00, 0x00, 0x5A});
    cpu.r[0] = 0x02080000;
    cpu.r[1] = 0x020A0000;
    cpu.r[2] = 0;
    cpu.r[3] = kCallbacks;
    swi(cpu, 0x13);
    CHECK_EQ(cpu.r[0], 5u);
    CHECK(get(cpu, 0x020A0000, 5) == bytes("abcab"));

    // Diff8: deltas 1, 1, 2, 0xFF -> 1, 2, 4, 3.
    put(cpu, 0x02080000, {0x81, 4, 0, 0, 1, 1, 2, 0xFF});
    cpu.r[0] = 0x02080000;
    cpu.r[1] = 0x020B0000;
    swi(cpu, 0x16);
    CHECK((get(cpu, 0x020B0000, 4) == std::vector<uint8_t>{1, 2, 4, 3}));

    // Sources below main RAM are refused (a game's semihosting "swi 0x123456" lands on SWI 12h with junk).
    cpu.r[0] = 0x00000100;
    cpu.r[1] = 0x020C0000;
    swi(cpu, 0x11);
    CHECK_EQ(read32(cpu, 0x020C0000), 0u);
}

TEST(bios_memory_math_crc) {
    Cpu cpu = fresh();
    for (uint32_t i = 0; i < 16; ++i) write32(cpu, 0x02080000 + 4 * i, 0x1000 + i);
    cpu.r[0] = 0x02080000; cpu.r[1] = 0x02090000; cpu.r[2] = (1u << 26) | 5;  // CpuSet 32-bit, 5 words
    swi(cpu, 0x0B);
    CHECK_EQ(read32(cpu, 0x02090010), 0x1004u);
    CHECK_EQ(read32(cpu, 0x02090014), 0u);
    cpu.r[0] = 0x02080000; cpu.r[1] = 0x020A0000; cpu.r[2] = (1u << 24) | 3;  // CpuSet 16-bit fill
    swi(cpu, 0x0B);
    CHECK_EQ(read32(cpu, 0x020A0000), 0x10001000u);
    CHECK_EQ(read16(cpu, 0x020A0004), 0x1000u);
    CHECK_EQ(read16(cpu, 0x020A0006), 0u);
    cpu.r[0] = 0x02080000; cpu.r[1] = 0x020B0000; cpu.r[2] = 3;  // CpuFastSet: rounds up to 8 words
    swi(cpu, 0x0C);
    CHECK_EQ(read32(cpu, 0x020B001C), 0x1007u);
    CHECK_EQ(read32(cpu, 0x020B0020), 0u);

    cpu.r[0] = static_cast<uint32_t>(-7); cpu.r[1] = 2;
    swi(cpu, 0x09);
    CHECK_EQ(cpu.r[0], static_cast<uint32_t>(-3));
    CHECK_EQ(cpu.r[1], static_cast<uint32_t>(-1));
    CHECK_EQ(cpu.r[3], 3u);
    cpu.r[0] = 0xFFFFFFFF;
    swi(cpu, 0x0D);
    CHECK_EQ(cpu.r[0], 0xFFFFu);

    put(cpu, 0x02080000, bytes("123456789"));
    cpu.r[0] = 0xFFFF; cpu.r[1] = 0x02080000; cpu.r[2] = 9;
    swi(cpu, 0x0E);
    CHECK_EQ(cpu.r[0], 0x4B37u);  // CRC-16/MODBUS check value

    // BitUnPack: 1 bpp -> 4 bpp, offset 2 added to non-zero values only.
    put(cpu, 0x02080000, {0xA5});
    put(cpu, 0x02081000, {1, 0, 1, 4, 2, 0, 0, 0});
    cpu.r[0] = 0x02080000; cpu.r[1] = 0x020C0000; cpu.r[2] = 0x02081000;
    swi(cpu, 0x10);
    CHECK_EQ(read32(cpu, 0x020C0000), 0x30300303u);  // bits of 0xA5 LSB first: 1 0 1 0 0 1 0 1 -> nibbles 3 0 3 0 0 3 0 3 from the low end
}

TEST(bios_intr_wait) {
    Cpu cpu = with_irq_handler();
    write32(cpu, 0x04000210, ds::kIrqVBlank | ds::kIrqTimer0);
    write16(cpu, 0x04000004, 0x0008);
    write32(cpu, 0x04000208, 0);  // IntrWait sets IME itself
    cpu.cpsr_ctrl = 0x9F;         // and takes interrupts although CPSR.I is set
    swi(cpu, 0x05);               // VBlankIntrWait
    CHECK_EQ(read16(cpu, 0x04000006), 192u);
    CHECK_EQ(handler_log.calls, 1);
    CHECK_EQ(read32(cpu, 0x04000208), 1u);
    CHECK_EQ(cpu.cpsr_ctrl, 0x9Fu);
    CHECK_EQ(read32(cpu, kDtcm + 0x3FF8), 0u);  // the waited-for flag is consumed
    // IntrWait(0, timer): a timer interrupt first, VBlank does not end it.
    write16(cpu, 0x04000100, 0x0000);
    write16(cpu, 0x04000102, 0x00C3);  // 65536 * 1024 cycles: two seconds
    cpu.r[0] = 1;
    cpu.r[1] = ds::kIrqTimer0;
    swi(cpu, 0x04);
    CHECK(handler_log.calls > 100);  // the VBlanks in between were handled
    CHECK_EQ(read32(cpu, kDtcm + 0x3FF8) & ds::kIrqTimer0, 0u);
}
