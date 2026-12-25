// The compression of Super Mario 64 DS's files: the DS BIOS's LZ77 (type 0x10, GBATEK "BIOS
// Decompression Functions"; 0x11 with longer runs is read, too). Model files carry the tag "LZ77" before
// the stream (the game's loader, FileLoader.cpp in the decomp, unpacks those); 2D graphics are often a
// bare stream that the game unpacks itself after loading.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace assets {

// The stream at `data` (header word: type, then the unpacked size in bits 8-31). False if it is not
// one or is cut short. `used` gets the number of input bytes it took.
bool lz_unpack(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t* used = nullptr);

// A file as the game uses it: unpacked if it starts with "LZ77"; with `bare` also a bare stream that
// unpacks exactly from the whole file (type 0x10/0x11, all input used up to the padding, a plausible
// size). `packed` tells whether it was.
std::vector<uint8_t> unpack_file(const std::vector<uint8_t>& file, bool bare, bool* packed = nullptr);

// For tests and the tools: packs `data` as a type 0x10 stream (greedy matches).
std::vector<uint8_t> lz_pack(const uint8_t* data, size_t size);

}  // namespace assets
