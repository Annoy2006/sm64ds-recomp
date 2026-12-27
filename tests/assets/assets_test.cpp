// Tests of the picture export: PNG, LZ77, the model reader, texture decoding and identity (the same in the
// export and in VRAM), the OBJ, the 2D pictures and the whole export on made-up files.
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include "bmd.hpp"
#include "export.hpp"
#include "lz.hpp"
#include "mesh.hpp"
#include "narc.hpp"
#include "png_codec.hpp"
#include "replace.hpp"
#include "render3d_tex.hpp"
#include "test.hpp"
#include "tool_lang.hpp"

#include "png_vectors.inc"

namespace {

namespace fs = std::filesystem;

void put16(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    if (b.size() < at + 2) b.resize(at + 2);
    b[at] = static_cast<uint8_t>(v);
    b[at + 1] = static_cast<uint8_t>(v >> 8);
}
void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
    put16(b, at, v & 0xFFFF);
    put16(b, at + 2, v >> 16);
}
size_t append(std::vector<uint8_t>& b, const std::vector<uint8_t>& data, size_t align = 4) {
    while (b.size() % align) b.push_back(0);
    const size_t at = b.size();
    b.insert(b.end(), data.begin(), data.end());
    return at;
}
size_t append_str(std::vector<uint8_t>& b, const std::string& s) {
    std::vector<uint8_t> d(s.begin(), s.end());
    d.push_back(0);
    return append(b, d, 1);
}

// Geometry commands packed four to a word, then their parameters.
std::vector<uint8_t> pack_commands(const std::vector<std::pair<uint8_t, std::vector<uint32_t>>>& cmds) {
    std::vector<uint8_t> out;
    for (size_t i = 0; i < cmds.size(); i += 4) {
        uint32_t w = 0;
        for (size_t k = 0; k < 4 && i + k < cmds.size(); ++k) w |= uint32_t{cmds[i + k].first} << (8 * k);
        put32(out, out.size(), w);
        for (size_t k = 0; k < 4 && i + k < cmds.size(); ++k)
            for (const uint32_t p : cmds[i + k].second) put32(out, out.size(), p);
    }
    return out;
}

uint32_t vtx_xy(int16_t a, int16_t b) { return static_cast<uint16_t>(a) | (static_cast<uint32_t>(static_cast<uint16_t>(b)) << 16); }

struct ModelSpec {
    uint32_t format = 3;
    int w = 8, h = 8;
    std::vector<uint8_t> texels, index;  // index: the block indices of format 5
    std::vector<uint8_t> palette;
    uint32_t teximage = 0;
    bool second_palette = false;
    uint16_t bone_flags = 0;  // of bone 0: 1 = billboard
    bool hidden = false;      // the material's bit 31
};

// A model: bone 0 (scale 2, moved by 1 on x) with bone 1 (moved by 1 on y) below it; bone 0 draws one
// triangle with the material, through matrix slot 0 = bone 1.
std::vector<uint8_t> make_bmd(const ModelSpec& s) {
    std::vector<uint8_t> b(0x40, 0);
    b[0] = 0;  // scale shift
    const size_t bones = b.size();
    b.resize(bones + 2 * 0x40, 0);
    const size_t n_root = append_str(b, "root"), n_arm = append_str(b, "arm");
    const size_t mats0 = append(b, {0}, 1), lists0 = append(b, {0}, 1);
    // bone 0
    put16(b, bones + 0, 0);
    put32(b, bones + 4, static_cast<uint32_t>(n_root));
    put16(b, bones + 8, 0);
    put16(b, bones + 0xA, 1);
    put16(b, bones + 0xC, 0);
    for (int k = 0; k < 3; ++k) put32(b, bones + 0x10 + 4 * k, 0x2000);
    put32(b, bones + 0x24, 0x1000);
    put16(b, bones + 0x30, 1);
    put32(b, bones + 0x34, static_cast<uint32_t>(mats0));
    put32(b, bones + 0x38, static_cast<uint32_t>(lists0));
    put16(b, bones + 0x3C, s.bone_flags);
    // bone 1
    const size_t b1 = bones + 0x40;
    put16(b, b1 + 0, 1);
    put32(b, b1 + 4, static_cast<uint32_t>(n_arm));
    put16(b, b1 + 8, static_cast<uint16_t>(-1));
    for (int k = 0; k < 3; ++k) put32(b, b1 + 0x10 + 4 * k, 0x1000);
    put32(b, b1 + 0x28, 0x1000);
    put16(b, b1 + 0x3C, 0);
    // display list: a triangle with texture coordinates (texels times 16)
    const auto dl = pack_commands({{0x14, {0}},
                                   {0x40, {0}},
                                   {0x22, {vtx_xy(0, 0)}},
                                   {0x23, {vtx_xy(0, 0), 0}},
                                   {0x22, {vtx_xy(static_cast<int16_t>(s.w * 16), 0)}},
                                   {0x23, {vtx_xy(0x1000, 0), 0}},
                                   {0x22, {vtx_xy(0, static_cast<int16_t>(s.h * 16))}},
                                   {0x23, {vtx_xy(0, 0x1000), 0}},
                                   {0x41, {}}});
    const size_t dl_at = append(b, dl), tids = append(b, {0}, 1);
    const size_t list = append(b, std::vector<uint8_t>(0x10, 0));
    put32(b, list, 1);
    put32(b, list + 4, static_cast<uint32_t>(tids));
    put32(b, list + 8, static_cast<uint32_t>(dl.size()));
    put32(b, list + 0xC, static_cast<uint32_t>(dl_at));
    const size_t group = append(b, std::vector<uint8_t>(8, 0));
    put32(b, group, 1);
    put32(b, group + 4, static_cast<uint32_t>(list));
    std::vector<uint8_t> map;
    put16(map, 0, 1);  // transform 0: bone 1
    const size_t tmap = append(b, map);
    // texture, palettes, material
    std::vector<uint8_t> tdata = s.texels;
    tdata.insert(tdata.end(), s.index.begin(), s.index.end());
    const size_t tex_at = append(b, tdata), pal_at = append(b, s.palette);
    std::vector<uint8_t> pal2 = s.palette;
    for (auto& c : pal2) c ^= 0x5A;
    const size_t pal2_at = append(b, pal2);
    const size_t n_tex = append_str(b, "body"), n_pal = append_str(b, "body_pl"), n_pal2 = append_str(b, "body_red");
    const size_t n_mat = append_str(b, "skin"), n_mat2 = append_str(b, "skin red");
    const size_t tex = append(b, std::vector<uint8_t>(0x14, 0));
    put32(b, tex, static_cast<uint32_t>(n_tex));
    put32(b, tex + 4, static_cast<uint32_t>(tex_at));
    put32(b, tex + 8, static_cast<uint32_t>(s.texels.size()));
    put16(b, tex + 0xC, static_cast<uint32_t>(s.w));
    put16(b, tex + 0xE, static_cast<uint32_t>(s.h));
    put32(b, tex + 0x10, s.format << 26);
    const size_t pals = append(b, std::vector<uint8_t>(0x20, 0));
    put32(b, pals, static_cast<uint32_t>(n_pal));
    put32(b, pals + 4, static_cast<uint32_t>(pal_at));
    put32(b, pals + 8, static_cast<uint32_t>(s.palette.size()));
    put32(b, pals + 0x10, static_cast<uint32_t>(n_pal2));
    put32(b, pals + 0x14, static_cast<uint32_t>(pal2_at));
    put32(b, pals + 0x18, static_cast<uint32_t>(pal2.size()));
    const uint32_t nmats = s.second_palette ? 2 : 1;
    const size_t mats = append(b, std::vector<uint8_t>(0x30 * nmats, 0));
    for (uint32_t i = 0; i < nmats; ++i) {
        const size_t m = mats + 0x30 * i;
        put32(b, m, static_cast<uint32_t>(i ? n_mat2 : n_mat));
        put32(b, m + 4, 0);
        put32(b, m + 8, i);
        put32(b, m + 0xC, 0x1000);
        put32(b, m + 0x10, 0x1000);
        put32(b, m + 0x20, s.teximage);
        put32(b, m + 0x24, (31u << 16) | (s.hidden ? 0x80000000u : 0u));
        put32(b, m + 0x28, 0x7FFF);
    }
    put32(b, 0x04, 2);
    put32(b, 0x08, static_cast<uint32_t>(bones));
    put32(b, 0x0C, 1);
    put32(b, 0x10, static_cast<uint32_t>(group));
    put32(b, 0x14, 1);
    put32(b, 0x18, static_cast<uint32_t>(tex));
    put32(b, 0x1C, 2);
    put32(b, 0x20, static_cast<uint32_t>(pals));
    put32(b, 0x24, nmats);
    put32(b, 0x28, static_cast<uint32_t>(mats));
    put32(b, 0x2C, static_cast<uint32_t>(tmap));
    put32(b, 0x30, 0);
    return b;
}

