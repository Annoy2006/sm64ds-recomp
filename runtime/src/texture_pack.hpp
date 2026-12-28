// Replacement textures: pictures the user put into a folder (with subfolders), each named after the
// identity of the texture it replaces (tex3d::identity, "anything__0123456789abcdef.png", as the exporter
// and the "seen" folder name them). The texture cache (render3d_tex.hpp) asks for one whenever it decodes
// a texture; the picture may be larger than the texture (2, 4, 8 or 16 times, at most 1024 x 1024).
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <vector>

namespace ds::tex3d {

struct Texture;

struct Replacement {
    int shift = 0;                 // the texels are (w << shift) x (h << shift)
    std::vector<uint32_t> texels;  // as Texture::sample() gives them: rgb6, alpha (0-31) in bits 24-28
};

// Pictures from `folder` ("" or missing: none); with `seen` not empty, each texture the game draws is
// written there once (named for the folder of replacements). Returns the number of pictures found.
int texture_pack_open(const std::filesystem::path& folder, const std::filesystem::path& seen);
// Looks through the folder again (after a picture changed); textures in use are looked up anew.
int texture_pack_reload();
// Off: nothing to look up or write (the cache skips the identity then).
bool texture_pack_active();
// Changes with each reload; the cache decodes its textures again when it does.
uint32_t texture_pack_generation();
// For the texture `t` with identity `id`: its replacement or null; writes it to the "seen" folder.
std::shared_ptr<const Replacement> texture_pack_find(const Texture& t, uint64_t id);
void texture_pack_close();

// The pictures replacement models bring along (model_pack.hpp). A polygon draws one when its PLTT_BASE
// carries kHostTextureMark in bits 24-31 and the picture's number in bits 13-23 (no game writes those
// bits); its TEXIMAGE_PARAM gives the size the picture was made for. Set while nothing draws; the texture
// cache takes them anew when the generation changes.
constexpr uint32_t kHostTextureMark = 0xC5000000u;
void host_textures_set(std::vector<std::shared_ptr<const Replacement>> pictures);
std::shared_ptr<const Replacement> host_texture(uint32_t number);
uint32_t host_textures_generation();

// The picture (0xAARRGGBB, `width` x `height`) as texels for `t`: scaled to t's size times a power of
// two near the picture's, alpha as t's format has it (a few levels for A3I5/A5I3, else on or off).
Replacement texture_pack_convert(const uint32_t* pixels, int width, int height, const Texture& t);

}  // namespace ds::tex3d
