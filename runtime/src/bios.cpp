// High-level emulation of the ARM9 BIOS functions (SWI), GBATEK "BIOS Functions". Waits take interrupts as
// the BIOS does; decompression follows the DS formats; the callback variants call the game's functions.

#include <initializer_list>
#include <vector>

#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "runtime.hpp"
#include "recomp/dispatch.hpp"

namespace ds {

namespace {

using recomp::Cpu;

uint32_t check_flags_addr() { return dtcm_base() + 0x3FF8; }  // BIOS IRQ check flags (the SDK's handler sets them)

// Halts with interrupts enabled in CPSR, as the BIOS does inside its waits.
void wait_once(Cpu& cpu) {
    const uint32_t saved = cpu.cpsr_ctrl;
    cpu.cpsr_ctrl &= ~0x80u;
    halt(cpu);
    cpu.cpsr_ctrl = (cpu.cpsr_ctrl & ~0x80u) | (saved & 0x80u);
}

void intr_wait(Cpu& cpu, uint32_t discard, uint32_t mask) {
    irq.ime = 1;
    const uint32_t flags_addr = check_flags_addr();
    if (discard) recomp::write32(cpu, flags_addr, recomp::read32(cpu, flags_addr) & ~mask);
    for (;;) {
        const uint32_t flags = recomp::read32(cpu, flags_addr);
        if (flags & mask) {
            recomp::write32(cpu, flags_addr, flags & ~mask);
            return;
        }
        wait_once(cpu);
    }
}

void cpu_set(Cpu& cpu, uint32_t src, uint32_t dst, uint32_t control, bool fast) {
    const bool fill = control & (1u << 24);
    const bool word = fast || (control & (1u << 26));
    uint32_t count = control & 0x1FFFFF;
    if (fast) count = (count + 7) & ~7u;
    if (word) {
        src &= ~3u;
        dst &= ~3u;
        const uint32_t value = recomp::read32(cpu, src);
        for (uint32_t i = 0; i < count; ++i) recomp::write32(cpu, dst + 4 * i, fill ? value : recomp::read32(cpu, src + 4 * i));
    } else {
        src &= ~1u;
        dst &= ~1u;
        const uint16_t value = recomp::read16(cpu, src);
        for (uint32_t i = 0; i < count; ++i) recomp::write16(cpu, dst + 2 * i, fill ? value : recomp::read16(cpu, src + 2 * i));
    }
}

uint16_t crc16(Cpu& cpu, uint16_t crc, uint32_t addr, uint32_t length) {
    for (uint32_t i = 0; i < length; ++i) {
        crc ^= recomp::read8(cpu, addr + i);
        for (int k = 0; k < 8; ++k) crc = (crc & 1) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001) : static_cast<uint16_t>(crc >> 1);
    }
    return crc;
}

void bit_unpack(Cpu& cpu, uint32_t src, uint32_t dst, uint32_t info) {
    const uint32_t length = recomp::read16(cpu, info);
    const uint32_t src_width = recomp::read8(cpu, info + 2), dst_width = recomp::read8(cpu, info + 3);
    const uint32_t offset_word = recomp::read32(cpu, info + 4);
    const uint32_t offset = offset_word & 0x7FFFFFFF;
    const bool zero_too = offset_word >> 31;
    uint32_t out = 0, out_bits = 0;
    for (uint32_t i = 0; i < length; ++i) {
        const uint32_t byte = recomp::read8(cpu, src + i);
        for (uint32_t bit = 0; bit < 8; bit += src_width) {
            uint32_t v = (byte >> bit) & ((1u << src_width) - 1);
            if (v != 0 || zero_too) v += offset;
            out |= (dst_width == 32 ? v : v & ((1u << dst_width) - 1)) << out_bits;
            out_bits += dst_width;
            if (out_bits >= 32) {
                recomp::write32(cpu, dst, out);
                dst += 4;
                out = 0;
                out_bits = 0;
            }
        }
    }
}

// Source of compressed data: memory, or the game's callbacks (SWI 12h, 13h, 15h).
class Source {
public:
    Source(Cpu& cpu, uint32_t addr) : cpu_(cpu), addr_(addr) {}
    Source(Cpu& cpu, uint32_t addr, uint32_t callbacks) : cpu_(cpu), addr_(addr), callbacks_(callbacks) {}