std::vector<uint8_t> gray_palette16() {
    std::vector<uint8_t> p;
    for (uint32_t k = 0; k < 16; ++k) put16(p, p.size(), k | (k << 5) | (k << 10));
    return p;
}

std::vector<uint8_t> texels16(int w, int h) {  // index of texel i = i % 16
    std::vector<uint8_t> t(static_cast<size_t>(w * h / 2));
    for (size_t j = 0; j < t.size(); ++j) t[j] = static_cast<uint8_t>(((2 * j) % 16) | (((2 * j + 1) % 16) << 4));
    return t;
}

uint32_t argb_gray(uint32_t k, uint32_t a) {
    const uint32_t e = (k << 3) | (k >> 2);
    return (a << 24) | (e << 16) | (e << 8) | e;
}

// The identity of the same texture placed in VRAM as the game would: texels at `addr`, palette at the
// palette slot `pltt`.
uint64_t identity_in_vram(const ModelSpec& s, uint32_t addr, uint32_t pltt, bool color0) {
    std::vector<uint8_t> image(0x80000, 0xEE), palette(0x18000, 0xCC);
    std::copy(s.texels.begin(), s.texels.end(), image.begin() + addr);
    if (s.format == 5) {
        const uint32_t idx = 0x20000 + ((addr & 0x1FFFF) >> 1) + (addr >= 0x40000 ? 0x10000 : 0);
        std::copy(s.index.begin(), s.index.end(), image.begin() + idx);
    }
    const uint32_t base = s.format == 2 ? pltt * 8 : pltt * 16;
    std::copy(s.palette.begin(), s.palette.end(), palette.begin() + base);
    auto lg = [](int v) {
        uint32_t n = 0;
        while ((8 << n) < v) ++n;
        return n;
    };
    const uint32_t tp = (s.format << 26) | (lg(s.w) << 20) | (lg(s.h) << 23) | (color0 ? 1u << 29 : 0) | ((addr >> 3) & 0xFFFF) |
                        (1u << 16) | (1u << 17);  // repeat bits do not change what a texture is
    return ds::tex3d::identity(ds::tex3d::Texture::of(image, palette, tp, pltt));
}

// A NARC archive with the files (paths with folders) and, with names, its name tables; the files get
// their numbers folder by folder, as a ROM's do.
std::vector<uint8_t> make_narc(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files, bool names) {
    struct Dir {
        std::string path;
        int parent = -1;
        std::vector<size_t> files;
        std::vector<int> subdirs;
    };
    std::vector<Dir> dirs(1);
    auto dir_of = [&](const std::string& path) {
        int d = 0;
        size_t start = 0;
        for (size_t slash; (slash = path.find('/', start)) != std::string::npos; start = slash + 1) {
            const std::string sub = path.substr(0, slash);
            int found = -1;
            for (const int c : dirs[static_cast<size_t>(d)].subdirs)
                if (dirs[static_cast<size_t>(c)].path == sub) found = c;
            if (found < 0) {
                found = static_cast<int>(dirs.size());
                dirs.push_back({sub, d, {}, {}});
                dirs[static_cast<size_t>(d)].subdirs.push_back(found);
            }
            d = found;
        }
        return d;
    };
    for (size_t i = 0; i < files.size(); ++i) dirs[static_cast<size_t>(dir_of(files[i].first))].files.push_back(i);
    std::vector<size_t> order;  // file numbers: folder by folder
    std::vector<uint16_t> first(dirs.size());
    for (size_t d = 0; d < dirs.size(); ++d) {
        first[d] = static_cast<uint16_t>(order.size());
        for (const size_t f : dirs[d].files) order.push_back(f);
    }
    std::vector<uint8_t> fnt;
    if (names) {
        fnt.resize(dirs.size() * 8);
        for (size_t d = 0; d < dirs.size(); ++d) {
            put32(fnt, d * 8, static_cast<uint32_t>(fnt.size()));
            put16(fnt, d * 8 + 4, first[d]);
            put16(fnt, d * 8 + 6, d == 0 ? static_cast<uint32_t>(dirs.size()) : 0xF000u + static_cast<uint32_t>(dirs[d].parent));
            auto leaf = [](const std::string& p) { return p.substr(p.rfind('/') + 1); };
            for (const size_t f : dirs[d].files) {
                const std::string n = leaf(files[f].first);
                fnt.push_back(static_cast<uint8_t>(n.size()));
                fnt.insert(fnt.end(), n.begin(), n.end());
            }
            for (const int c : dirs[d].subdirs) {
                const std::string n = leaf(dirs[static_cast<size_t>(c)].path);
                fnt.push_back(static_cast<uint8_t>(0x80 | n.size()));
                fnt.insert(fnt.end(), n.begin(), n.end());
                fnt.push_back(static_cast<uint8_t>(c));
                fnt.push_back(0xF0);
            }
            fnt.push_back(0);
        }
    } else {
        fnt = {8, 0, 0, 0, 0, 0, 1, 0, 0};
    }
    while (fnt.size() % 4) fnt.push_back(0);
    std::vector<uint8_t> img, fat;
    for (size_t k = 0; k < order.size(); ++k) {
        const size_t at = append(img, files[order[k]].second);
        put32(fat, k * 8, static_cast<uint32_t>(at));
        put32(fat, k * 8 + 4, static_cast<uint32_t>(at + files[order[k]].second.size()));
    }
    while (img.size() % 4) img.push_back(0);
    std::vector<uint8_t> b = {'N', 'A', 'R', 'C', 0xFE, 0xFF, 0, 1, 0, 0, 0, 0, 0x10, 0, 3, 0};
    auto block = [&](const char* magic, const std::vector<uint8_t>& head, const std::vector<uint8_t>& body) {
        const size_t at = b.size();
        b.insert(b.end(), magic, magic + 4);
        put32(b, at + 4, static_cast<uint32_t>(8 + head.size() + body.size()));
        b.insert(b.end(), head.begin(), head.end());
        b.insert(b.end(), body.begin(), body.end());
    };
    std::vector<uint8_t> count;
    put16(count, 0, static_cast<uint32_t>(order.size()));
    put16(count, 2, 0);
    block("BTAF", count, fat);
    block("BTNF", {}, fnt);
    block("GMIF", {}, img);
    put32(b, 8, static_cast<uint32_t>(b.size()));
    return b;
}

fs::path temp_dir(const char* name) {
    const fs::path p = fs::temp_directory_path() / ("sm64ds_assets_test_" + std::string(name));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

void write_file(const fs::path& p, const std::vector<uint8_t>& d) {
    fs::create_directories(p.parent_path());
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(d.data()), static_cast<std::streamsize>(d.size()));
}

