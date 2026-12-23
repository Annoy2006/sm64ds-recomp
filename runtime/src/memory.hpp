// The ARM9's memory map (GBATEK "DS Memory Maps", "DS Memory Control"): main RAM, TCMs, shared WRAM,
// palettes, VRAM banks, OAM. Fills the page tables of recomp/ops.hpp and serves the slow path.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "recomp/ops.hpp"

namespace ds {

constexpr uint32_t kMainRamSize = 4u << 20;
constexpr uint32_t kItcmSize = 32u << 10;
constexpr uint32_t kDtcmSize = 16u << 10;
constexpr uint32_t kWramSize = 32u << 10;
constexpr uint32_t kPaletteSize = 2u << 10;
constexpr uint32_t kOamSize = 2u << 10;

enum Bank { kBankA, kBankB, kBankC, kBankD, kBankE, kBankF, kBankG, kBankH, kBankI, kBankCount };
constexpr uint32_t kBankSize[kBankCount] = {128u << 10, 128u << 10, 128u << 10, 128u << 10, 64u << 10,
                                            16u << 10,  16u << 10,  32u << 10,  16u << 10};

// What a VRAM bank can be mapped as. The engines and the 3D renderer read VRAM through these views.
enum class View { ABg, BBg, AObj, BObj, Lcdc, Texture, TexPalette, ABgExtPal, BBgExtPal, AObjExtPal, BObjExtPal, Count };

struct ViewInfo {
    uint32_t size;        // bytes
    unsigned slot_shift;  // granularity of the mapping
    uint32_t cpu_base;    // where the CPU sees it (0: not visible to the CPU)
    uint32_t cpu_mirror;  // size of the CPU range it repeats in
};
const ViewInfo& view_info(View v);

// One bank mapped into a slot of a view.
struct Mapping {
    uint8_t bank;
    uint32_t offset;  // in the bank
};

struct Memory {
    std::vector<uint8_t> main_ram, itcm, dtcm, wram, palette, oam;
    std::array<std::vector<uint8_t>, kBankCount> vram;
    std::array<uint8_t, kBankCount> vramcnt{};
    uint8_t wramcnt = 3;

    // CP15 control (bit 16 DTCM, bit 18 ITCM enable) and TCM regions.
    uint32_t cp15_control = 0;
    uint32_t dtcm_region = 0, itcm_region = 0;

    // Per view and slot: the banks mapped there.
    std::array<std::vector<std::vector<Mapping>>, static_cast<size_t>(View::Count)> views;
    uint32_t view_generation = 0;  // counts changes of `views` (the 2D engines cache their slot pointers)
};

extern Memory mem;

// Allocates and clears memory and sets the state the firmware leaves before a game starts.
void memory_reset();
void set_vramcnt(int bank, uint8_t value);
void set_wramcnt(uint8_t value);
void set_cp15_control(uint32_t value);
void set_tcm_regions(uint32_t dtcm_region, uint32_t itcm_region);
uint32_t dtcm_base();
uint32_t dtcm_size();  // virtual size
uint32_t itcm_size();  // virtual size

// Byte `offset` of a view, as the hardware reads it (banks mapped to the same slot are ORed; 0 if none).
uint8_t view_read8(View v, uint32_t offset);
uint16_t view_read16(View v, uint32_t offset);
// Direct pointer to a view's bytes if exactly one bank backs the slot, else nullptr. Valid up to the end
// of the slot (1 << slot_shift).
const uint8_t* view_pointer(View v, uint32_t offset);
// The whole view as the hardware reads it (view_info(v).size bytes into `dst`).
void view_copy(View v, uint8_t* dst);

// Whether a CPU read of `addr` reaches memory or I/O (false: unmapped, it would read 0 and be logged).
bool cpu_readable(uint32_t addr);

// Bus access as DMA and the card see it: like the CPU, but without the TCMs.
uint32_t bus_read32(recomp::Cpu& cpu, uint32_t addr);
uint16_t bus_read16(recomp::Cpu& cpu, uint32_t addr);
void bus_write32(recomp::Cpu& cpu, uint32_t addr, uint32_t value);
void bus_write16(recomp::Cpu& cpu, uint32_t addr, uint16_t value);

}  // namespace ds