    // First word (header); negative from the open callback means abort.
    bool open(uint32_t dst, uint32_t param, uint32_t& header) {
        if (!callbacks_) {
            header = recomp::read32(cpu_, addr_);
            addr_ += 4;
            return true;
        }
        header = call(recomp::read32(cpu_, callbacks_ + 0), {addr_, dst, param});
        addr_ += 4;
        return static_cast<int32_t>(header) >= 0;
    }
    uint8_t byte() {
        const uint8_t v = callbacks_ ? static_cast<uint8_t>(call(recomp::read32(cpu_, callbacks_ + 8), {addr_}))
                                     : recomp::read8(cpu_, addr_);
        ++addr_;
        return v;
    }
    uint32_t word() {
        uint32_t v;
        if (callbacks_) v = call(recomp::read32(cpu_, callbacks_ + 16), {addr_});
        else v = recomp::read32(cpu_, addr_);
        addr_ += 4;
        return v;
    }
    // Close callback result, or `length`.
    uint32_t close(uint32_t length) {
        if (!callbacks_) return length;
        const uint32_t fn = recomp::read32(cpu_, callbacks_ + 4);
        if (!fn) return length;
        const uint32_t r = call(fn, {});
        return static_cast<int32_t>(r) < 0 ? r : length;
    }

private:
    uint32_t call(uint32_t fn, std::initializer_list<uint32_t> args) {
        uint32_t i = 0;
        for (uint32_t a : args) cpu_.r[i++] = a;
        cpu_.r[14] = 0xFFFF0B00u;  // returns into the BIOS
        recomp::call(cpu_, fn);
        return cpu_.r[0];
    }

    Cpu& cpu_;
    uint32_t addr_;
    uint32_t callbacks_ = 0;
};

// Writes the decompressed bytes 8, 16 or 32 bits at a time (VRAM takes no byte writes).
void write_out(Cpu& cpu, uint32_t dst, const std::vector<uint8_t>& data, int unit) {
    for (size_t i = 0; i + unit <= data.size(); i += unit) {
        if (unit == 1) recomp::write8(cpu, dst + static_cast<uint32_t>(i), data[i]);
        else if (unit == 2) recomp::write16(cpu, dst + static_cast<uint32_t>(i), static_cast<uint16_t>(data[i] | (data[i + 1] << 8)));
        else
            recomp::write32(cpu, dst + static_cast<uint32_t>(i),
                            data[i] | (data[i + 1] << 8) | (data[i + 2] << 16) | (uint32_t{data[i + 3]} << 24));
    }
    if (const size_t rest = data.size() % unit; rest && unit > 1) {  // a last partial unit is padded
        std::vector<uint8_t> last(data.end() - static_cast<long>(rest), data.end());
        last.resize(unit, 0);
        write_out(cpu, dst + static_cast<uint32_t>(data.size() - rest), last, unit);
    }
}

std::vector<uint8_t> lz77(Source& src, uint32_t size) {
    std::vector<uint8_t> out;
    out.reserve(size);
    while (out.size() < size) {
        const uint8_t flags = src.byte();
        for (int bit = 7; bit >= 0 && out.size() < size; --bit) {
            if (!(flags & (1 << bit))) {
                out.push_back(src.byte());
                continue;
            }
            const uint8_t b0 = src.byte(), b1 = src.byte();
            const uint32_t len = (b0 >> 4) + 3, disp = (((b0 & 0xF) << 8) | b1) + 1;
            for (uint32_t k = 0; k < len && out.size() < size; ++k)
                out.push_back(disp <= out.size() ? out[out.size() - disp] : 0);
        }
    }
    return out;
}

std::vector<uint8_t> rle(Source& src, uint32_t size) {
    std::vector<uint8_t> out;
    out.reserve(size);
    while (out.size() < size) {
        const uint8_t flag = src.byte();
        if (flag & 0x80) {
            const uint8_t v = src.byte();
            for (uint32_t k = 0; k < uint32_t{(flag & 0x7Fu)} + 3 && out.size() < size; ++k) out.push_back(v);
        } else {
            for (uint32_t k = 0; k < uint32_t{flag} + 1 && out.size() < size; ++k) out.push_back(src.byte());
        }
    }
    return out;
}

// Huffman: tree after the header (size byte, then nodes), then the bit stream in 32-bit units, MSB first.
std::vector<uint8_t> huffman(Cpu& cpu, Source& src, uint32_t header, uint32_t src_addr) {
    const uint32_t bits = header & 0xF, size = header >> 8;
    // The tree is read from memory (the callbacks deliver it byte by byte too; read it through them).
    const uint32_t tree_size = (uint32_t{src.byte()} + 1) * 2;
    std::vector<uint8_t> tree(tree_size);
    tree[0] = static_cast<uint8_t>(tree_size / 2 - 1);
    for (uint32_t i = 1; i < tree_size; ++i) tree[i] = src.byte();
    (void)cpu;
    (void)src_addr;
    std::vector<uint8_t> out;
    out.reserve(size);
    uint32_t node = 1;  // root at offset 1
    uint32_t acc = 0, acc_bits = 0;
    while (out.size() < size) {
        const uint32_t word = src.word();
        for (int b = 31; b >= 0 && out.size() < size; --b) {
            const uint32_t dir = (word >> b) & 1;
            const uint8_t n = tree[node];
            const uint32_t next = (node & ~1u) + (n & 0x3F) * 2 + 2 + dir;
            const bool leaf = n & (dir ? 0x40 : 0x80);
            if (next >= tree.size()) return out;  // broken data
            if (!leaf) {
                node = next;
                continue;
            }
            acc |= uint32_t{tree[next]} << acc_bits;
            acc_bits += bits;
            node = 1;
            if (acc_bits == 8) {
                out.push_back(static_cast<uint8_t>(acc));
                acc = 0;
                acc_bits = 0;
            }
        }
    }
    return out;
}

// SWI 11h-15h and the Huffman variant. Returns the length (or the callbacks' error code).
uint32_t decompress(Cpu& cpu, uint32_t src_addr, uint32_t dst, uint32_t param, uint32_t callbacks, int unit, int kind) {
    if (src_addr < 0x02000000 && !callbacks) return 0;  // the DS BIOS refuses sources below main RAM
    Source src = callbacks ? Source(cpu, src_addr, callbacks) : Source(cpu, src_addr);
    uint32_t header;
    if (!src.open(dst, param, header)) return header;
    const uint32_t size = header >> 8;
    std::vector<uint8_t> out;
    switch (kind) {
        case 1: out = lz77(src, size); break;
        case 2: out = huffman(cpu, src, header, src_addr); break;
        case 3: out = rle(src, size); break;
        default: return 0;
    }
    write_out(cpu, dst, out, unit);
    return src.close(size);
}

void diff_unfilter(Cpu& cpu, uint32_t src, uint32_t dst, bool sixteen) {
    if (src < 0x02000000) return;
    const uint32_t header = recomp::read32(cpu, src);
    const uint32_t size = header >> 8;
    src += 4;
    if (sixteen) {
        uint16_t acc = 0;
        for (uint32_t i = 0; i + 1 < size + 1 && i < size; i += 2) {
            acc = static_cast<uint16_t>(acc + recomp::read16(cpu, src + i));
            recomp::write16(cpu, dst + i, acc);
        }
    } else {
        uint8_t acc = 0;
        for (uint32_t i = 0; i < size; ++i) {
            acc = static_cast<uint8_t>(acc + recomp::read8(cpu, src + i));
            recomp::write8(cpu, dst + i, acc);
        }
    }
}

}  // namespace

}  // namespace ds