std::vector<uint8_t> read_all(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST(png_reads_files_from_other_programs) {
    for (const PngVector& v : png_vectors()) {
        ds::image::Image img;
        std::string error;
        const bool ok = ds::image::decode_png(v.file.data(), v.file.size(), img, error);
        if (!ok) std::printf("  %s: %s\n", v.name, error.c_str());
        CHECK(ok);
        CHECK_EQ(img.width, v.w);
        CHECK_EQ(img.height, v.h);
        if (img.pixels.size() != v.pixels.size()) {
            CHECK(false);
            continue;
        }
        for (size_t i = 0; i < v.pixels.size(); ++i)
            if (img.pixels[i] != v.pixels[i]) {
                std::printf("  %s: pixel %zu\n", v.name, i);
                CHECK_EQ(img.pixels[i], v.pixels[i]);
                break;
            }
    }
}

TEST(png_round_trip) {
    for (const bool with_alpha : {false, true}) {
        const int w = 37, h = 23;
        std::vector<uint32_t> px(static_cast<size_t>(w * h));
        uint32_t seed = 12345;
        for (size_t i = 0; i < px.size(); ++i) {
            seed = seed * 1103515245u + 12345u;
            const uint32_t a = with_alpha ? (seed >> 24) : 0xFF;
            px[i] = (a << 24) | ((i % 7 < 4) ? 0x204080u * static_cast<uint32_t>(i % 5) : (seed & 0xFFFFFF));
        }
        const std::vector<uint8_t> file = ds::image::encode_png(px.data(), w, h);
        ds::image::Image img;
        std::string error;
        CHECK(ds::image::decode_png(file.data(), file.size(), img, error));
        CHECK_EQ(img.width, w);
        CHECK_EQ(img.height, h);
        CHECK(img.pixels == px);
    }
    // Broken files fail with a reason, never crash.
    const int w = 16, h = 16;
    std::vector<uint32_t> px(256, 0xFF336699u);
    std::vector<uint8_t> file = ds::image::encode_png(px.data(), w, h);
    for (size_t cut = 0; cut + 12 < file.size(); cut += 7) {  // a missing IEND alone is forgiven
        ds::image::Image img;
        std::string error;
        std::vector<uint8_t> part(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(cut));
        CHECK(!ds::image::decode_png(part.data(), part.size(), img, error));
        CHECK(!error.empty());
    }
}

TEST(deflate_round_trip) {
    std::vector<uint8_t> data;
    uint32_t seed = 7;
    for (int i = 0; i < 200000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        data.push_back(i % 3000 < 1500 ? static_cast<uint8_t>(i % 61) : static_cast<uint8_t>(seed >> 24));
    }
    const std::vector<uint8_t> z = ds::image::deflate_zlib(data.data(), data.size());
    CHECK(z.size() < data.size());
    std::vector<uint8_t> back;
    CHECK(ds::image::inflate_zlib(z.data(), z.size(), back, data.size()));
    CHECK(back == data);
    // A limit smaller than the data stops it.
    std::vector<uint8_t> small;
    CHECK(!ds::image::inflate_zlib(z.data(), z.size(), small, 1000));
}

TEST(lz77_files) {
    std::vector<uint8_t> data;
    for (int i = 0; i < 5000; ++i) data.push_back(static_cast<uint8_t>((i * i) % 13 + (i / 100)));
    const std::vector<uint8_t> packed = assets::lz_pack(data.data(), data.size());
    CHECK(packed.size() < data.size());
    std::vector<uint8_t> out;
    size_t used = 0;
    CHECK(assets::lz_unpack(packed.data(), packed.size(), out, &used));
    CHECK(out == data);
    CHECK(used <= packed.size());
    // With the tag, as the model files.
    std::vector<uint8_t> tagged = {'L', 'Z', '7', '7'};
    tagged.insert(tagged.end(), packed.begin(), packed.end());
    bool was = false;
    CHECK(assets::unpack_file(tagged, false, &was) == data);
    CHECK(was);
    // Bare, as 2D graphics: only when asked.
    CHECK(assets::unpack_file(packed, true, &was) == data);
    CHECK(was);
    CHECK(assets::unpack_file(packed, false, &was) == packed);
    CHECK(!was);
    // Data that only starts like a stream stays as it is.
    std::vector<uint8_t> plain = {0x10, 0x00, 0x01, 0x00, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    CHECK(assets::unpack_file(plain, true, &was) == plain);
    CHECK(!was);
    // Cut short: not unpacked.
    std::vector<uint8_t> cut(packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(packed.size() / 2));
    CHECK(!assets::lz_unpack(cut.data(), cut.size(), out));
}

TEST(bmd_parse_and_texture) {
    ModelSpec s;
    s.texels = texels16(8, 8);
    s.palette = gray_palette16();
    s.teximage = 1u << 29;  // color 0 transparent
    assets::Bmd m;
    std::string error;
    CHECK(assets::parse_bmd(make_bmd(s), m, error));
    CHECK_EQ(m.bones.size(), 2u);
    CHECK(m.bones[0].name == "root");
    CHECK(m.bones[1].name == "arm");
    CHECK_EQ(m.textures.size(), 1u);
    CHECK(m.textures[0].name == "body");
    CHECK_EQ(m.textures[0].format(), 3u);
    CHECK_EQ(m.palettes.size(), 2u);
    CHECK_EQ(m.materials.size(), 1u);
    CHECK_EQ(m.groups.size(), 1u);
    CHECK_EQ(m.transform(0), 1u);
    assets::Picture pic;
    uint64_t id = 0;
    CHECK(assets::decode_texture(m, 0, 0, true, pic, id, error));
    CHECK_EQ(pic.width, 8);
    CHECK_EQ(pic.height, 8);
    for (int i = 0; i < 64; ++i) {
        const uint32_t k = static_cast<uint32_t>(i % 16);
        CHECK_EQ(pic.pixels[static_cast<size_t>(i)], argb_gray(k, k == 0 ? 0 : 255));
    }
    // The same texture anywhere in VRAM has the same identity; another palette or color-0 setting not.
    CHECK_EQ(identity_in_vram(s, 0x1000, 0x40, true), id);
    CHECK_EQ(identity_in_vram(s, 0x5A8, 0x3, true), id);
    CHECK(identity_in_vram(s, 0x1000, 0x40, false) != id);
    uint64_t id2 = 0;
    CHECK(assets::decode_texture(m, 0, 1, true, pic, id2, error));
    CHECK(id2 != id);
    // Damaged models are refused.
    std::vector<uint8_t> bad = make_bmd(s);
    put32(bad, 0x18, 0x7FFFFFF0);
    CHECK(!assets::parse_bmd(bad, m, error));
    CHECK(!error.empty());
    CHECK(!assets::parse_bmd(std::vector<uint8_t>(16, 0), m, error));
}

TEST(compressed_texture_identity) {
    // 8 x 8 in 4 x 4 blocks: block 0 mode 2 (four colors), 1 mode 0 (color 3 transparent), 2 mode 1
    // (half way), 3 mode 3 (5:3).
    ModelSpec s;
    s.format = 5;
    for (int b = 0; b < 4; ++b) {
        const uint32_t bits = 0xE4E4E4E4u;  // texels 0,1,2,3 in each row
        put32(s.texels, s.texels.size(), bits);
    }
    const uint16_t info[4] = {static_cast<uint16_t>((2 << 14) | 0), static_cast<uint16_t>((0 << 14) | 2),
                              static_cast<uint16_t>((1 << 14) | 4), static_cast<uint16_t>((3 << 14) | 6)};
    for (const uint16_t i : info) put16(s.index, s.index.size(), i);
    for (uint32_t k = 0; k < 32; ++k) put16(s.palette, s.palette.size(), ((k * 3) & 31) | ((31 - k) << 5) | ((k * 7 % 32) << 10));
    assets::Bmd m;
    std::string error;
    CHECK(assets::parse_bmd(make_bmd(s), m, error));
    assets::Picture pic;
    uint64_t id = 0;
    CHECK(assets::decode_texture(m, 0, 0, false, pic, id, error));
    auto color = [&](uint32_t entry) {
        const uint16_t c = static_cast<uint16_t>(s.palette[2 * entry] | (s.palette[2 * entry + 1] << 8));
        return c;
    };
    auto argb = [](uint16_t c, uint32_t a) {
        auto e = [](uint32_t v) { return (v << 3) | (v >> 2); };
        return (a << 24) | (e(c & 31) << 16) | (e((c >> 5) & 31) << 8) | e((c >> 10) & 31);
    };
    // Block 0 (top left), mode 2: texel 3 is the fourth color.
    CHECK_EQ(pic.pixels[3], argb(color(3), 255));
    // Block 1 (top right), mode 0, colors from entry 4: texel 3 transparent, texel 2 the third color.
    CHECK_EQ(pic.pixels[4 + 3] >> 24, 0u);
    CHECK_EQ(pic.pixels[4 + 2], argb(color(4 + 2), 255));
    // Block 2 (bottom left), mode 1 from entry 8: texel 2 halfway between the first two.
    CHECK_EQ(pic.pixels[4 * 8 + 2], argb(ds::tex3d::mix5(color(8), color(9), 1, 1), 255));
    CHECK_EQ(identity_in_vram(s, 0x100, 0x10, false), id);
    CHECK_EQ(identity_in_vram(s, 0x40100, 0x10, false), id);  // in slot 2 its indices lie at 0x30000 + ...
}

TEST(model_as_obj) {
    ModelSpec s;
    s.texels = texels16(8, 8);
    s.palette = gray_palette16();
    assets::Bmd m;
    std::string error;
    CHECK(assets::parse_bmd(make_bmd(s), m, error));
    std::string mtl;
    std::vector<std::string> notes;
    const std::string obj = assets::model_obj(m, "model.mtl", {"body__0.png"}, mtl, notes);
    std::istringstream in(obj);
    std::vector<std::string> v, vt, f;
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("v ", 0) == 0) v.push_back(line);
        if (line.rfind("vt ", 0) == 0) vt.push_back(line);
        if (line.rfind("f ", 0) == 0) f.push_back(line);
    }
    // Bone 1 (moved up 1) below bone 0 (scale 2, moved right 1): (0,0,0) -> (1,2,0), (1,0,0) -> (3,2,0),
    // (0,1,0) -> (1,4,0).
    CHECK_EQ(v.size(), 3u);
    if (v.size() == 3) {
        CHECK(v[0] == "v 1.000000 2.000000 0.000000");
        CHECK(v[1] == "v 3.000000 2.000000 0.000000");
        CHECK(v[2] == "v 1.000000 4.000000 0.000000");
    }
    CHECK_EQ(vt.size(), 3u);
    if (vt.size() == 3) {
        CHECK(vt[0] == "vt 0.000000 1.000000");
        CHECK(vt[1] == "vt 1.000000 1.000000");
        CHECK(vt[2] == "vt 0.000000 0.000000");
    }
    CHECK_EQ(f.size(), 1u);
    if (!f.empty()) CHECK(f[0] == "f 1/1 2/2 3/3");
    CHECK(obj.find("mtllib model.mtl") != std::string::npos);
    CHECK(obj.find("usemtl skin") != std::string::npos);
    CHECK(obj.find("o root") != std::string::npos);
    CHECK(mtl.find("newmtl skin") != std::string::npos);
    CHECK(mtl.find("map_Kd body__0.png") != std::string::npos);
    CHECK(notes.empty());

    // Bone 0 as a billboard: only the place of bone 1, (1,2,0), no scale and no turn.
    s.bone_flags = 1;
    CHECK(assets::parse_bmd(make_bmd(s), m, error));
    std::istringstream in2(assets::model_obj(m, "model.mtl", {"body__0.png"}, mtl, notes));
    v.clear();
    for (std::string line; std::getline(in2, line);)
        if (line.rfind("v ", 0) == 0) v.push_back(line);
    CHECK_EQ(v.size(), 3u);
    if (v.size() == 3) {
        CHECK(v[0] == "v 1.000000 2.000000 0.000000");
        CHECK(v[1] == "v 2.000000 2.000000 0.000000");
        CHECK(v[2] == "v 1.000000 3.000000 0.000000");
    }
    // A hidden material: the game does not draw it.
    s.bone_flags = 0;
    s.hidden = true;
    CHECK(assets::parse_bmd(make_bmd(s), m, error));
    const std::string hidden = assets::model_obj(m, "model.mtl", {"body__0.png"}, mtl, notes);
    CHECK(hidden.find("\nv ") == std::string::npos);
    CHECK(hidden.find("\nf ") == std::string::npos);
}

