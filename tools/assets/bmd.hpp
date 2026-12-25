// Super Mario 64 DS's model files (BMD): bones, display lists, textures, palettes, materials. The layout
// is the one the tangosdev/sm64ds-decomp project (MIT) read out of the game's code (include/BMD_File.h,
// src/engine/model/ModelComponents.cpp); this reads the file as stored, with offsets from its start.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace assets {

constexpr uint32_t kNone = 0xFFFFFFFFu;

struct BmdTexture {
    std::string name;
    uint32_t data = 0, size = 0;  // the texels (for the compressed format the block indices follow: size / 2)
    int width = 8, height = 8;
    uint32_t flags = 0;  // TEXIMAGE_PARAM bits: format in 26-28, color 0 transparent in 29
    uint32_t format() const { return (flags >> 26) & 7; }
};

struct BmdPalette {
    std::string name;
    uint32_t data = 0, size = 0;
};

struct BmdMaterial {
    std::string name;
    uint32_t texture = kNone, palette = kNone;
    int32_t scale_s = 0x1000, scale_t = 0x1000;  // the texture's SRT, 1.0 = 0x1000
    uint16_t rotation = 0;                       // 4096 to the turn
    int32_t trans_s = 0, trans_t = 0;
    uint32_t teximage = 0;  // ORed with the texture's flags; bits 30-31 the texture coordinate mode
    uint32_t polyattr = 0;  // POLYGON_ATTR (alpha in bits 16-20; bit 31 hides the material)
    uint32_t difamb = 0, speemi = 0;
};

struct BmdBone {
    int id = 0;
    std::string name;
    int parent = 0, child = 0, sibling = 0;  // in bones from this one, 0: none
    int32_t scale[3] = {0x1000, 0x1000, 0x1000};
    uint16_t rot[3] = {0, 0, 0};  // 4096 to the turn
    int32_t trans[3] = {0, 0, 0};
    std::vector<uint8_t> materials, lists;  // drawn in pairs: lists[j] with materials[j]
    uint16_t flags = 0;
};

struct BmdList {
    std::vector<uint8_t> transforms;  // per matrix slot: an index into the transform map, 0xFF none
    uint32_t data = 0, size = 0;      // packed geometry commands
};

struct Bmd {
    std::vector<uint8_t> bytes;
    int scale_shift = 0;  // vertices are scaled by 2^scale_shift
    std::vector<BmdBone> bones;
    std::vector<std::vector<BmdList>> groups;  // a bone's lists[j] names a group
    std::vector<BmdTexture> textures;
    std::vector<BmdPalette> palettes;
    std::vector<BmdMaterial> materials;
    uint32_t transform_map = 0;  // u16 per entry: a bone, or past the bones a weighted matrix
    uint32_t weighted = 0;

    // The transform map's entry i, or kNone outside the file.
    uint32_t transform(uint32_t i) const;
    // `len` bytes at `off`, or null outside the file.
    const uint8_t* at(uint32_t off, uint32_t len) const {
        return off <= bytes.size() && len <= bytes.size() - off ? bytes.data() + off : nullptr;
    }
};

// False, with the reason in `error`, if `bytes` (already unpacked) is not a model this reads.
bool parse_bmd(std::vector<uint8_t> bytes, Bmd& out, std::string& error);

}  // namespace assets
