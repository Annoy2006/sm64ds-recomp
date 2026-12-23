#include "memory.hpp"

#include <algorithm>
#include <cstring>

#include "io.hpp"
#include "log.hpp"

namespace recomp {

uint8_t* page_read[kPageCount];
uint8_t* page_write[kPageCount];
uint8_t* page_write8[kPageCount];

}  // namespace recomp

namespace ds {

Memory mem;

namespace {

using recomp::kPageMask;
using recomp::kPageShift;

uint8_t* page_bus[recomp::kPageCount];  // as the CPU, but without TCMs: DMA and the card

constexpr ViewInfo kViews[] = {
    {512u << 10, 14, 0x06000000, 0x200000},  // ABg
    {128u << 10, 14, 0x06200000, 0x200000},  // BBg
    {256u << 10, 14, 0x06400000, 0x200000},  // AObj
    {128u << 10, 14, 0x06600000, 0x200000},  // BObj
    {656u << 10, 14, 0x06800000, 656u << 10},  // Lcdc
    {512u << 10, 14, 0, 0},                  // Texture (4 slots of 128 KiB)
    {96u << 10, 14, 0, 0},                   // TexPalette (6 slots of 16 KiB)
    {32u << 10, 13, 0, 0},                   // ABgExtPal (4 slots of 8 KiB)
    {32u << 10, 13, 0, 0},                   // BBgExtPal
    {8u << 10, 13, 0, 0},                    // AObjExtPal
    {8u << 10, 13, 0, 0},                    // BObjExtPal
};
static_assert(std::size(kViews) == static_cast<size_t>(View::Count));

std::vector<Mapping>& slot(View v, uint32_t offset) {
    return mem.views[static_cast<size_t>(v)][offset >> kViews[static_cast<size_t>(v)].slot_shift];
}

// Maps `size` bytes of `bank` from bank offset `bank_offset` at `offset` of view `v`.
void map(View v, int bank, uint32_t offset, uint32_t size, uint32_t bank_offset = 0) {
    const ViewInfo& info = kViews[static_cast<size_t>(v)];
    const uint32_t step = 1u << info.slot_shift;
    for (uint32_t k = 0; k < size && offset + k < info.size; k += step)
        slot(v, offset + k).push_back({static_cast<uint8_t>(bank), bank_offset + k});
}

// GBATEK "DS Memory Control - VRAM": where a bank appears for its VRAMCNT value.
void map_bank(int bank) {
    const uint8_t cnt = mem.vramcnt[bank];
    if (!(cnt & 0x80)) return;
    const uint32_t ofs = (cnt >> 3) & 3;
    const uint32_t size = kBankSize[bank];
    const uint32_t mst = cnt & ((bank <= kBankB || bank >= kBankH) ? 3 : 7);
    static constexpr uint32_t kLcdc[kBankCount] = {0x00000, 0x20000, 0x40000, 0x60000, 0x80000,
                                                   0x90000, 0x94000, 0x98000, 0xA0000};
    if (mst == 0) {
        map(View::Lcdc, bank, kLcdc[bank], size);
        return;
    }
    switch (bank) {
        case kBankA:
        case kBankB:
            if (mst == 1) map(View::ABg, bank, 0x20000 * ofs, size);
            else if (mst == 2) map(View::AObj, bank, 0x20000 * (ofs & 1), size);
            else map(View::Texture, bank, 0x20000 * ofs, size);
            break;
        case kBankC:
        case kBankD:
            if (mst == 1) map(View::ABg, bank, 0x20000 * ofs, size);
            else if (mst == 2) {}  // ARM7 WRAM: gone for the ARM9
            else if (mst == 3) map(View::Texture, bank, 0x20000 * ofs, size);
            else if (mst == 4) map(bank == kBankC ? View::BBg : View::BObj, bank, 0, size);
            break;
        case kBankE:
            if (mst == 1) map(View::ABg, bank, 0, size);
            else if (mst == 2) map(View::AObj, bank, 0, size);
            else if (mst == 3) map(View::TexPalette, bank, 0, size);
            else if (mst == 4) map(View::ABgExtPal, bank, 0, 32u << 10);
            break;
        case kBankF:
        case kBankG: {
            const uint32_t pos = 0x4000 * (ofs & 1) + 0x10000 * (ofs >> 1);
            if (mst == 1) map(View::ABg, bank, pos, size);
            else if (mst == 2) map(View::AObj, bank, pos, size);
            else if (mst == 3) map(View::TexPalette, bank, 0x4000 * ((ofs & 1) + (ofs >> 1) * 4), size);
            else if (mst == 4) map(View::ABgExtPal, bank, 0x4000 * (ofs & 1), size);
            else if (mst == 5) map(View::AObjExtPal, bank, 0, 8u << 10);
            break;
        }
        case kBankH:
            if (mst == 1) map(View::BBg, bank, 0, size);
            else if (mst == 2) map(View::BBgExtPal, bank, 0, size);
            break;
        case kBankI:
            if (mst == 1) map(View::BBg, bank, 0x8000, size);
            else if (mst == 2) map(View::BObj, bank, 0, size);
            else if (mst == 3) map(View::BObjExtPal, bank, 0, 8u << 10);
            break;
        default: break;
    }
}

void rebuild_views() {
    ++mem.view_generation;
    for (size_t v = 0; v < std::size(kViews); ++v) {
        mem.views[v].assign(kViews[v].size >> kViews[v].slot_shift, {});
    }
    for (int b = 0; b < kBankCount; ++b) map_bank(b);
}

// The CPU-visible view at a VRAM address and the offset in it; false if none.
bool vram_view_at(uint32_t addr, View& view, uint32_t& offset) {
    for (size_t v = 0; v < std::size(kViews); ++v) {
        const ViewInfo& info = kViews[v];
        if (info.cpu_base == 0 || addr < info.cpu_base || addr - info.cpu_base >= info.cpu_mirror) continue;
        view = static_cast<View>(v);
        offset = (addr - info.cpu_base) % info.size;
        return true;
    }
    return false;
}

bool in_itcm(uint32_t addr) { return (mem.cp15_control & (1u << 18)) && addr < itcm_size(); }
bool in_dtcm(uint32_t addr) {
    return (mem.cp15_control & (1u << 16)) && addr - dtcm_base() < dtcm_size();
}

// Plain memory at a page for the bus (no TCM): pointer and whether byte writes reach it.
uint8_t* bus_page(uint32_t addr, bool& byte_writes) {
    byte_writes = true;
    switch (addr >> 24) {
        case 0x02: return &mem.main_ram[addr & (kMainRamSize - 1) & ~kPageMask];
        case 0x03:
            switch (mem.wramcnt & 3) {
                case 0: return &mem.wram[addr & (kWramSize - 1) & ~kPageMask];
                case 1: return &mem.wram[0x4000];
                case 2: return &mem.wram[0];
                default: return nullptr;
            }
        case 0x06: {
            View v;
            uint32_t offset;
            if (!vram_view_at(addr, v, offset)) return nullptr;
            const std::vector<Mapping>& s = slot(v, offset);
            if (s.size() != 1) return nullptr;
            byte_writes = false;
            return &mem.vram[s[0].bank][s[0].offset];
        }
        default: return nullptr;
    }
}

void rebuild_pages(uint32_t first_page, uint32_t end_page) {
    for (uint32_t p = first_page; p < end_page; ++p) {
        const uint32_t addr = p << kPageShift;
        bool byte_writes;
        uint8_t* base = bus_page(addr, byte_writes);
        page_bus[p] = base;
        uint8_t* cpu = base;
        bool cpu_bytes = byte_writes;
        // TCMs take priority (ITCM over DTCM). Smaller than a page they stay on the slow path.
        if (in_itcm(addr)) {
            cpu = itcm_size() >= (1u << kPageShift) ? &mem.itcm[addr & (kItcmSize - 1)] : nullptr;
            cpu_bytes = true;
        } else if (in_dtcm(addr)) {
            cpu = dtcm_size() >= (1u << kPageShift) ? &mem.dtcm[(addr - dtcm_base()) & (kDtcmSize - 1)] : nullptr;
            cpu_bytes = true;
        }
        recomp::page_read[p] = cpu;
        recomp::page_write[p] = cpu;
        recomp::page_write8[p] = cpu_bytes ? cpu : nullptr;
    }
}

void rebuild_all_pages() { rebuild_pages(0, static_cast<uint32_t>(recomp::kPageCount)); }
constexpr uint32_t page_of(uint32_t addr) { return addr >> kPageShift; }

// ---- Slow path: everything that is not plain memory --------------------------------------------------

template <typename T>
T load(const uint8_t* p) {
    T v;
    std::memcpy(&v, p, sizeof v);
    return v;
}
template <typename T>
void store(uint8_t* p, T v) {
    std::memcpy(p, &v, sizeof v);
}

template <typename T>
T vram_read(uint32_t addr) {
    View v;
    uint32_t offset;
    if (!vram_view_at(addr, v, offset)) return 0;
    T value = 0;
    const uint32_t in_slot = offset & ((1u << kViews[static_cast<size_t>(v)].slot_shift) - 1);
    for (const Mapping& m : slot(v, offset)) value |= load<T>(&mem.vram[m.bank][m.offset + in_slot]);
    return value;
}

template <typename T>
void vram_write(uint32_t addr, T value) {
    View v;
    uint32_t offset;
    if (!vram_view_at(addr, v, offset)) return;
    const uint32_t in_slot = offset & ((1u << kViews[static_cast<size_t>(v)].slot_shift) - 1);
    for (const Mapping& m : slot(v, offset)) store<T>(&mem.vram[m.bank][m.offset + in_slot], value);
}

// Reads without TCM. T is uint8_t, uint16_t or uint32_t; addr is aligned.
template <typename T>
T bus_read(recomp::Cpu& cpu, uint32_t addr) {
    if (const uint8_t* p = page_bus[addr >> kPageShift]) return load<T>(p + (addr & kPageMask));
    switch (addr >> 24) {
        case 0x04:
            if constexpr (sizeof(T) == 1) return io::read8(cpu, addr);
            else if constexpr (sizeof(T) == 2) return io::read16(cpu, addr);
            else return io::read32(cpu, addr);
        case 0x05: return load<T>(&mem.palette[addr & (kPaletteSize - 1)]);
        case 0x06: return vram_read<T>(addr);
        case 0x07: return load<T>(&mem.oam[addr & (kOamSize - 1)]);
        case 0x08:
        case 0x09:
        case 0x0A: return static_cast<T>(~T{0});  // GBA slot without a cartridge
        default:
            log_once("unmapped read", addr);
            return 0;
    }
}

template <typename T>
void bus_write(recomp::Cpu& cpu, uint32_t addr, T value) {
    if (uint8_t* p = page_bus[addr >> kPageShift]; p && (sizeof(T) > 1 || (addr >> 24) != 0x06)) {
        store<T>(p + (addr & kPageMask), value);
        return;
    }
    switch (addr >> 24) {
        case 0x04:
            if constexpr (sizeof(T) == 1) io::write8(cpu, addr, value);
            else if constexpr (sizeof(T) == 2) io::write16(cpu, addr, value);
            else io::write32(cpu, addr, value);
            return;
        case 0x05:
            if constexpr (sizeof(T) > 1) store<T>(&mem.palette[addr & (kPaletteSize - 1)], value);
            return;  // byte writes to palettes, VRAM and OAM are ignored by the ARM9
        case 0x06:
            if constexpr (sizeof(T) > 1) vram_write<T>(addr, value);
            return;
        case 0x07:
            if constexpr (sizeof(T) > 1) store<T>(&mem.oam[addr & (kOamSize - 1)], value);
            return;
        default: log_once("unmapped write", addr); return;
    }
}

template <typename T>
T cpu_read(recomp::Cpu& cpu, uint32_t addr) {
    if (in_itcm(addr)) return load<T>(&mem.itcm[addr & (kItcmSize - 1)]);
    if (in_dtcm(addr)) return load<T>(&mem.dtcm[(addr - dtcm_base()) & (kDtcmSize - 1)]);
    return bus_read<T>(cpu, addr);
}

template <typename T>
void cpu_write(recomp::Cpu& cpu, uint32_t addr, T value) {
    if (in_itcm(addr)) return store<T>(&mem.itcm[addr & (kItcmSize - 1)], value);
    if (in_dtcm(addr)) return store<T>(&mem.dtcm[(addr - dtcm_base()) & (kDtcmSize - 1)], value);
    bus_write<T>(cpu, addr, value);
}

}  // namespace

const ViewInfo& view_info(View v) { return kViews[static_cast<size_t>(v)]; }

bool cpu_readable(uint32_t addr) {
    if (in_itcm(addr) || in_dtcm(addr) || page_bus[addr >> kPageShift]) return true;
    const uint32_t region = addr >> 24;
    return region >= 0x04 && region <= 0x0A;
}

void memory_reset() {
    mem.main_ram.assign(kMainRamSize, 0);
    mem.itcm.assign(kItcmSize, 0);
    mem.dtcm.assign(kDtcmSize, 0);
    mem.wram.assign(kWramSize, 0);
    mem.palette.assign(kPaletteSize, 0);
    mem.oam.assign(kOamSize, 0);
    for (int b = 0; b < kBankCount; ++b) mem.vram[b].assign(kBankSize[b], 0);
    mem.vramcnt.fill(0);
    mem.wramcnt = 3;  // the firmware gives all shared WRAM to the ARM7
    // As the firmware leaves CP15: TCMs on, ITCM 32 MiB virtual at 0, DTCM 16 KiB at 0x027C0000. The game's
    // crt0 sets its own regions.
    mem.cp15_control = 0x00052078;
    mem.dtcm_region = 0x027C0000 | (5u << 1);
    mem.itcm_region = 0x00000000 | (16u << 1);
    rebuild_views();
    rebuild_all_pages();
}

void set_vramcnt(int bank, uint8_t value) {
    if (mem.vramcnt[bank] == value) return;
    mem.vramcnt[bank] = value;
    rebuild_views();
    rebuild_pages(page_of(0x06000000), page_of(0x07000000));
}

void set_wramcnt(uint8_t value) {
    value &= 3;
    if (mem.wramcnt == value) return;
    mem.wramcnt = value;
    rebuild_pages(page_of(0x03000000), page_of(0x04000000));
}

void set_cp15_control(uint32_t value) {
    const bool changed = ((mem.cp15_control ^ value) & ((1u << 16) | (1u << 18))) != 0;
    mem.cp15_control = value;
    if (changed) rebuild_all_pages();
}

void set_tcm_regions(uint32_t dtcm_region, uint32_t itcm_region) {
    if (mem.dtcm_region == dtcm_region && mem.itcm_region == itcm_region) return;
    mem.dtcm_region = dtcm_region;
    mem.itcm_region = itcm_region;
    rebuild_all_pages();
}

uint32_t dtcm_base() { return mem.dtcm_region & 0xFFFFF000u; }
uint32_t dtcm_size() { return 512u << std::min<uint32_t>((mem.dtcm_region >> 1) & 0x1F, 23); }
uint32_t itcm_size() { return 512u << std::min<uint32_t>((mem.itcm_region >> 1) & 0x1F, 23); }

uint8_t view_read8(View v, uint32_t offset) {
    const ViewInfo& info = kViews[static_cast<size_t>(v)];
    if (offset >= info.size) return 0;
    uint8_t value = 0;
    const uint32_t in_slot = offset & ((1u << info.slot_shift) - 1);
    for (const Mapping& m : slot(v, offset)) value |= mem.vram[m.bank][m.offset + in_slot];
    return value;
}

uint16_t view_read16(View v, uint32_t offset) {
    offset &= ~1u;
    const ViewInfo& info = kViews[static_cast<size_t>(v)];
    if (offset >= info.size) return 0;
    uint16_t value = 0;
    const uint32_t in_slot = offset & ((1u << info.slot_shift) - 1);
    for (const Mapping& m : slot(v, offset)) value |= load<uint16_t>(&mem.vram[m.bank][m.offset + in_slot]);
    return value;
}

const uint8_t* view_pointer(View v, uint32_t offset) {
    const ViewInfo& info = kViews[static_cast<size_t>(v)];
    if (offset >= info.size) return nullptr;
    const std::vector<Mapping>& s = slot(v, offset);
    if (s.size() != 1) return nullptr;
    return &mem.vram[s[0].bank][s[0].offset + (offset & ((1u << info.slot_shift) - 1))];
}

void view_copy(View v, uint8_t* dst) {
    const ViewInfo& info = kViews[static_cast<size_t>(v)];
    const uint32_t step = 1u << info.slot_shift;
    for (uint32_t off = 0; off < info.size; off += step) {
        const std::vector<Mapping>& s = slot(v, off);
        if (s.empty()) {
            std::memset(dst + off, 0, step);
        } else {
            std::memcpy(dst + off, &mem.vram[s[0].bank][s[0].offset], step);
            for (size_t k = 1; k < s.size(); ++k)
                for (uint32_t i = 0; i < step; ++i) dst[off + i] |= mem.vram[s[k].bank][s[k].offset + i];
        }
    }
}

uint32_t bus_read32(recomp::Cpu& cpu, uint32_t addr) { return bus_read<uint32_t>(cpu, addr & ~3u); }
uint16_t bus_read16(recomp::Cpu& cpu, uint32_t addr) { return bus_read<uint16_t>(cpu, addr & ~1u); }
void bus_write32(recomp::Cpu& cpu, uint32_t addr, uint32_t value) { bus_write<uint32_t>(cpu, addr & ~3u, value); }
void bus_write16(recomp::Cpu& cpu, uint32_t addr, uint16_t value) { bus_write<uint16_t>(cpu, addr & ~1u, value); }

}  // namespace ds

namespace recomp {

uint8_t read8_slow(Cpu& cpu, uint32_t addr) { return ds::cpu_read<uint8_t>(cpu, addr); }
uint16_t read16_slow(Cpu& cpu, uint32_t addr) { return ds::cpu_read<uint16_t>(cpu, addr); }
uint32_t read32_slow(Cpu& cpu, uint32_t addr) { return ds::cpu_read<uint32_t>(cpu, addr); }
void write8_slow(Cpu& cpu, uint32_t addr, uint8_t value) { ds::cpu_write<uint8_t>(cpu, addr, value); }
void write16_slow(Cpu& cpu, uint32_t addr, uint16_t value) { ds::cpu_write<uint16_t>(cpu, addr, value); }
void write32_slow(Cpu& cpu, uint32_t addr, uint32_t value) { ds::cpu_write<uint32_t>(cpu, addr, value); }

}  // namespace recomp