TEST(pictures_2d) {
    // Two 4-bit tiles: tile 0 all color 1, tile 1 color = x; palette 1 = red ramp.
    std::vector<uint8_t> tiles(64, 0x11);
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; x += 2) tiles[32 + y * 4 + x / 2] = static_cast<uint8_t>(x | ((x + 1) << 4));
    std::vector<uint8_t> pal(64, 0);
    for (uint32_t k = 0; k < 16; ++k) put16(pal, 32 + 2 * k, k * 2);  // palette 1: red
    put16(pal, 2, 0x7C00);                                            // palette 0 color 1: blue
    // A 32 x 24 screen: entry 0 tile 1 with palette 1 flipped; entry 1 tile 0 palette 0.
    std::vector<uint8_t> screen(32 * 24 * 2, 0);
    put16(screen, 0, 1 | 0x400 | (1u << 12));
    put16(screen, 2, 0);
    const assets::Picture p = assets::draw_screen(tiles, pal, screen, 4);
    CHECK_EQ(p.width, 256);
    CHECK_EQ(p.height, 192);
    auto red = [](uint32_t k) {
        const uint32_t c = k * 2;
        return 0xFF000000u | (((c << 3) | (c >> 2)) << 16);
    };
    CHECK_EQ(p.pixels[0], red(7));  // flipped: x 0 shows texel 7, color 7
    CHECK_EQ(p.pixels[7] >> 24, 0u);  // texel 0: transparent
    CHECK_EQ(p.pixels[8], 0xFF0000FFu);
    const assets::Picture sheet = assets::draw_tiles(tiles, pal, 4);
    CHECK_EQ(sheet.width, 128);
    CHECK_EQ(sheet.height, 8);
    CHECK_EQ(sheet.pixels[0], 0xFF0000FFu);
    CHECK_EQ(sheet.pixels[8 + 1] >> 24, 0xFFu);
    const assets::Picture sw = assets::draw_palette(pal);
    CHECK_EQ(sw.width, 128);
    CHECK_EQ(sw.height, 16);
    CHECK_EQ(sw.pixels[8], 0xFF0000FFu);
}

