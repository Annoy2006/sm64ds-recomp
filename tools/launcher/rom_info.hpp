// Facts about a DS ROM file read from its header, and the hashes the launcher needs.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace launcher {

struct RomInfo {
    std::string title;      // 12 characters at 0x000
    std::string game_code;  // 4 characters at 0x00C, e.g. ASMP
    std::string maker_code;
    unsigned revision = 0;  // 0x01E
    uint64_t size = 0;
    uint16_t header_crc = 0;           // stored at 0x15E
    uint16_t header_crc_computed = 0;  // CRC-16 over 0x000..0x15D
    uint32_t crc32 = 0;                // of the whole file

    bool header_ok() const { return header_crc == header_crc_computed; }
    bool is_sm64ds() const { return game_code.size() == 4 && game_code.compare(0, 3, "ASM") == 0; }
    // "Europe" ("Europa"), "USA", ... from the last letter of the game code, in the tools' language.
    std::string region() const;
};

// Reads the header and hashes the file. Throws std::runtime_error if the file cannot be read or is too
// small to be a DS ROM.
RomInfo read_rom_info(const std::filesystem::path& path);

uint16_t crc16_modbus(const uint8_t* data, size_t size);
uint32_t crc32(const uint8_t* data, size_t size, uint32_t crc = 0);

// The 64-bit FxHash that dsd stores per module in config.yaml (Rust: fxhash::hash64(&[u8]), which hashes
// the length first and then the bytes).
uint64_t fxhash64(const std::vector<uint8_t>& bytes);

}  // namespace launcher
