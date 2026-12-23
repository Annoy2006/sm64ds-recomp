#include "rom.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "log.hpp"
#include "runtime.hpp"
#include "rom_files.hpp"

namespace ds {

Rom rom;

namespace {

uint32_t le32(const std::vector<uint8_t>& d, uint32_t off) {
    return uint32_t{d[off]} | (uint32_t{d[off + 1]} << 8) | (uint32_t{d[off + 2]} << 16) | (uint32_t{d[off + 3]} << 24);
}

std::string text(const std::vector<uint8_t>& d, uint32_t off, uint32_t len) {
    std::string s;
    for (uint32_t i = 0; i < len && d[off + i]; ++i) s += static_cast<char>(d[off + i]);
    return s;
}

void put16(recomp::Cpu& cpu, uint32_t addr, uint16_t v) { recomp::write16(cpu, addr, v); }

void write_user_settings(recomp::Cpu& cpu, const FirmwareSettings& s) {
    const uint32_t a = kUserSettings;
    for (uint32_t i = 0; i < 0x70; ++i) recomp::write8(cpu, a + i, 0);
    put16(cpu, a + 0x00, 5);  // version
    recomp::write8(cpu, a + 0x03, 1);  // birthday: January 1st
    recomp::write8(cpu, a + 0x04, 1);
    const size_t len = std::min<size_t>(s.nickname.size(), 10);
    for (size_t i = 0; i < len; ++i) put16(cpu, a + 0x06 + 2 * static_cast<uint32_t>(i), static_cast<uint16_t>(s.nickname[i]));
    put16(cpu, a + 0x1A, static_cast<uint16_t>(len));
    // Touch screen calibration: two points, 16 ADC units per pixel (what the ARM7 replacement reports).
    put16(cpu, a + 0x58, 32 * 16);
    put16(cpu, a + 0x5A, 32 * 16);
    recomp::write8(cpu, a + 0x5C, 32);
    recomp::write8(cpu, a + 0x5D, 32);
    put16(cpu, a + 0x5E, 224 * 16);
    put16(cpu, a + 0x60, 160 * 16);
    recomp::write8(cpu, a + 0x62, 224);
    recomp::write8(cpu, a + 0x63, 160);
    // Language (bits 0-2) and backlight level (bits 4-5: brightest).
    put16(cpu, a + 0x64, static_cast<uint16_t>((s.language & 7) | (3u << 4)));
}

}  // namespace

uint32_t Rom::read32(uint32_t offset) const { return offset + 4 <= data.size() ? le32(data, offset) : 0xFFFFFFFFu; }

void rom_set(std::vector<uint8_t> data) {
    if (data.size() < 0x200) throw Fatal("the ROM file is too small for a DS ROM");
    rom_files_reset();
    Rom r;
    r.data = std::move(data);
    r.title = text(r.data, 0x00, 12);
    r.game_code = text(r.data, 0x0C, 4);
    r.arm9_offset = le32(r.data, 0x20);
    r.arm9_entry = le32(r.data, 0x24);
    r.arm9_ram = le32(r.data, 0x28);
    r.arm9_size = le32(r.data, 0x2C);
    r.arm7_offset = le32(r.data, 0x30);
    r.arm7_entry = le32(r.data, 0x34);
    r.arm7_ram = le32(r.data, 0x38);
    r.arm7_size = le32(r.data, 0x3C);
    const uint64_t size = r.data.size();
    if (uint64_t{r.arm9_offset} + r.arm9_size > size || r.arm9_size < 0x800)
        throw Fatal("the ARM9 binary lies outside the ROM file (no DS ROM, or a damaged dump)");
    if ((r.arm9_ram >> 24) != 0x02 || (r.arm9_ram & 0x00FFFFFF) + r.arm9_size > (4u << 20))
        throw Fatal("the ARM9 binary does not fit into main RAM (no DS ROM, or a damaged dump)");
    // Macronix-style chip ID: maker 0xC2, then the size in MiB minus 1.
    uint32_t mib = 1;
    while (mib < 256 && (uint64_t{mib} << 20) < size) mib <<= 1;
    r.chip_id = 0xC2u | ((mib - 1) << 8);
    rom = std::move(r);
}

void rom_load(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw Fatal("cannot open the ROM file " + path_text(path));
    rom_set(std::vector<uint8_t>(std::istreambuf_iterator<char>(f), {}));
}

bool secure_area_encrypted() {
    return rom.read32(rom.arm9_offset) != kSecureAreaId || rom.read32(rom.arm9_offset + 4) != kSecureAreaId;
}

uint32_t firmware_boot(recomp::Cpu& cpu, const FirmwareSettings& settings, const std::vector<uint8_t>& secure_area) {
    for (uint32_t i = 0; i < 0x170; ++i) recomp::write8(cpu, kCardHeader + i, rom.data[i]);

    // The ARM9 binary as the firmware loads it: compressed (the game's crt0 decompresses it), with the secure
    // area decrypted.
    for (uint32_t i = 0; i < rom.arm9_size; ++i) recomp::write8(cpu, rom.arm9_ram + i, rom.data[rom.arm9_offset + i]);
    if (secure_area_encrypted()) {
        if (secure_area.size() >= 0x800) {
            for (uint32_t i = 0; i < 0x800; ++i) recomp::write8(cpu, rom.arm9_ram + i, secure_area[i]);
        } else {
            log("the dump's secure area is encrypted and no decrypted copy was given; the game may not start");
        }
    }
    // The ARM7 binary does not run (the runtime replaces the ARM7), but it occupies its RAM like on the console.
    if ((rom.arm7_ram >> 24) == 0x02 && uint64_t{rom.arm7_offset} + rom.arm7_size <= rom.data.size() &&
        (rom.arm7_ram & 0x00FFFFFF) + rom.arm7_size <= (4u << 20)) {
        for (uint32_t i = 0; i < rom.arm7_size; ++i) recomp::write8(cpu, rom.arm7_ram + i, rom.data[rom.arm7_offset + i]);
    }

    // Card chip ID: of the card the console booted (0x027FF800/4) and of the card inserted now (0x027FFC00/4).
    // The SDK compares them to notice a card being pulled out.
    for (uint32_t a : {0x027FF800u, 0x027FF804u, 0x027FFC00u, 0x027FFC04u}) recomp::write32(cpu, a, rom.chip_id);
    put16(cpu, kBootIndicator, 1);
    write_user_settings(cpu, settings);
    // A console's MAC address (Nintendo's prefix 00:09:BF). Some protection code treats all zeros, or the
    // address emulators used to report, as an emulator.
    const uint8_t mac[6] = {0x00, 0x09, 0xBF, 0x45, 0x47, 0x47};
    for (uint32_t i = 0; i < 6; ++i) recomp::write8(cpu, kMacAddress + i, mac[i]);

    cpu.r[13] = 0x02FFFC80;  // the firmware's stack; crt0 sets its own
    char buf[160];
    std::snprintf(buf, sizeof buf, "boot: %s (%s), ARM9 %#x bytes at %08x, entry %08x", rom.title.c_str(),
                  rom.game_code.c_str(), rom.arm9_size, rom.arm9_ram, rom.arm9_entry);
    log(buf);
    return rom.arm9_entry;
}

}  // namespace ds