TEST(export_everything) {
    const fs::path base = temp_dir("export");
    const fs::path files = base / "files", out = base / "out";
    ModelSpec s;
    s.texels = texels16(8, 8);
    s.palette = gray_palette16();
    s.second_palette = true;
    std::vector<uint8_t> model = make_bmd(s), tagged = {'L', 'Z', '7', '7'};
    const std::vector<uint8_t> packed = assets::lz_pack(model.data(), model.size());
    tagged.insert(tagged.end(), packed.begin(), packed.end());
    write_file(files / "data" / "player" / "mario_model.bmd", tagged);
    write_file(files / "data" / "broken.bmd", {1, 2, 3});
    // 2D: a menu picture (ncg, ncl, nsc, the screen packed) and a level map (icg, icl, isc).
    std::vector<uint8_t> tiles(64, 0x11), pal(32, 0), screen(32 * 24 * 2, 0);
    put16(pal, 2, 0x001F);
    write_file(files / "data" / "menu" / "title_ncg.bin", tiles);
    write_file(files / "data" / "menu" / "title_ncl.bin", pal);
    write_file(files / "data" / "menu" / "title_nsc.bin", assets::lz_pack(screen.data(), screen.size()));
    write_file(files / "data" / "menu" / "lonely_ncg.bin", tiles);
    write_file(files / "data" / "menu" / "font_ncg.bin", tiles);
    write_file(files / "data" / "menu" / "font_ncl.bin", pal);
    write_file(files / "data" / "map" / "castle_icg.bin", assets::lz_pack(tiles.data(), tiles.size()));
    write_file(files / "data" / "map" / "castle_icl.bin", pal);
    std::vector<uint8_t> map_screen(32 * 32 * 2, 0);
    write_file(files / "data" / "map" / "castle_00_isc.bin", assets::lz_pack(map_screen.data(), map_screen.size()));
    // Archives: one with names (a model and 2D tiles), one without (a model and something else).
    ModelSpec plain;
    plain.texels = texels16(8, 8);
    plain.palette = gray_palette16();
    write_file(files / "ARCHIVE" / "arc0.narc",
               make_narc({{"data/enemy/kuribo.bmd", make_bmd(plain)}, {"data/menu/logo_ncg.bin", tiles}, {"data/menu/logo_ncl.bin", pal}}, true));
    write_file(files / "ARCHIVE" / "vs1.narc", make_narc({{"a", make_bmd(plain)}, {"b", {1, 2, 3, 4}}}, false));
    write_file(out / "old.png", {1});  // a former export goes
    std::vector<std::string> said;
    const assets::ExportResult r = assets::export_all(files, out, [&](const std::string& l) { said.push_back(l); });
    CHECK_EQ(r.models, 3);
    CHECK_EQ(r.textures, 4);  // one texture with two palettes, and one in each archive's model
    CHECK_EQ(r.objs, 3);
    CHECK_EQ(r.screens, 2);
    CHECK_EQ(r.sheets, 2);  // font and the archive's logo: tiles and palette without a screen
    CHECK(r.failed >= 1);  // broken.bmd
    CHECK(!fs::exists(out / "old.png"));
    const fs::path dir = out / "3d" / "data" / "player" / "mario_model";
    CHECK(fs::exists(dir / "mario_model.obj"));
    CHECK(fs::exists(dir / "mario_model.mtl"));
    int pngs = 0;
    bool with_palette_name = false;
    for (const auto& e : fs::directory_iterator(dir))
        if (e.path().extension() == ".png") {
            ++pngs;
            const std::string n = e.path().filename().string();
            with_palette_name |= n.find("body@body_red__") == 0;
            CHECK(n.find("__") != std::string::npos);
            CHECK_EQ(n.size() - n.find("__"), 2u + 16u + 4u);
            ds::image::Image img;
            std::string error;
            const std::vector<uint8_t> d = read_all(e.path());
            CHECK(ds::image::decode_png(d.data(), d.size(), img, error));
            CHECK_EQ(img.width, 8);
        }
    CHECK_EQ(pngs, 2);
    CHECK(with_palette_name);
    const std::string mtl = [&] {
        const auto d = read_all(dir / "mario_model.mtl");
        return std::string(d.begin(), d.end());
    }();
    CHECK(mtl.find("newmtl skin_red") != std::string::npos);
    CHECK(mtl.find("map_Kd body@body_red__") != std::string::npos);
    CHECK(fs::exists(out / "2d" / "data" / "menu" / "title_nsc.png"));
    CHECK(fs::exists(out / "2d" / "data" / "map" / "castle_00_isc.png"));
    CHECK(fs::exists(out / "uebersicht.txt"));
    CHECK(fs::exists(out / "3d" / "ARCHIVE" / "arc0.narc" / "data" / "enemy" / "kuribo" / "kuribo.obj"));
    CHECK(fs::exists(out / "3d" / "ARCHIVE" / "vs1.narc" / "0000" / "0000.obj"));
    bool logo = false;
    for (const auto& e : fs::recursive_directory_iterator(out / "2d" / "ARCHIVE")) logo |= e.path().filename().string().rfind("logo", 0) == 0;
    CHECK(logo);
    const auto ov = read_all(out / "uebersicht.txt");
    const std::string overview(ov.begin(), ov.end());
    CHECK(overview.find("broken.bmd") != std::string::npos);
    CHECK(overview.find("arc0.narc: 3 files") != std::string::npos);
    CHECK(overview.find("vs1.narc: 2 files without names") != std::string::npos);
    CHECK(overview.find("0001.bin") == std::string::npos);  // not a model: not reported as one
    CHECK(overview.find("lonely_ncg.bin: skipped") != std::string::npos);  // no palette of its name
    // For tests/assets/blender_import_test.py: the export kept where it says.
    if (const char* keep = std::getenv("ASSETS_EXPORT_KEEP")) {
        fs::remove_all(keep);
        fs::copy(out, keep, fs::copy_options::recursive);
    }
    fs::remove_all(base);
}

TEST(narc_archives) {
    const std::vector<uint8_t> a = {1, 2, 3}, b = {4, 5, 6, 7, 8}, c = {9};
    std::vector<assets::NarcFile> list;
    std::string error;
    const std::vector<uint8_t> named = make_narc({{"data/obj/kiste.bmd", a}, {"readme.txt", b}, {"data/menu/a_ncg.bin", c}}, true);
    CHECK(assets::parse_narc(named, list, error));
    std::map<std::string, std::vector<uint8_t>> got;
    for (const auto& f : list) {
        CHECK(f.named);
        got[f.path] = std::vector<uint8_t>(named.begin() + f.offset, named.begin() + f.offset + f.size);
    }
    CHECK_EQ(list.size(), 3u);
    CHECK(got["data/obj/kiste.bmd"] == a);
    CHECK(got["readme.txt"] == b);
    CHECK(got["data/menu/a_ncg.bin"] == c);
    const std::vector<uint8_t> bare = make_narc({{"x", a}, {"y", b}}, false);
    CHECK(assets::parse_narc(bare, list, error));
    CHECK_EQ(list.size(), 2u);
    if (list.size() == 2) {
        CHECK(list[0].path == "0000.bin");
        CHECK(list[1].path == "0001.bin");
        CHECK(!list[1].named);
        CHECK_EQ(list[1].size, 5u);
    }
    CHECK(!assets::parse_narc({'N', 'A', 'R'}, list, error));
    CHECK(!assets::parse_narc(std::vector<uint8_t>(64, 0), list, error));
    // Damaged: refused or read, never past the archive (AddressSanitizer).
    uint32_t seed = 7;
    auto next = [&seed] { return seed = seed * 1103515245u + 12345u, seed >> 8; };
    for (int round = 0; round < 6000; ++round) {
        std::vector<uint8_t> bytes = named;
        const int changes = 1 + static_cast<int>(next() % 4);
        for (int k = 0; k < changes; ++k) bytes[next() % bytes.size()] = static_cast<uint8_t>(next());
        if (next() % 8 == 0) bytes.resize(next() % bytes.size());
        if (!assets::parse_narc(bytes, list, error)) continue;
        for (const auto& f : list) CHECK(f.offset + f.size <= bytes.size());
    }
}

