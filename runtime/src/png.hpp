// Screenshots: both screens as one PNG (top above bottom), and a coarse text picture of them for the
// report, which the user pastes as text.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "gpu2d.hpp"

namespace ds {

// The checksums PNG uses (CRC-32 of the chunks, Adler-32 of the zlib stream).
uint32_t crc32(const uint8_t* data, size_t size, uint32_t crc = 0);
uint32_t adler32(const uint8_t* data, size_t size, uint32_t adler = 1);

// An RGB PNG of `pixels` (0xFFRRGGBB, row by row). The zlib stream uses stored blocks: no compression,
// but nothing to get wrong. Returns the file bytes.
std::vector<uint8_t> encode_png(const uint32_t* pixels, int width, int height);

// `pixels` (width x height) as a PNG file. False if the file could not be written.
bool write_png(const std::filesystem::path& path, const uint32_t* pixels, int width, int height);

// Both screens, the top one above, as one 256x384 PNG. False if the file could not be written.
bool write_screens_png(const std::filesystem::path& path, const Screens& s);

// Both screens as text, `cols` x `rows` characters each, one character per block of pixels by its mean
// brightness (" .:-=+*#%@"), with the most common colors. Shows in a text report what is on screen.
std::string screens_text(const Screens& s, int cols = 32, int rows = 12);

}  // namespace ds
