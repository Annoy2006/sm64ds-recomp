// ARM9 I/O registers (GBATEK "DS I/O Map"). Every access becomes a word access with a byte mask; registers
// without behaviour of their own (2D engine settings, POWCNT1, ...) are kept as written.

#include "io.hpp"

#include <array>

#include "card.hpp"
#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "pxi.hpp"

namespace ds::io {

namespace {

constexpr uint32_t kRawSize = 0x2000;
std::array<uint8_t, kRawSize> raw{};

uint32_t raw_read(uint32_t off) {
    return uint32_t{raw[off]} | (uint32_t{raw[off + 1]} << 8) | (uint32_t{raw[off + 2]} << 16) |
           (uint32_t{raw[off + 3]} << 24);
}

void raw_write(uint32_t off, uint32_t value, uint32_t mask) {
    for (int i = 0; i < 4; ++i)
        if (mask & (0xFFu << (8 * i))) raw[off + i] = static_cast<uint8_t>(value >> (8 * i));
}

// Registers kept as written without a log message.
bool plain(uint32_t off) {
    return off < 0x070 || (off >= 0x1000 && off < 0x1070) || off == 0x204 || off == 0x300 || off == 0x304 ||
           (off >= 0x320 && off < 0x700);
}

uint64_t merge64(uint64_t old, bool high, uint32_t value, uint32_t mask) {
    const int shift = high ? 32 : 0;
    const uint64_t m = uint64_t{mask} << shift;
    return (old & ~m) | ((uint64_t{value} << shift) & m);
}

uint32_t merge(uint32_t old, uint32_t value, uint32_t mask) { return (old & ~mask) | (value & mask); }

uint32_t read_word(recomp::Cpu& cpu, uint32_t addr) {
    const uint32_t off = addr - 0x04000000;
    if (off >= 0x0B0 && off < 0x0E0) {
        const DmaChannel& ch = dma[(off - 0x0B0) / 12];
        switch ((off - 0x0B0) % 12) {
            case 0: return ch.src;
            case 4: return ch.dst;
            default: return ch.control;
        }
    }
    if (off >= 0x0E0 && off < 0x0F0) return dma_fill[(off - 0x0E0) / 4];
    if (off >= 0x1A0 && off < 0x1C0) return card_read_reg(off - 0x1A0);
    if (off >= 0x100 && off < 0x110) {
        timing_read(cpu);
        const int n = static_cast<int>((off - 0x100) / 4);
        return timer_read_counter(n) | (uint32_t{timers[n].control} << 16);
    }
    if (off >= 0x600 && off < 0x6A4) {
        uint32_t v = 0;
        if (gpu3d_read(off, v)) return v;
    }
    switch (off) {
        case 0x004: timing_read(cpu); return display.dispstat | (uint32_t{display.vcount} << 16);
        case 0x130: return keypad.keyinput | (uint32_t{keypad.keycnt} << 16);
        case 0x180: return pxi_read_sync();
        case 0x184: return pxi_read_cnt();
        case 0x188: return 0;  // write-only
        case 0x208: return irq.ime;
        case 0x210: return irq.ie;
        case 0x214: return irq.if_;
        case 0x240: return mem.vramcnt[0] | (mem.vramcnt[1] << 8) | (mem.vramcnt[2] << 16) | (uint32_t{mem.vramcnt[3]} << 24);
        case 0x244: return mem.vramcnt[4] | (mem.vramcnt[5] << 8) | (mem.vramcnt[6] << 16) | (uint32_t{mem.wramcnt} << 24);
        case 0x248: return mem.vramcnt[7] | (mem.vramcnt[8] << 8);
        case 0x280: return math.divcnt;
        case 0x290: return static_cast<uint32_t>(math.numer);
        case 0x294: return static_cast<uint32_t>(static_cast<uint64_t>(math.numer) >> 32);
        case 0x298: return static_cast<uint32_t>(math.denom);
        case 0x29C: return static_cast<uint32_t>(static_cast<uint64_t>(math.denom) >> 32);
        case 0x2A0: return static_cast<uint32_t>(math.quot);
        case 0x2A4: return static_cast<uint32_t>(static_cast<uint64_t>(math.quot) >> 32);
        case 0x2A8: return static_cast<uint32_t>(math.rem);
        case 0x2AC: return static_cast<uint32_t>(static_cast<uint64_t>(math.rem) >> 32);
        case 0x2B0: return math.sqrtcnt;
        case 0x2B4: return math.sqrt_result;
        case 0x2B8: return static_cast<uint32_t>(math.sqrt_param);
        case 0x2BC: return static_cast<uint32_t>(math.sqrt_param >> 32);
        case 0x100000: return pxi_read_recv(cpu);
        case 0x100010: return card_read_data(cpu);
        default: break;
    }
    if (off < kRawSize) {
        if (!plain(off)) log_once("I/O read of an unhandled register", addr);
        return raw_read(off);
    }
    log_once("I/O read outside the register area", addr);
    return 0;
}

void write_word(recomp::Cpu& cpu, uint32_t addr, uint32_t value, uint32_t mask) {
    const uint32_t off = addr - 0x04000000;
    if (off >= 0x0B0 && off < 0x0E0) {
        DmaChannel& ch = dma[(off - 0x0B0) / 12];
        switch ((off - 0x0B0) % 12) {
            case 0: ch.src = merge(ch.src, value, mask) & 0x0FFFFFFF; break;
            case 4: ch.dst = merge(ch.dst, value, mask) & 0x0FFFFFFF; break;
            default: dma_write_control(cpu, static_cast<int>((off - 0x0B0) / 12), merge(ch.control, value, mask)); break;
        }
        return;
    }
    if (off >= 0x0E0 && off < 0x0F0) {
        uint32_t& f = dma_fill[(off - 0x0E0) / 4];
        f = merge(f, value, mask);
        return;
    }
    if (off >= 0x100 && off < 0x110) {
        sync(cpu);
        timer_write(cpu, static_cast<int>((off - 0x100) / 4), static_cast<uint16_t>(value), static_cast<uint16_t>(value >> 16),
                    (mask & 0xFFFF) != 0, (mask & 0xFFFF0000u) != 0);
        return;
    }
    if (off >= 0x400 && off < 0x440) return gpu3d_write_fifo(cpu, value);  // GXFIFO (mirrored)
    if (off >= 0x440 && off < 0x600) return gpu3d_write_port(cpu, static_cast<uint8_t>(off >> 2), value);
    if (off == 0x600) return gpu3d_write_gxstat(cpu, value, mask);
    if (off >= 0x1A0 && off < 0x1C0) return card_write_reg(cpu, off - 0x1A0, value, mask);
    switch (off) {
        case 0x004:
            if (mask & 0xFFFF) display.dispstat = static_cast<uint16_t>((display.dispstat & 0x0007) | (merge(display.dispstat, value, mask) & 0xFFB8));
            return;  // VCOUNT is not written
        case 0x130:
            if (mask & 0xFFFF0000u) keypad.keycnt = static_cast<uint16_t>(merge(uint32_t{keypad.keycnt} << 16, value, mask) >> 16);
            return;
        case 0x180:
            if (mask & 0xFFFF) pxi_write_sync(cpu, static_cast<uint16_t>(merge(pxi_read_sync(), value, mask)));
            return;
        case 0x184:
            // Bits 3 (clear) and 14 (acknowledge) act when written as 1: not taken from the read value.
            if (mask & 0xFFFF) pxi_write_cnt(cpu, static_cast<uint16_t>(merge(pxi_read_cnt() & ~0x4008u, value, mask)));
            return;
        case 0x188: pxi_write_send(cpu, value); return;
        case 0x208:
            if (mask & 0xFF) irq.ime = value & 1;
            check_irq(cpu);
            return;
        case 0x210:
            irq.ie = merge(irq.ie, value, mask);
            check_irq(cpu);
            return;
        case 0x214:  // writing 1 acknowledges
            irq.if_ &= ~(value & mask);
            gpu3d_check_irq(cpu);  // level-triggered: requested again while its condition holds
            return;
        case 0x240:
        case 0x244:
        case 0x248:
            for (int i = 0; i < 4; ++i) {
                if (!(mask & (0xFFu << (8 * i)))) continue;
                const int index = static_cast<int>(off - 0x240) + i;  // 0-3 A-D, 4-6 E-G, 7 WRAMCNT, 8-9 H-I
                const uint8_t byte = static_cast<uint8_t>(value >> (8 * i));
                if (index == 7) set_wramcnt(byte);
                else if (index < 7) set_vramcnt(index, byte);
                else if (index < 10) set_vramcnt(index - 1, byte);
            }
            return;
        case 0x280:
            if (mask & 0xFFFF) math.divcnt = static_cast<uint16_t>((math.divcnt & 0x4000) | (value & 3));
            math_divide();
            return;
        case 0x290: math.numer = static_cast<int64_t>(merge64(math.numer, false, value, mask)); math_divide(); return;
        case 0x294: math.numer = static_cast<int64_t>(merge64(math.numer, true, value, mask)); math_divide(); return;
        case 0x298: math.denom = static_cast<int64_t>(merge64(math.denom, false, value, mask)); math_divide(); return;
        case 0x29C: math.denom = static_cast<int64_t>(merge64(math.denom, true, value, mask)); math_divide(); return;
        case 0x2B0:
            if (mask & 0xFFFF) math.sqrtcnt = value & 1;
            math_sqrt();
            return;
        case 0x2B8: math.sqrt_param = merge64(math.sqrt_param, false, value, mask); math_sqrt(); return;
        case 0x2BC: math.sqrt_param = merge64(math.sqrt_param, true, value, mask); math_sqrt(); return;
        default: break;
    }
    if (off < kRawSize) {
        if (!plain(off)) log_once("I/O write to an unhandled register", addr);
        raw_write(off, value, mask);
        // BG2/BG3 reference points (BGxX, BGxY): the engine reloads its internal copy.
        const uint32_t e = off & 0xFFF;
        if ((off < 0x70 || (off >= 0x1000 && off < 0x1070)) && ((e >= 0x28 && e < 0x30) || (e >= 0x38 && e < 0x40)))
            gpu2d_affine_written(off >= 0x1000 ? 1 : 0, e >= 0x38 ? 3 : 2);
        return;
    }
    log_once("I/O write outside the register area", addr);
}

}  // namespace

void reset() { raw.fill(0); }

uint16_t reg16(uint32_t off) { return off + 1 < kRawSize ? static_cast<uint16_t>(raw[off] | (raw[off + 1] << 8)) : 0; }
uint32_t reg32(uint32_t off) { return off + 3 < kRawSize ? raw_read(off) : 0; }
void set_reg32(uint32_t off, uint32_t value) {
    if (off + 3 < kRawSize) raw_write(off, value, 0xFFFFFFFFu);
}

uint8_t read8(recomp::Cpu& cpu, uint32_t addr) { return static_cast<uint8_t>(read_word(cpu, addr & ~3u) >> ((addr & 3) * 8)); }
uint16_t read16(recomp::Cpu& cpu, uint32_t addr) { return static_cast<uint16_t>(read_word(cpu, addr & ~3u) >> ((addr & 2) * 8)); }
uint32_t read32(recomp::Cpu& cpu, uint32_t addr) { return read_word(cpu, addr); }
void write8(recomp::Cpu& cpu, uint32_t addr, uint8_t value) {
    const unsigned shift = (addr & 3) * 8;
    write_word(cpu, addr & ~3u, uint32_t{value} << shift, 0xFFu << shift);
}
void write16(recomp::Cpu& cpu, uint32_t addr, uint16_t value) {
    const unsigned shift = (addr & 2) * 8;
    write_word(cpu, addr & ~3u, uint32_t{value} << shift, 0xFFFFu << shift);
}
void write32(recomp::Cpu& cpu, uint32_t addr, uint32_t value) { write_word(cpu, addr, value, 0xFFFFFFFFu); }

}  // namespace ds::io