TEST(damaged_models_do_not_crash) {
    // Changed bytes anywhere: refused or read, never past the file (run under AddressSanitizer).
    ModelSpec a, b;
    a.texels = texels16(8, 8);
    a.palette = gray_palette16();
    a.second_palette = true;
    b.format = 5;
    b.texels.assign(16, 0x1B);
    b.index = {0, 0x40, 2, 0x80, 4, 0xC0, 6, 0};
    b.palette.assign(64, 0x21);
    uint32_t seed = 99;
    auto next = [&seed] { return seed = seed * 1103515245u + 12345u, seed >> 8; };
    int read = 0;
    for (const ModelSpec* s : {&a, &b}) {
        const std::vector<uint8_t> good = make_bmd(*s);
        for (int round = 0; round < 3000; ++round) {
            std::vector<uint8_t> bytes = good;
            const int changes = 1 + static_cast<int>(next() % 4);
            for (int k = 0; k < changes; ++k) {
                const size_t at = next() % bytes.size();
                bytes[at] = (next() & 1) ? static_cast<uint8_t>(next()) : static_cast<uint8_t>(bytes[at] ^ (1u << (next() % 8)));
            }
            if (next() % 16 == 0) bytes.resize(next() % bytes.size());
            assets::Bmd m;
            std::string error;
            if (!assets::parse_bmd(bytes, m, error)) continue;
            ++read;
            for (uint32_t t = 0; t < m.textures.size(); ++t)
                for (uint32_t p = 0; p <= m.palettes.size(); ++p) {
                    assets::Picture pic;
                    uint64_t id = 0;
                    assets::decode_texture(m, t, p, true, pic, id, error);
                }
            std::string mtl;
            std::vector<std::string> notes;
            (void)assets::model_obj(m, "x.mtl", {"a.png", "b.png"}, mtl, notes);
        }
    }
    CHECK(read > 1000);
}

TEST(damaged_pngs_do_not_crash) {
    // The game reads pictures the user edited: changed bytes in the zlib stream and in the files.
    uint32_t seed = 4242;
    auto next = [&seed] { return seed = seed * 1103515245u + 12345u, seed >> 8; };
    std::vector<uint8_t> data(3000);
    for (size_t i = 0; i < data.size(); ++i) data[i] = static_cast<uint8_t>(i % 50 < 30 ? i % 7 : next());
    const std::vector<uint8_t> z = ds::image::deflate_zlib(data.data(), data.size());
    std::vector<std::vector<uint8_t>> streams = {z};
    for (const PngVector& v : png_vectors()) streams.push_back(v.file);
    int decoded = 0;
    for (int round = 0; round < 20000; ++round) {
        std::vector<uint8_t> bytes = streams[static_cast<size_t>(round) % streams.size()];
        const int changes = 1 + static_cast<int>(next() % 3);
        for (int k = 0; k < changes; ++k) bytes[next() % bytes.size()] ^= static_cast<uint8_t>(1u << (next() % 8));
        if (round % streams.size() == 0) {
            std::vector<uint8_t> out;
            decoded += ds::image::inflate_zlib(bytes.data(), bytes.size(), out, 1u << 20);
        } else {
            ds::image::Image img;
            std::string error;
            decoded += ds::image::decode_png(bytes.data(), bytes.size(), img, error);
        }
    }
    CHECK(decoded >= 0);
}

// ---- Models from other programs and replacements (mesh.hpp, replace.hpp) --------------------------------

namespace {

// The commands of a packed list: (command, parameters) in order.
std::vector<std::pair<uint8_t, std::vector<uint32_t>>> unpack(const std::vector<uint32_t>& w) {
    std::vector<std::pair<uint8_t, std::vector<uint32_t>>> out;
    for (size_t i = 0; i < w.size();) {
        const uint32_t cmds = w[i++];
        for (int k = 0; k < 4; ++k) {
            const uint8_t c = static_cast<uint8_t>(cmds >> (8 * k));
            if (c == 0 && k > 0) continue;
            const int n = assets::gx_param_count(c);
            std::vector<uint32_t> p;
            for (int q = 0; q < n && i < w.size(); ++q) p.push_back(w[i++]);
            out.push_back({c, p});
        }
    }
    return out;
}

int count_of(const std::vector<std::pair<uint8_t, std::vector<uint32_t>>>& cmds, uint8_t c) {
    int n = 0;
    for (const auto& x : cmds) n += x.first == c;
    return n;
}

const char* kTetraObj =
    "# a closed shape, corners counter-clockwise seen from outside\n"
    "v 0 0 0\nv 2 0 0\nv 0 2 0\nv 0 0 2\n"
    "vt 0 0\nvt 1 0\nvt 1 1\n"
    "usemtl Body\n"
    "f 1/1 3/2 2/3\nf 1/1 2/2 4/3\nf 1/1 4/2 3/3\nf 2/1 3/2 4/3\n"
    "usemtl Eye\n"
    "f -4/1 -3/2 -1/3\n";

// A dae with Z up: a node moved and scaled, a polylist (triangle and quad) bound to the material "Shell",
// and the same geometry a second time at the same place.
const char* kDae = R"(<?xml version="1.0" encoding="utf-8"?>
<COLLADA xmlns="http://www.collada.org/2005/11/COLLADASchema" version="1.4.1">
  <asset><unit meter="0.01"/><up_axis>Z_UP</up_axis></asset>
  <library_materials><material id="m0" name="Shell"/></library_materials>
  <library_geometries>
    <geometry id="g0"><mesh>
      <source id="g0-pos"><float_array id="g0-pos-a" count="15">1 2 3  2 2 3  2 3 3  1 3 3  1 2 4</float_array>
        <technique_common><accessor source="#g0-pos-a" count="5" stride="3"/></technique_common></source>
      <source id="g0-uv"><float_array id="g0-uv-a" count="4">0 0 1 1</float_array>
        <technique_common><accessor source="#g0-uv-a" count="2" stride="2"/></technique_common></source>
      <vertices id="g0-v"><input semantic="POSITION" source="#g0-pos"/></vertices>
      <polylist material="sym" count="2">
        <input semantic="VERTEX" source="#g0-v" offset="0"/>
        <input semantic="TEXCOORD" source="#g0-uv" offset="1" set="0"/>
        <vcount>3 4</vcount>
        <p>0 0 1 1 4 0  0 0 1 1 2 1 3 0</p>
      </polylist>
    </mesh></geometry>
  </library_geometries>
  <library_visual_scenes><visual_scene id="s">
    <node id="n0"><translate>0 0 5</translate><scale>2 2 2</scale>
      <instance_geometry url="#g0"><bind_material><technique_common>
        <instance_material symbol="sym" target="#m0"/></technique_common></bind_material></instance_geometry></node>
    <node id="n1"><matrix>1 0 0 0  0 1 0 0  0 0 1 5  0 0 0 1</matrix><node id="n2"><scale>2 2 2</scale>
      <instance_geometry url="#g0"/></node></node>
  </visual_scene></library_visual_scenes>
  <scene><instance_visual_scene url="#s"/></scene>
</COLLADA>)";

bool near(double a, double b) { return std::fabs(a - b) < 1e-9; }

}  // namespace

