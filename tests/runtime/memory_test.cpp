// Memory map: mirrors, TCMs, WRAMCNT, VRAM bank mapping (GBATEK "DS Memory Control - VRAM"), palettes,
// OAM, the bus view without TCMs.

#include "memory.hpp"
#include "recomp/ops.hpp"
#include "runtime.hpp"
#include "test.hpp"

using namespace recomp;

namespace {

Cpu fresh() {
    Cpu cpu;
    ds::runtime_reset(cpu, ds::ClockMode::Virtual);
    return cpu;
}

}  // namespace

TEST(main_ram_mirrors) {
    Cpu cpu = fresh();
    write32(cpu, 0x02000010, 0x11223344);
    CHECK_EQ(read32(cpu, 0x02400010), 0x11223344u);
    CHECK_EQ(read32(cpu, 0x02C00010), 0x11223344u);
    CHECK_EQ(read16(cpu, 0x02000012), 0x1122u);
    CHECK_EQ(read8(cpu, 0x02000013), 0x11u);
    write8(cpu, 0x02000011, 0xAB);
    CHECK_EQ(read32(cpu, 0x02000010), 0x1122AB44u);
    CHECK_EQ(read32(cpu, 0x02000012), 0x1122AB44u);  // word access uses the aligned address
}

TEST(dtcm_moves_and_hides_main_ram) {
    Cpu cpu = fresh();
    write32(cpu, 0x023E0000, 0xAAAA0000);  // main RAM, seen at 0x027E0000 while DTCM is elsewhere
    CHECK_EQ(read32(cpu, 0x027E0000), 0xAAAA0000u);
    cp15_write(cpu, 0, 9, 1, 0, 0x027E0000 | (5 << 1));  // DTCM 16 KiB at 0x027E0000, as the SDK sets it
    write32(cpu, 0x027E0000, 0xD7C00001);
    CHECK_EQ(read32(cpu, 0x027E0000), 0xD7C00001u);
    CHECK_EQ(read32(cpu, 0x023E0000), 0xAAAA0000u);  // main RAM untouched
    CHECK_EQ(ds::bus_read32(cpu, 0x027E0000), 0xAAAA0000u);  // DMA does not see the DTCM
    CHECK_EQ(read32(cpu, 0x027E3FFC + 4), 0u);  // past the 16 KiB: main RAM again
    cp15_write(cpu, 0, 1, 0, 0, ds::mem.cp15_control & ~(1u << 16));  // DTCM off
    CHECK_EQ(read32(cpu, 0x027E0000), 0xAAAA0000u);
}

TEST(itcm_mirrors_and_disable) {
    Cpu cpu = fresh();
    write32(cpu, 0x01FF8000, 0x12345678);
    CHECK_EQ(read32(cpu, 0x00000000), 0x12345678u);
    CHECK_EQ(read32(cpu, 0x00008000), 0x12345678u);
    cp15_write(cpu, 0, 1, 0, 0, ds::mem.cp15_control & ~(1u << 18));
    CHECK_EQ(read32(cpu, 0x01FF8000), 0u);
}

TEST(wramcnt) {
    Cpu cpu = fresh();
    write32(cpu, 0x03000000, 0x55);  // WRAMCNT 3 after boot: nothing for the ARM9
    CHECK_EQ(read32(cpu, 0x03000000), 0u);
    write8(cpu, 0x04000247, 0);  // all 32 KiB
    write32(cpu, 0x03000000, 0x01010101);
    write32(cpu, 0x03004000, 0x02020202);
    CHECK_EQ(read32(cpu, 0x03008000), 0x01010101u);
    CHECK_EQ(read32(cpu, 0x0300C000), 0x02020202u);
    write8(cpu, 0x04000247, 1);  // second half, mirrored every 16 KiB
    CHECK_EQ(read32(cpu, 0x03000000), 0x02020202u);
    write8(cpu, 0x04000247, 2);  // first half
    CHECK_EQ(read32(cpu, 0x03004000), 0x01010101u);
    CHECK_EQ(read8(cpu, 0x04000247), 2u);
}

TEST(vram_lcdc_and_engine_mapping) {
    Cpu cpu = fresh();
    write8(cpu, 0x04000240, 0x80);  // A: LCDC
    write32(cpu, 0x06800004, 0xCAFEBABE);
    CHECK_EQ(ds::mem.vram[ds::kBankA][4], 0xBEu);
    write8(cpu, 0x06800004, 0x11);  // byte writes to VRAM are ignored
    CHECK_EQ(read32(cpu, 0x06800004), 0xCAFEBABEu);
    write8(cpu, 0x04000240, 0x89);  // A: engine A BG at offset 0x20000 (OFS 1)
    CHECK_EQ(read32(cpu, 0x06800004), 0u);
    CHECK_EQ(read32(cpu, 0x06020004), 0xCAFEBABEu);
    CHECK_EQ(read32(cpu, 0x060A0004), 0xCAFEBABEu);  // the 512 KiB BG area repeats
    CHECK_EQ(ds::view_read16(ds::View::ABg, 0x20004), 0xBABEu);
    write16(cpu, 0x06020006, 0x1234);
    CHECK_EQ(read32(cpu, 0x06020004), 0x1234BABEu);
}

