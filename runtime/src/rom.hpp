// The game card's ROM image (the user's .nds dump) and booting from it the way the DS firmware does
// (GBATEK "DS Cartridge Header", "DS Firmware User Settings", "DS Memory Maps - Main Memory").
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "recomp/ops.hpp"

namespace ds {

struct Rom {
    std::vector<uint8_t> data;
    std::string title, game_code;
    uint32_t arm9_offset = 0, arm9_entry = 0, arm9_ram = 0, arm9_size = 0;
    uint32_t arm7_offset = 0, arm7_entry = 0, arm7_ram = 0, arm7_size = 0;
    uint32_t chip_id = 0;  // what the card answers to command B8 and the firmware stores in RAM

    uint32_t read32(uint32_t offset) const;
};
extern Rom rom;

// Takes a ROM image; throws ds::Fatal if it is no DS ROM (too small, binaries outside the image).
void rom_set(std::vector<uint8_t> data);
void rom_load(const std::filesystem::path& path);

// The secure area (first 2 KiB of the ARM9 binary) as the firmware leaves it after decrypting it starts
// with this ID.
constexpr uint32_t kSecureAreaId = 0xE7FFDEFF;
bool secure_area_encrypted();

// What the firmware's user settings say (the console's settings menu).
struct FirmwareSettings {
    // 0 Japanese, 1 English, 2 French, 3 German, 4 Italian, 5 Spanish (lang.hpp); the game's language.
    int language = 1;
    std::u16string nickname = u"Player";
};

// Recreates the state the firmware leaves when it starts the game: the card header at 0x027FFE00, both
// binaries (the ARM9 one still compressed, as on the card) at their RAM addresses, chip ID, boot flag, user
// settings, MAC address. `secure_area`: the decrypted first 0x800 bytes of the ARM9 binary if the dump's are
// encrypted (from dsd's extracted arm9.bin), else empty. Memory must be reset. Returns the ARM9 entry point.
uint32_t firmware_boot(recomp::Cpu& cpu, const FirmwareSettings& settings, const std::vector<uint8_t>& secure_area);

// Addresses in main RAM the firmware and the ARM7 fill (NitroSDK HW_* names in comments).
constexpr uint32_t kCardHeader = 0x027FFE00;      // HW_ROM_HEADER_BUF, 0x170 bytes
constexpr uint32_t kUserSettings = 0x027FFC80;    // HW_NVRAM_USER_INFO, 0x70 bytes
constexpr uint32_t kMacAddress = 0x027FFCF4;      // console Wi-Fi MAC (OS_GetMacAddress)
constexpr uint32_t kBootIndicator = 0x027FFC40;   // HW_BOOT_CHECK_INFO_BUF: 1 = started from the card

}  // namespace ds