TEST(mesh_files) {
    assets::Mesh m;
    std::string error;
    CHECK(assets::parse_obj(kTetraObj, m, error));
    CHECK_EQ(m.parts.size(), size_t{2});
    CHECK_EQ(m.triangles(), size_t{5});
    CHECK(m.parts[0].material == "Body" && m.parts[1].material == "Eye");
    // Negative indices count back from the last corner given so far.
    CHECK(m.parts[1].pos[0] == (std::array<int, 3>{0, 1, 3}));
    CHECK(m.parts[1].uv[0] == (std::array<int, 3>{0, 1, 2}));
    CHECK(assets::mesh_volume(m) > 0);
    // Normals point out of the shape: away from its middle.
    assets::smooth_normals(m);
    for (const auto& part : m.parts)
        for (size_t t = 0; t < part.pos.size(); ++t)
            for (int q = 0; q < 3; ++q) {
                const assets::Vec3& p = m.positions[static_cast<size_t>(part.pos[t][q])];
                const assets::Vec3& n = m.normals[static_cast<size_t>(part.nrm[t][q])];
                CHECK((p.x - 0.5) * n.x + (p.y - 0.5) * n.y + (p.z - 0.5) * n.z > 0);
            }

    // An OBJ polygon with four corners: two triangles, as a fan.
    CHECK(assets::parse_obj("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nf 1 2 3 4\n", m, error));
    CHECK_EQ(m.triangles(), size_t{2});
    CHECK(m.parts[0].pos[1] == (std::array<int, 3>{0, 2, 3}));
    CHECK(m.parts[0].uv[0][0] == -1);
    CHECK(!assets::parse_obj("v 0 0 0\n# nothing to draw\n", m, error));

    CHECK(assets::parse_dae(kDae, m, error));
    CHECK_EQ(m.parts.size(), size_t{2});
    CHECK_EQ(m.triangles(), size_t{6});
    CHECK(m.parts[0].material == "Shell");
    // (1,2,3): scaled by 2, moved by 5 on z, then z up turned to y up: (x, z, -y).
    const assets::Vec3& p0 = m.positions[static_cast<size_t>(m.parts[0].pos[0][0])];
    CHECK(near(p0.x, 2) && near(p0.y, 11) && near(p0.z, -4));
    const assets::Vec3& q0 = m.positions[static_cast<size_t>(m.parts[1].pos[0][0])];
    CHECK(near(q0.x, 2) && near(q0.y, 11) && near(q0.z, -4));
    CHECK(m.parts[0].uv[0][1] >= 0 && near(m.uvs[static_cast<size_t>(m.parts[0].uv[0][1])][0], 1));
    // The quad (0 1 2 3) as the fan (0 1 2), (0 2 3).
    CHECK(m.parts[0].pos[2][1] == m.parts[0].pos[1][2]);
    // The second instance repeats the first exactly: left out.
    CHECK_EQ(assets::drop_repeated_parts(m), 1);
    CHECK_EQ(m.parts.size(), size_t{1});
    CHECK_EQ(m.triangles(), size_t{3});
    assets::Vec3 lo, hi;
    assets::mesh_bounds(m, lo, hi);
    CHECK(near(lo.x, 2) && near(hi.x, 4) && near(lo.y, 11) && near(hi.y, 13) && near(lo.z, -6) && near(hi.z, -4));

    CHECK(!assets::parse_dae("<COLLADA><library_geometries/></COLLADA>", m, error));
    CHECK(!assets::parse_dae("just text", m, error));
    // Damaged files: never a crash, whatever comes out.
    uint32_t seed = 99;
    auto next = [&seed] { return seed = seed * 1103515245u + 12345u, seed >> 8; };
    const std::string base = kDae;
    for (int round = 0; round < 3000; ++round) {
        std::string t = base;
        if (round % 3 == 0) t.resize(next() % t.size());
        const int changes = 1 + static_cast<int>(next() % 4);
        for (int k = 0; k < changes && !t.empty(); ++k) t[next() % t.size()] = "<>/\"= 0123456789-#abcpv"[next() % 23];
        assets::parse_dae(t, m, error);
        std::string o = kTetraObj;
        for (int k = 0; k < changes; ++k) o[next() % o.size()] = "/- 0123456789\nfv"[next() % 16];
        assets::parse_obj(o, m, error);
    }
}

namespace {

// A model made by hand: one bone drawing `dl` with one material (no texture unless `tex`).
assets::Bmd hand_model(const std::vector<uint8_t>& dl, uint32_t teximage = 0, bool tex = false) {
    assets::Bmd b;
    b.bytes = dl;
    b.groups = {{assets::BmdList{{0}, 0, static_cast<uint32_t>(dl.size())}}};
    assets::BmdBone bone;
    bone.materials = {0};
    bone.lists = {0};
    b.bones = {bone};
    assets::BmdMaterial mat;
    mat.teximage = teximage;
    mat.difamb = 0x12345678 & 0x7FFF7FFF;
    mat.speemi = 0x01230456;
    if (tex) {
        mat.texture = 0;
        assets::BmdTexture t;
        t.width = 32, t.height = 16;
        b.textures = {t};
    }
    b.materials = {mat};
    return b;
}

uint32_t vtx_z(int16_t z) { return static_cast<uint16_t>(z); }

}  // namespace

TEST(model_replacement) {
    // The game's list: a tetrahedron with normals, its corners clockwise seen from outside (as some models
    // have them), with matrix slot 2 taken first and a box from (0,0,0) to (0x800,0x800,0x800).
    std::vector<std::pair<uint8_t, std::vector<uint32_t>>> cmds = {{0x14, {2}}, {0x40, {0}}};
    const int16_t P[4][3] = {{0, 0, 0}, {0x800, 0, 0}, {0, 0x800, 0}, {0, 0, 0x800}};
    const int T[4][3] = {{0, 1, 2}, {0, 3, 1}, {0, 2, 3}, {1, 3, 2}};  // the OBJ's order, turned round
    for (const auto& t : T)
        for (const int i : t) {
            cmds.push_back({0x21, {0}});
            cmds.push_back({0x23, {vtx_xy(P[i][0], P[i][1]), vtx_z(P[i][2])}});
        }
    cmds.push_back({0x41, {}});
    const std::vector<uint8_t> dl = pack_commands(cmds);
    const assets::Bmd model = hand_model(dl);

    assets::Mesh mesh;
    std::string error;
    CHECK(assets::parse_obj(kTetraObj, mesh, error));
    assets::ModelReplacement r;
    CHECK(assets::build_replacement(model, mesh, r, error));
    CHECK_EQ(r.lists.size(), size_t{1});
    CHECK_EQ(r.lists[0].id, assets::list_identity(dl.data(), dl.size()));
    CHECK_EQ(r.lists[0].size, static_cast<uint32_t>(dl.size()));
    CHECK_EQ(r.triangles, 5);
    CHECK(r.flipped);  // the new shape is counter-clockwise, the original clockwise
    CHECK_EQ(r.dark_parts, 1);
    CHECK(near(r.scale, 0x800 / 2.0));

    const auto out = unpack(r.lists[0].words);
    CHECK(out.size() > 2 && out[0].first == 0x14 && out[0].second[0] == 2);
    CHECK_EQ(count_of(out, 0x23), 15);
    CHECK_EQ(count_of(out, 0x21), 15);  // the original has normals: one per corner
    CHECK_EQ(count_of(out, 0x22), 0);   // and no texture coordinates
    CHECK_EQ(count_of(out, 0x40), 2);   // the body, then the eye
    CHECK_EQ(count_of(out, 0x41), 2);
    // The eye dark, then the material's own light back.
    CHECK_EQ(count_of(out, 0x30), 2);
    CHECK(out[out.size() - 2].first == 0x30 && out[out.size() - 2].second[0] == model.materials[0].difamb);
    CHECK(out.back().first == 0x31 && out.back().second[0] == model.materials[0].speemi);
    // Every corner in the original's box; the corners of the first triangle in the other order.
    std::vector<std::array<int, 3>> v;
    for (const auto& c : out)
        if (c.first == 0x23)
            v.push_back({static_cast<int16_t>(c.second[0]), static_cast<int16_t>(c.second[0] >> 16), static_cast<int16_t>(c.second[1])});
    for (const auto& p : v)
        for (int k = 0; k < 3; ++k) CHECK(p[k] >= 0 && p[k] <= 0x800);
    CHECK(v[0] == (std::array<int, 3>{0, 0, 0}) && v[1] == (std::array<int, 3>{0x800, 0, 0}) && v[2] == (std::array<int, 3>{0, 0x800, 0}));

    // A textured original (texture coordinates per corner, 32 x 16 texels): the new shape's own coordinates
    // in 1/16 texel, v measured from the top; no normals where the original has none.
    const std::vector<uint8_t> dl2 = pack_commands({{0x40, {0}},
                                                    {0x22, {vtx_xy(0, 0)}},
                                                    {0x23, {vtx_xy(0, 0), 0}},
                                                    {0x22, {vtx_xy(16, 0)}},
                                                    {0x23, {vtx_xy(0x1000, 0), 0}},
                                                    {0x22, {vtx_xy(0, 16)}},
                                                    {0x23, {vtx_xy(0, 0x1000), 0}},
                                                    {0x41, {}}});
    assets::Mesh quad;
    CHECK(assets::parse_obj("v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nf 1/1 2/2 3/3 4/4\n", quad, error));
    CHECK(assets::build_replacement(hand_model(dl2, 0, true), quad, r, error));
    CHECK(!r.flipped);  // flat: no sense of turning to compare
    const auto out2 = unpack(r.lists[0].words);
    CHECK_EQ(count_of(out2, 0x22), 6);
    CHECK_EQ(count_of(out2, 0x21), 0);
    CHECK_EQ(count_of(out2, 0x14), 0);
    std::vector<uint32_t> tc;
    for (const auto& c : out2)
        if (c.first == 0x22) tc.push_back(c.second[0]);
    CHECK_EQ(tc[0], vtx_xy(0, 16 * 16));   // (0, 0): the bottom left
    CHECK_EQ(tc[2], vtx_xy(32 * 16, 0));   // (1, 1): the top right
    CHECK(near(r.scale, 0x1000));

    // A second list of the model draws nothing now; an empty new shape is an error.
    assets::Bmd two = hand_model(dl2, 0, true);
    two.bytes.insert(two.bytes.end(), dl.begin(), dl.end());
    two.groups.push_back({assets::BmdList{{0}, static_cast<uint32_t>(dl2.size()), static_cast<uint32_t>(dl.size())}});
    two.bones[0].materials = {0, 0};
    two.bones[0].lists = {0, 1};
    CHECK(assets::build_replacement(two, quad, r, error));
    CHECK_EQ(r.lists.size(), size_t{2});
    CHECK_EQ(r.lists[0].id, assets::list_identity(dl.data(), dl.size()));  // the larger list takes the shape
    CHECK(r.lists[1].words.empty() && r.hidden_lists == 1);
    const assets::ModelReplacement both = r;
    CHECK(!assets::build_replacement(two, assets::Mesh{}, r, error));
    CHECK(!assets::build_replacement(hand_model({}), quad, r, error));

    // The file the game reads.
    r = both;
    const std::vector<uint8_t> pack = assets::encode_model_pack(r.lists);
    CHECK(pack.size() == 12 + 16 + 4 * r.lists[0].words.size() + 16);
    CHECK(std::memcmp(pack.data(), "SMDL", 4) == 0 && pack[4] == 1 && pack[8] == 2);
    uint64_t id = 0;
    for (int k = 7; k >= 0; --k) id = (id << 8) | pack[12 + static_cast<size_t>(k)];
    CHECK_EQ(id, r.lists[0].id);
}

