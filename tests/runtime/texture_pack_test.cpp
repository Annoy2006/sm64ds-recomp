// Replacement textures (texture_pack.hpp): pictures named after a texture's identity replace it in the
// texture cache and in what the processor's renderer draws, larger ones sampled at their size; the
// "seen" folder's pictures, put back unchanged, give the same picture.
#include <filesystem>
#include <fstream>

#include "gpu3d.hpp"
#include "png_codec.hpp"
#include "render3d_tex.hpp"
#include "test.hpp"
#include "texture_pack.hpp"

using namespace ds;
using namespace ds::tex3d;

namespace {

namespace fs = std::filesystem;

struct PackGuard {  // the pack is global: closed again whatever a test does
    ~PackGuard() { texture_pack_close(); }
};

fs::path fresh_dir(const char* name) {
    const fs::path p = fs::temp_directory_path() / ("sm64ds_texpack_" + std::string(name));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

void write_png_file(const fs::path& p, const std::vector<uint32_t>& px, int w, int h) {
    const std::vector<uint8_t> png = image::encode_png(px.data(), w, h);
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}

std::string id_text(uint64_t id) {
    char b[17];
    std::snprintf(b, sizeof b, "%016llx", static_cast<unsigned long long>(id));
    return b;
}

// VRAM with a 16-color 8x8 texture at 0x800 (texel i: color i % 16) and its palette at slot 2.
struct Vram {
    std::vector<uint8_t> texture = std::vector<uint8_t>(512 * 1024, 0), palette = std::vector<uint8_t>(96 * 1024, 0);
    uint32_t tp = 0, pltt = 2;
    Vram(bool color0 = false) {
        for (uint32_t j = 0; j < 32; ++j) texture[0x800 + j] = static_cast<uint8_t>(((2 * j) % 16) | (((2 * j + 1) % 16) << 4));
        for (uint32_t k = 0; k < 16; ++k) {
            const uint16_t c = static_cast<uint16_t>(k | ((15 - k) << 5) | ((k * 2) << 10));
            palette[pltt * 16 + 2 * k] = static_cast<uint8_t>(c);
            palette[pltt * 16 + 2 * k + 1] = static_cast<uint8_t>(c >> 8);
        }
        tp = (0x800u >> 3) | (3u << 26) | (color0 ? 1u << 29 : 0) | 0x30000u;  // 8x8, repeat
    }
    Texture texture_of() const { return Texture::of(texture, palette, tp, pltt); }
};

uint32_t rgb6_of(uint32_t argb) {
    auto c6 = [](uint32_t v) {
        const uint32_t c5 = (v * 31 + 127) / 255;
        return ((c5 << 3) | (c5 >> 2)) == v ? expand6(c5) : (v * 63 + 127) / 255;
    };
    return c6((argb >> 16) & 255) | (c6((argb >> 8) & 255) << 8) | (c6(argb & 255) << 16);
}

}  // namespace

TEST(texture_pack_convert_sizes_and_alpha) {
    const Vram v;
    const Texture t = v.texture_of();
    // 4 times as large: kept as it is, shift 2.
    std::vector<uint32_t> px(32 * 32);
    for (size_t i = 0; i < px.size(); ++i) px[i] = 0xFF000000u | static_cast<uint32_t>(i * 0x010203u & 0xFFFFFF);
    Replacement r = texture_pack_convert(px.data(), 32, 32, t);
    CHECK_EQ(r.shift, 2);
    CHECK_EQ(r.texels.size(), 32u * 32u);
    CHECK_EQ(r.texels[77] & 0xFFFFFFu, rgb6_of(px[77]));
    CHECK_EQ(r.texels[77] >> 24, 31u);
    // 3 times: scaled to 4 times; the same size: shift 0; smaller: up to the texture's size.
    std::vector<uint32_t> three(24 * 24, 0xFF336699u);
    r = texture_pack_convert(three.data(), 24, 24, t);
    CHECK_EQ(r.shift, 2);
    CHECK_EQ(r.texels.size(), 32u * 32u);
    CHECK_EQ(r.texels[500] & 0xFFFFFFu, rgb6_of(0xFF336699u));
    std::vector<uint32_t> small(4 * 4, 0xFF336699u);
    r = texture_pack_convert(small.data(), 4, 4, t);
    CHECK_EQ(r.shift, 0);
    CHECK_EQ(r.texels.size(), 64u);
    // Alpha: on or off for a 16-color texture, in steps for A5I3.
    std::vector<uint32_t> half(8 * 8, 0x80FFFFFFu);
    half[1] = 0x7FFFFFFFu;
    r = texture_pack_convert(half.data(), 8, 8, t);
    CHECK_EQ(r.texels[0] >> 24, 31u);
    CHECK_EQ(r.texels[1] >> 24, 0u);
    Texture a5 = t;
    a5.format = 6;
    r = texture_pack_convert(half.data(), 8, 8, a5);
    CHECK_EQ(r.texels[0] >> 24, 16u);
    // Too large in the end: at most 1024 a side.
    Texture big = t;
    big.w = 512;
    big.h = 64;
    std::vector<uint32_t> huge(4096 * 512, 0xFF000000u);
    r = texture_pack_convert(huge.data(), 4096, 512, big);
    CHECK_EQ(r.shift, 1);
}

TEST(texture_pack_replaces_in_cache_and_reloads) {
    PackGuard guard;
    const fs::path dir = fresh_dir("cache"), pack = dir / "ersetzen", seen = dir / "gesehen";
    fs::create_directories(pack / "unter");
    const Vram v;
    const Texture t = v.texture_of();
    const uint64_t id = identity(t);
    // A picture twice as large, green, in a subfolder; a picture for another texture, and junk.
    write_png_file(pack / "unter" / ("koerper__" + id_text(id) + ".png"), std::vector<uint32_t>(16 * 16, 0xFF00FF00u), 16, 16);
    write_png_file(pack / ("anders__" + id_text(id ^ 1) + ".png"), std::vector<uint32_t>(8 * 8, 0xFFFF0000u), 8, 8);
    std::ofstream(pack / ("kaputt__" + id_text(id ^ 2) + ".png")) << "kein png";
    CHECK_EQ(texture_pack_open(pack, seen), 3);
    CHECK(texture_pack_active());
    TexCache cache;
    int shift = -1;
    const uint32_t* texels = cache.get(t, shift);
    CHECK_EQ(shift, 1);
    CHECK_EQ(texels[0] & 0xFFFFFFu, rgb6_of(0xFF00FF00u));
    // The seen folder has the texture as the game draws it, named for the replacement folder.
    const fs::path dumped = seen / ("8x8__" + id_text(id) + ".png");
    CHECK(fs::exists(dumped));
    // The picture removed, F5: the texture as it is again.
    fs::remove(pack / "unter" / ("koerper__" + id_text(id) + ".png"));
    const uint32_t generation = texture_pack_generation();
    CHECK_EQ(texture_pack_reload(), 2);
    CHECK(texture_pack_generation() != generation);
    cache.next_frame();
    texels = cache.get(t, shift);
    CHECK_EQ(shift, 0);
    int a = 0;
    CHECK_EQ(texels[5], rgb6(t.fetch(5, 0, a)) | (31u << 24));
    // The seen picture put back unchanged: the same texels as without it.
    std::vector<uint32_t> native(texels, texels + 64);
    fs::copy_file(dumped, pack / dumped.filename());
    texture_pack_reload();
    cache.next_frame();
    texels = cache.get(t, shift);
    CHECK_EQ(shift, 0);
    for (size_t i = 0; i < 64; ++i)
        if (texels[i] != native[i]) {
            CHECK_EQ(texels[i], native[i]);
            break;
        }
    // A broken picture: the texture stays as it is.
    Vram other;
    texture_pack_close();
    CHECK(!texture_pack_active());
    fs::remove_all(dir);
}

TEST(texture_pack_seen_with_color0) {
    PackGuard guard;
    const fs::path dir = fresh_dir("color0"), pack = dir / "ersetzen", seen = dir / "gesehen";
    fs::create_directories(pack);
    const Vram v(true);
    const Texture t = v.texture_of();
    texture_pack_open(pack, seen);
    TexCache cache;
    int shift = 0;
    const uint32_t* texels = cache.get(t, shift);
    CHECK_EQ(texels[0] >> 24, 0u);  // color 0 transparent
    // Its picture, put back: transparent there too.
    const fs::path dumped = seen / ("8x8__" + id_text(identity(t)) + ".png");
    CHECK(fs::exists(dumped));
    fs::copy_file(dumped, pack / dumped.filename());
    texture_pack_reload();
    cache.next_frame();
    texels = cache.get(t, shift);
    CHECK_EQ(texels[0] >> 24, 0u);
    CHECK_EQ(texels[1] >> 24, 31u);
    texture_pack_close();
    fs::remove_all(dir);
}

TEST(texture_pack_drawn_by_the_processor) {
    PackGuard guard;
    const fs::path dir = fresh_dir("draw"), pack = dir / "ersetzen";
    fs::create_directories(pack);
    Vram v;
    // A picture 4 times as large: left half red, right half blue (in its 32 x 32 texels).
    std::vector<uint32_t> px(32 * 32);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x) px[static_cast<size_t>(y) * 32 + x] = x < 16 ? 0xFFFF0000u : 0xFF0000FFu;
    const uint64_t id = identity(v.texture_of());
    write_png_file(pack / ("bild__" + id_text(id) + ".png"), px, 32, 32);
    RenderInput in;
    in.texture = v.texture;
    in.palette = v.palette;
    in.disp3dcnt = 1;
    in.clear_depth = 0x7FFF;
    Polygon3D p;
    p.count = 4;
    auto vtx = [](int x, int y, int s, int t) {
        Vertex3D q;
        q.x = x;
        q.y = y;
        q.xf = x << 8;
        q.yf = y << 8;
        q.z = 0x1000;
        q.w = 0x1000;
        q.r = q.g = q.b = 511;
        q.s = s;
        q.t = t;
        return q;
    };
    // 64 x 64 pixels over the texture's 8 x 8 texels (decal, so the texel color is the pixel color).
    p.v[0] = vtx(0, 0, 0, 0);
    p.v[1] = vtx(64, 0, 8 * 16, 0);
    p.v[2] = vtx(64, 64, 8 * 16, 8 * 16);
    p.v[3] = vtx(0, 64, 0, 8 * 16);
    p.attr = (1u << 4) | (31u << 16) | 0xC0u;
    p.texparam = v.tp;
    p.pltt = v.pltt;
    in.polygons.push_back(p);
    std::vector<uint32_t> before(256 * 192), after(256 * 192);
    render3d(in, 1, before.data());
    texture_pack_open(pack, {});
    render3d(in, 1, after.data());
    const uint32_t red = rgb6_of(0xFFFF0000u), blue = rgb6_of(0xFF0000FFu);
    CHECK_EQ(after[static_cast<size_t>(10) * 256 + 10] & 0xFFFFFFu, red);
    CHECK_EQ(after[static_cast<size_t>(10) * 256 + 50] & 0xFFFFFFu, blue);
    // The edge between them where the picture has it: texel 16 of 32 at pixel 32.
    CHECK_EQ(after[static_cast<size_t>(10) * 256 + 31] & 0xFFFFFFu, red);
    CHECK_EQ(after[static_cast<size_t>(10) * 256 + 32] & 0xFFFFFFu, blue);
    CHECK(before[static_cast<size_t>(10) * 256 + 10] != after[static_cast<size_t>(10) * 256 + 10]);
    // At 2x the same.
    std::vector<uint32_t> big(512 * 384);
    render3d(in, 2, big.data());
    CHECK_EQ(big[static_cast<size_t>(20) * 512 + 63] & 0xFFFFFFu, red);
    CHECK_EQ(big[static_cast<size_t>(20) * 512 + 64] & 0xFFFFFFu, blue);
    texture_pack_close();
    fs::remove_all(dir);
}
