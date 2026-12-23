// Which file of the ROM's file system a card read hits (GBATEK "DS Cartridge NitroROM and NitroARC File
// Systems"): for the log, so that a run shows what the game loaded and when.
#pragma once

#include <cstdint>
#include <string>

namespace ds {

// Forgets the file table (it is read from the ROM again at the next read).
void rom_files_reset();
// A card read of `len` bytes at ROM offset `addr`: the first read of each file is logged with the frame
// ("file: frame 120, data/x.bin (4096 bytes)"), and so is a file read again after more than 10 seconds.
void rom_files_note_read(uint32_t addr, uint32_t len);
// The file at a ROM offset: its path, "overlay9_N", "header", "arm9", ... or "" outside all.
std::string rom_file_at(uint32_t addr);
// For the report: how many files were read, and the last ones.
std::string rom_files_summary();

}  // namespace ds