TEST(vram_overlapping_banks_or) {
    Cpu cpu = fresh();
    write8(cpu, 0x04000240, 0x80);  // A LCDC
    write8(cpu, 0x04000241, 0x80);  // B LCDC
    write32(cpu, 0x06800000, 0x0000F00F);
    write32(cpu, 0x06820000, 0x00000FF0);
    write8(cpu, 0x04000240, 0x81);  // both engine A BG, offset 0
    write8(cpu, 0x04000241, 0x81);
    CHECK_EQ(read32(cpu, 0x06000000), 0x0000FFFFu);  // reads OR the banks
    write32(cpu, 0x06000010, 0x77);                  // writes reach both
    CHECK_EQ(ds::mem.vram[ds::kBankA][0x10], 0x77u);
    CHECK_EQ(ds::mem.vram[ds::kBankB][0x10], 0x77u);
}

TEST(vram_mapping_table) {
    Cpu cpu = fresh();
    auto bank_ptr = [](int b, uint32_t off) { return &ds::mem.vram[b][off]; };
    write8(cpu, 0x04000242, 0x93);  // C: texture slot 2
    CHECK(ds::view_pointer(ds::View::Texture, 0x40000) == bank_ptr(ds::kBankC, 0));
    write8(cpu, 0x04000243, 0x84);  // D: engine B OBJ
    CHECK(ds::view_pointer(ds::View::BObj, 0x100) == bank_ptr(ds::kBankD, 0x100));
    write8(cpu, 0x04000244, 0x84);  // E: engine A BG extended palettes (slots 0-3)
    CHECK(ds::view_pointer(ds::View::ABgExtPal, 0x6000) == bank_ptr(ds::kBankE, 0x6000));
    write8(cpu, 0x04000245, 0x99);  // F: engine A BG, OFS 3: 0x4000 + 0x10000
    CHECK(ds::view_pointer(ds::View::ABg, 0x14000) == bank_ptr(ds::kBankF, 0));
    write8(cpu, 0x04000246, 0x8B);  // G: texture palette, OFS 1: slot 1
    CHECK(ds::view_pointer(ds::View::TexPalette, 0x4000) == bank_ptr(ds::kBankG, 0));
    write8(cpu, 0x04000248, 0x82);  // H: engine B BG extended palettes
    CHECK(ds::view_pointer(ds::View::BBgExtPal, 0x2000) == bank_ptr(ds::kBankH, 0x2000));
    write8(cpu, 0x04000249, 0x81);  // I: engine B BG at 0x8000
    CHECK(ds::view_pointer(ds::View::BBg, 0x8000) == bank_ptr(ds::kBankI, 0));
    write8(cpu, 0x04000249, 0x83);  // I: engine B OBJ extended palette
    CHECK(ds::view_pointer(ds::View::BObjExtPal, 0) == bank_ptr(ds::kBankI, 0));
    CHECK(ds::view_pointer(ds::View::BBg, 0x8000) == nullptr);
    write8(cpu, 0x04000242, 0x92);  // C: ARM7 -> gone for the ARM9
    CHECK(ds::view_pointer(ds::View::Texture, 0x40000) == nullptr);
    CHECK_EQ(read32(cpu, 0x04000240), 0x84920000u);  // VRAMCNT A-D read back (A, B not set: 0)
}

TEST(palette_and_oam) {
    Cpu cpu = fresh();
    write16(cpu, 0x05000002, 0x7FFF);
    CHECK_EQ(read16(cpu, 0x05000802), 0x7FFFu);  // 2 KiB mirrors
    write8(cpu, 0x05000002, 0x00);               // ignored
    CHECK_EQ(read16(cpu, 0x05000002), 0x7FFFu);
    write32(cpu, 0x07000400, 0x01020304);
    CHECK_EQ(ds::mem.oam[0x400], 0x04u);
    CHECK_EQ(read32(cpu, 0x07000C00), 0x01020304u);
}

TEST(unmapped_and_gba_slot) {
    Cpu cpu = fresh();
    CHECK_EQ(read32(cpu, 0x08000000), 0xFFFFFFFFu);
    CHECK_EQ(read32(cpu, 0x10000000), 0u);
}