TEST(model_folder) {
    // The ROM's files: obj_star.bmd in a folder, kuribo.bmd in an archive.
    const fs::path root = temp_dir("model_folder"), files = root / "files", models = root / "modelle", out = models / "gebaut";
    ModelSpec spec;
    spec.palette = gray_palette16();
    spec.texels = texels16(8, 8);
    const std::vector<uint8_t> bmd = make_bmd(spec);
    fs::create_directories(files / "data" / "normal_obj" / "star");
    std::vector<uint8_t> tagged = {'L', 'Z', '7', '7'};  // packed, as many of the game's models are
    const std::vector<uint8_t> packed = assets::lz_pack(bmd.data(), bmd.size());
    tagged.insert(tagged.end(), packed.begin(), packed.end());
    write_file(files / "data" / "normal_obj" / "star" / "obj_star.bmd", tagged);
    fs::create_directories(files / "ARCHIVE");
    write_file(files / "ARCHIVE" / "arc0.narc", make_narc({{"data/enemy/kuribo/kuribo.bmd", bmd}}, true));
    // The user's: a star by name, a Goomba in a folder of its name, one without a model, one broken.
    fs::create_directories(models / "kuribo");
    write_file(models / "OBJ_STAR.dae", std::vector<uint8_t>(kDae, kDae + std::strlen(kDae)));
    write_file(models / "kuribo" / "mein_gumba.obj", std::vector<uint8_t>(kTetraObj, kTetraObj + std::strlen(kTetraObj)));
    write_file(models / "nichts.obj", std::vector<uint8_t>(kTetraObj, kTetraObj + std::strlen(kTetraObj)));
    write_file(models / "kaputt.dae", {'<', 'a', '>'});
    write_file(models / "notiz.txt", {'x'});
    fs::create_directories(out);
    write_file(out / "alt.smdl", {'S', 'M', 'D', 'L'});

    const assets::ModelPackResult r = assets::build_model_packs(files, models, out);
    std::string all;
    for (const std::string& l : r.lines) all += l + "\n";
    if (std::getenv("ASSETS_SHOW")) std::fputs(all.c_str(), stdout);
    CHECK_EQ(r.sources, 4);
    CHECK_EQ(r.built, 2);
    CHECK_EQ(r.failed, 2);
    CHECK(fs::exists(out / "obj_star.smdl") && fs::exists(out / "kuribo.smdl"));
    CHECK(!fs::exists(out / "alt.smdl") && !fs::exists(out / "nichts.smdl"));
    CHECK(all.find("OBJ_STAR.dae -> data/normal_obj/star/obj_star.bmd: 3 triangles") != std::string::npos);
    CHECK(all.find("1 double part left out") != std::string::npos);
    CHECK(all.find("kuribo/mein_gumba.obj -> ARCHIVE/arc0.narc/data/enemy/kuribo/kuribo.bmd: 5 triangles") != std::string::npos);
    CHECK(all.find("1 part dark (eyes)") != std::string::npos);
    CHECK(all.find("nichts.obj: no model nichts.bmd in the ROM") != std::string::npos);
    CHECK(all.find("kaputt.dae: ") != std::string::npos);
    {  // The same in German, as the launcher writes it when German is chosen.
        toollang::current = toollang::Lang::De;
        std::string de;
        for (const std::string& l : assets::build_model_packs(files, models, out).lines) de += l + "\n";
        toollang::current = toollang::Lang::En;
        CHECK(de.find("obj_star.bmd: 3 Dreiecke") != std::string::npos);
        CHECK(de.find("1 Teil dunkel (Augen)") != std::string::npos);
        CHECK(de.find("nichts.obj: kein Modell nichts.bmd im ROM") != std::string::npos);
    }
    // The file: the original list's identity, as the game will see it in RAM.
    const std::vector<uint8_t> pack = read_all(out / "obj_star.smdl");
    CHECK(pack.size() > 28 && std::memcmp(pack.data(), "SMDL", 4) == 0 && pack[8] == 1);
    if (pack.size() < 28) return;
    assets::Bmd parsed;
    std::string error;
    CHECK(assets::parse_bmd(bmd, parsed, error));
    const assets::BmdList& l = parsed.groups[0][0];
    uint64_t id = 0;
    for (int k = 7; k >= 0; --k) id = (id << 8) | pack[12 + static_cast<size_t>(k)];
    CHECK_EQ(id, assets::list_identity(parsed.at(l.data, l.size), l.size));

    // An empty folder: nothing to do, and what was built before goes.
    fs::remove_all(models / "kuribo");
    for (const char* n : {"OBJ_STAR.dae", "nichts.obj", "kaputt.dae"}) fs::remove(models / n);
    const assets::ModelPackResult none = assets::build_model_packs(files, models, out);
    CHECK_EQ(none.sources, 0);
    CHECK(!fs::exists(out / "obj_star.smdl"));
    fs::remove_all(root);
}
