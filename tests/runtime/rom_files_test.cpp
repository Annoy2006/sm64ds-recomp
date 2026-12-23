// The ROM's file system as the runtime reads it for its file log (GBATEK "DS Cartridge NitroROM File
// System"): names from the FNT with sub-directories, overlays from the overlay table, broken tables.

#include <cstring>
#include <random>

#include "hw.hpp"
#include "rom.hpp"
#include "rom_files.hpp"
#include "test.hpp"

namespace {

void put32(std::vector<uint8_t>& d, uint32_t off, uint32_t v) {
    for (int i = 0; i < 4; ++i) d[off + i] = static_cast<uint8_t>(v >> (8 * i));
}
void put16(std::vector<uint8_t>& d, uint32_t off, uint16_t v) {
    d[off] = static_cast<uint8_t>(v);
    d[off + 1] = static_cast<uint8_t>(v >> 8);
}
void put(std::vector<uint8_t>& d, uint32_t off, const std::vector<uint8_t>& bytes) {
    std::memcpy(&d[off], bytes.data(), bytes.size());
}

// Root: "a.bin" (file 1), directory "data" (0xF001) with "b.bin" (2) and directory "deep" (0xF002) with
// "c.bin" (3). File 0 is overlay 5 of the ARM9 (no name in the FNT).
std::vector<uint8_t> image() {
    std::vector<uint8_t> d(0x20000, 0);
    put32(d, 0x20, 0x4000);  // ARM9: offset, entry, RAM, size
    put32(d, 0x2C, 0x1000);
    const uint32_t fnt = 0x6000, fat = 0x7000, ovt = 0x7800;
    // Main table: 3 directories (8 bytes each), then the sub-tables.
    put32(d, fnt + 0, 24);
    put16(d, fnt + 4, 1);
    put16(d, fnt + 6, 3);
    put32(d, fnt + 8, 40);
    put16(d, fnt + 12, 2);
    put16(d, fnt + 14, 0xF000);
    put32(d, fnt + 16, 54);
    put16(d, fnt + 20, 3);
    put16(d, fnt + 22, 0xF001);
    put(d, fnt + 24, {5, 'a', '.', 'b', 'i', 'n', 0x84, 'd', 'a', 't', 'a', 0x01, 0xF0, 0});  // 14 bytes
    put(d, fnt + 40, {5, 'b', '.', 'b', 'i', 'n', 0x84, 'd', 'e', 'e', 'p', 0x02, 0xF0, 0});  // 14 bytes
    put(d, fnt + 54, {5, 'c', '.', 'b', 'i', 'n', 0});
    put32(d, 0x40, fnt);
    put32(d, 0x44, 61);
    const uint32_t starts[4] = {0x8000, 0x9000, 0xA000, 0xB000};
    for (int i = 0; i < 4; ++i) {
        put32(d, fat + 8 * i, starts[i]);
        put32(d, fat + 8 * i + 4, starts[i] + 0x100 * (i + 1));
    }
    put32(d, 0x48, fat);
    put32(d, 0x4C, 32);
    put32(d, ovt, 5);  // overlay ID, ..., file ID at +0x18
    put32(d, ovt + 0x18, 0);
    put32(d, 0x50, ovt);
    put32(d, 0x54, 32);
    return d;
}

}  // namespace

TEST(rom_file_names) {
    ds::rom.data = image();
    ds::rom_files_reset();
    CHECK(ds::rom_file_at(0x8000) == "overlay9_5");
    CHECK(ds::rom_file_at(0x80FF) == "overlay9_5");
    CHECK(ds::rom_file_at(0x8100) == "");  // between files
    CHECK(ds::rom_file_at(0x9010) == "a.bin");
    CHECK(ds::rom_file_at(0xA2FF) == "data/b.bin");
    CHECK(ds::rom_file_at(0xB000) == "data/deep/c.bin");
    CHECK(ds::rom_file_at(0x10) == "header");
    CHECK(ds::rom_file_at(0x4800) == "arm9");
    CHECK(ds::rom_file_at(0x6010) == "file name table");
    CHECK(ds::rom_file_at(0x7800) == "arm9 overlay table");

    // The summary counts the files read, the last one last.
    ds::display.frames = 7;
    ds::rom_files_note_read(0xA000, 0x200);
    ds::display.frames = 9;
    ds::rom_files_note_read(0x9000, 0x200);
    ds::rom_files_note_read(0x9000, 0x200);
    const std::string s = ds::rom_files_summary();
    CHECK(s.find("files read: 2 of 9") == 0);
    CHECK(s.find("data/b.bin (7) a.bin (9)") != std::string::npos);
    ds::display.frames = 0;
}

TEST(rom_files_broken_tables) {
    // A directory that names itself, offsets and sizes past the end, random bytes: no crash, no hang.
    std::vector<uint8_t> d = image();
    put16(d, 0x6000 + 40 + 11, 0xF001);  // "data/deep" is "data" again
    ds::rom.data = d;
    ds::rom_files_reset();
    CHECK(ds::rom_file_at(0xA000) == "data/b.bin");
    put32(d, 0x44, 0xFFFFFFF0u);
    put32(d, 0x4C, 0xFFFFFFF8u);
    put32(d, 0x54, 0xFFFFFFE0u);
    ds::rom.data = d;
    ds::rom_files_reset();
    CHECK(ds::rom_file_at(0x9000) == "");
    CHECK(ds::rom_file_at(0x10) == "header");
    std::mt19937 rng(5);
    for (int round = 0; round < 300; ++round) {
        d = image();
        for (int k = 0; k < 40; ++k) {
            const uint32_t off = round % 2 ? 0x40 + rng() % 0x20 : 0x6000 + rng() % 0x1820;
            d[off] = static_cast<uint8_t>(rng());
        }
        ds::rom.data = d;
        ds::rom_files_reset();
        for (uint32_t a = 0; a < 0xC000; a += 0x100) (void)ds::rom_file_at(a);
        (void)ds::rom_files_summary();
    }
    ds::rom.data.clear();
    ds::rom_files_reset();
}
