// PNG files in both directions, without outside libraries: written compressed (deflate with LZ77 and the
// fixed Huffman codes, a filter chosen per row), and read in every form the format has (gray, RGB,
// palette, with alpha, 1 to 16 bits, interlaced or not). For the exported textures and for the user's
// own pictures that replace them (PNG: RFC 2083 / W3C PNG; zlib: RFC 1950; deflate: RFC 1951).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ds::image {

struct Image {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;  // 0xAARRGGBB, row by row
};

// A zlib stream of `size` bytes: deflate, compressed. inflate_zlib reads one back (also from other
// programs: stored, fixed and dynamic blocks) and gives up past `limit` bytes of output.
std::vector<uint8_t> deflate_zlib(const uint8_t* data, size_t size);
bool inflate_zlib(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t limit);

// A PNG of `pixels` (width x height, 0xAARRGGBB): RGBA if a pixel is not fully opaque, else RGB.
std::vector<uint8_t> encode_png(const uint32_t* pixels, int width, int height);

// A PNG file's picture. False, with the reason in `error`, if it is not one this reads (or larger than
// 8192 x 8192).
bool decode_png(const uint8_t* data, size_t size, Image& out, std::string& error);

}  // namespace ds::image
