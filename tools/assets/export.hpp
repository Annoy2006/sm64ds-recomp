// Exports Super Mario 64 DS's pictures from the user's own extracted ROM (dsd's files/ folder) into PNG
// files, on the user's computer: every texture of every model, the models as OBJ files for Blender, and
// the 2D graphics (tile sets with their palettes and screens: the level maps of the touch screen, menus,
// title pictures). Texture file names carry the texture's identity (tex3d::identity), so that an edited
// copy can replace it in the game.
#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "bmd.hpp"

namespace assets {

namespace fs = std::filesystem;
using Say = std::function<void(const std::string&)>;

struct Picture {
    int width = 0, height = 0;
    std::vector<uint32_t> pixels;  // 0xAARRGGBB
};

// A texture of a model with one of its palettes (kNone for none), decoded as the DS draws it, and its
// identity. False, with the reason in `error`, if the model's bytes do not hold it.
bool decode_texture(const Bmd& m, uint32_t texture, uint32_t palette, bool color0, Picture& out, uint64_t& id,
                    std::string& error);

// The model in its rest pose as an OBJ file (with `mtl` as its material library); `texture_file` names
// each material's PNG ("" for none). Positions in the DS's units (1.0 = 4096, times 2^scale_shift).
std::string model_obj(const Bmd& m, const std::string& mtl, const std::vector<std::string>& texture_file,
                      std::string& mtl_text, std::vector<std::string>& notes);

// A matrix of the rest pose, in row vectors as the DS has them (v' = v * M): rows 0-2 the turn and scale,
// row 3 the place.
struct M43 {
    double m[4][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {0, 0, 0}};
};
M43 concat(const M43& a, const M43& b);  // a, then b
// The model's transforms in its rest pose, indexed as the transform map's entries: the bones (each times
// its parents), then the weighted matrices, which are identities there.
std::vector<M43> rest_pose(const Bmd& m);
// What a billboard bone's matrix becomes (func_02044534 without a model matrix).
M43 facing(const M43& a);

// How many parameter words a geometry command takes (0 for unknown ones).
int gx_param_count(uint8_t command);
// The texture matrix a material sets in the "texture coordinates" mode (ModelComponents::func_02044b30):
// (s, t) = (raw s, raw t, 1, 1) times tm, in 1/16 texel; the identity in the other modes.
void texture_matrix(const BmdMaterial& mat, int tw, int th, double tm[4][2]);

// 2D: a palette (15-bit colors), tiles (4 or 8 bits per pixel), a text screen (16-bit entries: tile,
// flips, palette); color 0 of a palette is transparent.
Picture draw_screen(const std::vector<uint8_t>& tiles, const std::vector<uint8_t>& palette,
                    const std::vector<uint8_t>& screen, int bpp);
Picture draw_tiles(const std::vector<uint8_t>& tiles, const std::vector<uint8_t>& palette, int bpp);  // 16 tiles a row
Picture draw_palette(const std::vector<uint8_t>& palette);  // 16 colors a row, 8 x 8 pixels each

bool write_picture(const fs::path& file, const Picture& p);

// A file of the extracted ROM: on its own, or in a NARC archive (then its path goes on below the archive's,
// as if the archive were a folder).
struct RomFile {
    fs::path path;
    std::shared_ptr<const std::vector<uint8_t>> archive;  // set: a file in it
    uint32_t offset = 0, size = 0;
    bool unnamed = false;  // the archive has no names ("0000.bin"): its files may be anything
    std::vector<uint8_t> bytes() const;
};

// All files below `files`, those in NARC archives too, sorted by path; `archives` gets one line about
// each archive (how many files, or why it was left out).
std::vector<RomFile> rom_files(const fs::path& files, std::vector<std::string>& archives);

struct ExportResult {
    int models = 0, textures = 0, objs = 0, screens = 0, sheets = 0, palettes = 0, failed = 0;
    std::vector<std::string> problems;
};

// Everything below `files` (dsd's files/ folder of the extracted ROM) into `out` (emptied first):
// out/3d/<folder>/<model>/ (textures, model.obj, model.mtl), out/2d/<folder>/, out/uebersicht.txt.
ExportResult export_all(const fs::path& files, const fs::path& out, const Say& say);

}  // namespace assets