namespace recomp {

void swi(Cpu& cpu, uint32_t number) {
    // The BIOS keeps r4-r11, SP and LR of the caller; callbacks may clobber r12 and LR, so restore them.
    const uint32_t r12 = cpu.r[12], lr = cpu.r[14];
    const uint32_t r0 = cpu.r[0], r1 = cpu.r[1], r2 = cpu.r[2], r3 = cpu.r[3];
    switch (number & 0xFF) {
        case 0x00: throw ds::Fatal("BIOS SoftReset");
        case 0x03: ds::advance(cpu, uint64_t{r0} * 2); break;  // WaitByLoop: ~4 ARM9 cycles per loop
        case 0x04: ds::intr_wait(cpu, r0, r1); break;
        case 0x05: ds::intr_wait(cpu, 1, ds::kIrqVBlank); break;
        case 0x06: ds::halt(cpu); break;
        case 0x09: {  // Div
            const int32_t n = static_cast<int32_t>(r0), d = static_cast<int32_t>(r1);
            if (d == 0 || (n == INT32_MIN && d == -1)) {
                ds::log_once("BIOS Div by zero or overflow", r0);
                cpu.r[0] = d == 0 ? (n < 0 ? 1u : ~0u) : static_cast<uint32_t>(n);
                cpu.r[1] = d == 0 ? r0 : 0;
            } else {
                cpu.r[0] = static_cast<uint32_t>(n / d);
                cpu.r[1] = static_cast<uint32_t>(n % d);
            }
            const int32_t q = static_cast<int32_t>(cpu.r[0]);
            cpu.r[3] = static_cast<uint32_t>(q < 0 ? -static_cast<int64_t>(q) : q);
            break;
        }
        case 0x0B: ds::cpu_set(cpu, r0, r1, r2, false); break;
        case 0x0C: ds::cpu_set(cpu, r0, r1, r2, true); break;
        case 0x0D: cpu.r[0] = ds::isqrt64(r0); break;
        case 0x0E: cpu.r[0] = ds::crc16(cpu, static_cast<uint16_t>(r0), r1, r2); break;
        case 0x0F: cpu.r[0] = 0; break;  // IsDebugger: no
        case 0x10: ds::bit_unpack(cpu, r0, r1, r2); break;
        case 0x11: cpu.r[0] = ds::decompress(cpu, r0, r1, 0, 0, 1, 1); break;   // LZ77, 8-bit writes
        case 0x12: cpu.r[0] = ds::decompress(cpu, r0, r1, r2, r3, 2, 1); break; // LZ77 by callback, 16-bit writes
        case 0x13: cpu.r[0] = ds::decompress(cpu, r0, r1, r2, r3, 4, 2); break; // Huffman by callback
        case 0x14: cpu.r[0] = ds::decompress(cpu, r0, r1, 0, 0, 1, 3); break;   // RLE, 8-bit writes
        case 0x15: cpu.r[0] = ds::decompress(cpu, r0, r1, r2, r3, 2, 3); break; // RLE by callback, 16-bit writes
        case 0x16: ds::diff_unfilter(cpu, r0, r1, false); break;
        case 0x18: ds::diff_unfilter(cpu, r0, r1, true); break;
        default: ds::log_once("unknown BIOS function (SWI)", number); break;
    }
    cpu.r[12] = r12;
    cpu.r[14] = lr;
}

}  // namespace recomp
