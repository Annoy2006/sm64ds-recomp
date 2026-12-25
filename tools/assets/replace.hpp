// Replacing one of the game's models with a shape from another program (mesh.hpp), on the user's computer
// from their own ROM. The game keeps loading and animating its own model; what changes is what its display
// lists draw. Each display list the model draws is known by its identity (FNV-1a over its bytes, as the
// game sends them to the geometry engine); the game program swaps it for the replacement's commands when
// it comes (runtime/src/model_pack.cpp). The material (texture, shine, transparency) stays the game's,
// set by the game before each list; the replacement follows the matrix the original list used.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "bmd.hpp"
#include "mesh.hpp"

namespace assets {

uint64_t list_identity(const uint8_t* data, size_t size);

struct ListReplacement {
    uint64_t id = 0;
    uint32_t size = 0;            // bytes of the original list
    std::vector<uint32_t> words;  // the commands drawn instead (packed as in a display list); empty: nothing
};

struct ModelReplacement {
    std::vector<ListReplacement> lists;
    int triangles = 0;      // drawn by the replacement
    int dropped_parts = 0;  // repeated parts left out
    int dark_parts = 0;     // parts drawn dark (eyes)
    int hidden_lists = 0;   // further lists of the original that draw nothing now
    double scale = 1;       // from the new shape's units to the original's
    bool flipped = false;   // the triangles' corners in the other order (the other program's front side)
    std::vector<std::string> notes;
};

// The new shape in place of everything the model draws: it goes where the model's largest list was (its
// box: same middle, same largest side), with that list's matrix and material; the model's other lists draw
// nothing. Parts whose material is named like eyes ("eye", "auge") are drawn dark, without texture.
bool build_replacement(const Bmd& target, Mesh mesh, ModelReplacement& out, std::string& error);

// The file the game reads: "SMDL", version 1, count, then per list: identity (8 bytes), size, word count,
// words (all little-endian).
std::vector<uint8_t> encode_model_pack(const std::vector<ListReplacement>& lists);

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
