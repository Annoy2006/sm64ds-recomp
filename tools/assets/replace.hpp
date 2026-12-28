// Replacing one of the game's models with a shape from another program (mesh.hpp), on the user's computer
// from their own ROM. The game keeps loading and animating its own model; what changes is what its display
// lists draw. Each display list the model draws is known by its identity (FNV-1a over its bytes, as the
// game sends them to the geometry engine); the game program swaps it for the replacement's commands when
// it comes (runtime/src/model_pack.cpp). The game sets the bones' matrices and the material before each
// list as for its own model: each corner of the new shape follows the bone of the original's corner
// nearest to it, and parts with a picture of their own draw it instead of the material's texture.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "bmd.hpp"
#include "mesh.hpp"

namespace assets {

uint64_t list_identity(const uint8_t* data, size_t size);

// A picture of the user's that the replacement draws: the DS is told it is width x height (powers of two,
// 8 to 1024, near the picture's own size); the game program scales the picture to that.
struct PackTexture {
    int width = 0, height = 0;
    std::vector<uint8_t> png;  // the file as it is; empty: none (not found or not a PNG)
};

// The marker in a PLTT_BASE parameter that names one of the pack's pictures (bits 13-23: its number) in
// place of a palette in VRAM; the game program sets the number it gave the picture.
constexpr uint32_t kPackTextureMark = 0xC5000000u;

// More triangles than this get a note in the report (the time they cost in every picture).
constexpr int kManyTriangles = 6000;

struct ListReplacement {
    uint64_t id = 0;
    uint32_t size = 0;            // bytes of the original list
    std::vector<uint32_t> words;  // the commands drawn instead (packed as in a display list); empty: nothing
    std::vector<uint32_t> texture_words;  // indices of the words that name a picture (kPackTextureMark)
    bool material = false;  // the words change the material: the game program puts the game's back after them
};

struct ModelReplacement {
    std::vector<ListReplacement> lists;
    int triangles = 0;      // drawn by the replacement
    int dropped_parts = 0;  // repeated parts left out
    std::vector<std::string> variants;  // parts left out as poses of another part (HandL01 beside HandL00)
    int dark_parts = 0;     // parts drawn dark (eyes)
    int textured_parts = 0; // parts drawn with a picture of their own
    int color_parts = 0;    // parts drawn in their material's color, without texture
    int hidden_lists = 0;   // further lists of the original that draw nothing now
    int hosts = 0;          // lists of the original that draw the new shape
    double scale = 1;       // from the new shape's units to the original's
    bool by_height = false; // scaled to the original's height (else to its largest side)
    bool flipped = false;   // the triangles' corners in the other order (the other program's front side)
    std::vector<std::string> bones;  // "joint -> bone": which bone of the original each joint follows
    std::vector<int> textures;       // the mesh's pictures (Mesh::images) that are drawn
    std::vector<std::string> notes;
};

// The new shape in place of everything the model draws: as high as the original and standing where it
// stands (or, for a flat or wide original, as large as its largest side, in its middle). Each corner
// follows the bone of the nearest corner of the original in its rest pose; the corners of one joint of a
// skinned shape all follow the bone most of them are nearest to. The triangles go into the original's lists
// that have those bones' matrices (opaque, lit ones first); the model's other lists draw nothing. Parts
// with a picture (`images`, by Mesh::images; an empty one: none) draw it; parts with a color and no picture
// draw the color; the others the material's texture. Parts whose material is named like eyes ("eye",
// "auge") and that have no picture are drawn dark.
bool build_replacement(const Bmd& target, Mesh mesh, ModelReplacement& out, std::string& error,
                       const std::vector<PackTexture>& images = {});

// The file the game reads (little-endian): "SMDL", version 2, number of pictures, number of lists; per
// picture: width, height, PNG size, PNG bytes (to a multiple of 4 with zeros); per list: identity (8 bytes),
// size, flags (bit 0: the material changes), word count, words, count of picture words, their indices.
std::vector<uint8_t> encode_model_pack(const std::vector<ListReplacement>& lists, const std::vector<PackTexture>& textures = {});

// The user's models in `models`: "obj_star.dae" (or .obj) replaces the game's obj_star.bmd, wherever it is
// among the ROM's files (archives too); so does any .dae or .obj in a folder "obj_star". One file
// "<name>.smdl" each into `out`, where earlier ones are removed first. `lines` say what happened (German,
// for the launcher's report).
struct ModelPackResult {
    int sources = 0, built = 0, failed = 0;
    std::vector<std::string> lines;
};
ModelPackResult build_model_packs(const std::filesystem::path& files, const std::filesystem::path& models,
                                  const std::filesystem::path& out);

}  // namespace assets
