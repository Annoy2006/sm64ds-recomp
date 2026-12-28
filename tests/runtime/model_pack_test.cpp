// Replacement models (model_pack.hpp): a display list in RAM that a file names is drawn as the file's
// commands when the game sends it; others go through as they are. The files are made here by hand in the
// launcher's format (tools/assets/replace.cpp writes them).

#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <utility>
#include <vector>

#include "fixtures.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "model_pack.hpp"
#include "png_codec.hpp"
#include "recomp/ops.hpp"
#include "test.hpp"
#include "texture_pack.hpp"

using namespace recomp;
using namespace fixtures;

namespace {

namespace fs = std::filesystem;

using Cmds = std::vector<std::pair<uint8_t, std::vector<uint32_t>>>;

std::vector<uint32_t> packed(const Cmds& cmds) {
    std::vector<uint32_t> out;
    for (size_t i = 0; i < cmds.size(); i += 4) {
        uint32_t w = 0;
        for (size_t k = 0; k < 4 && i + k < cmds.size(); ++k) w |= uint32_t{cmds[i + k].first} << (8 * k);
        out.push_back(w);
        for (size_t k = 0; k < 4 && i + k < cmds.size(); ++k) out.insert(out.end(), cmds[i + k].second.begin(), cmds[i + k].second.end());
    }
    return out;
}

uint32_t vtx16(int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xFFFF) | (static_cast<uint32_t>(y) << 16); }
uint32_t rgb(int r, int g, int b) { return static_cast<uint32_t>(r | (g << 5) | (b << 10)); }
constexpr uint32_t kOpaqueBoth = (31u << 16) | 0xC0;

// A triangle over the screen's middle in one colour.
Cmds triangle(uint32_t color) {
    return {{0x29, {kOpaqueBoth}},
            {0x40, {0}},
            {0x20, {color}},
            {0x23, {vtx16(-0x1000, -0x1000), 0}},
            {0x23, {vtx16(0x1000, -0x1000), 0}},
            {0x23, {vtx16(0, 0x1000), 0}},
            {0x41, {}}};
}

uint64_t fnv(const std::vector<uint32_t>& words) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (const uint32_t w : words)
        for (int k = 0; k < 4; ++k) {
            h ^= static_cast<uint8_t>(w >> (8 * k));
            h *= 0x100000001b3ull;
        }
    return h;
}

void put(std::vector<uint8_t>& b, uint32_t v) {
    for (int k = 0; k < 4; ++k) b.push_back(static_cast<uint8_t>(v >> (8 * k)));
}

struct FileList {
    uint64_t id;
    uint32_t size;
    std::vector<uint32_t> words;
};

std::vector<uint8_t> pack_file(const std::vector<FileList>& lists) {
    std::vector<uint8_t> b = {'S', 'M', 'D', 'L'};
    put(b, 1);
    put(b, static_cast<uint32_t>(lists.size()));
    for (const FileList& l : lists) {
        put(b, static_cast<uint32_t>(l.id));
        put(b, static_cast<uint32_t>(l.id >> 32));
        put(b, l.size);
        put(b, static_cast<uint32_t>(l.words.size()));
        for (const uint32_t w : l.words) put(b, w);
    }
    return b;
}

fs::path folder(const char* name) {
    const fs::path p = fs::temp_directory_path() / ("sm64ds_model_pack_" + std::string(name));
    fs::remove_all(p);
    fs::create_directories(p);
    return p;
}

void write_bytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream(p, std::ios::binary).write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

Cpu scene() {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x020F);
    write32(cpu, 0x04000060, 0);
    write32(cpu, 0x04000350, 31u << 16);
    write16(cpu, 0x04000354, 0x7FFF);
    for (const uint32_t mode : {0u, 2u}) {
        write32(cpu, 0x04000440, mode);
        write32(cpu, 0x04000454, 0);
    }
    write32(cpu, 0x04000580, 0xBFFF0000);
    return cpu;
}

void store(Cpu& cpu, uint32_t at, const std::vector<uint32_t>& words) {
    for (size_t i = 0; i < words.size(); ++i) write32(cpu, at + 4 * static_cast<uint32_t>(i), words[i]);
}

uint32_t polygons_now(Cpu& cpu) { return read32(cpu, 0x04000604) & 0xFFF; }

}  // namespace

TEST(model_pack_files) {
    std::vector<ds::ModelPackList> lists;
    std::string error;
    const std::vector<uint32_t> w = packed(triangle(rgb(0, 0, 31)));
    CHECK(ds::model_pack_parse(pack_file({{0x1122334455667788ull, 40, w}, {7, 12, {}}}), lists, error));
    CHECK_EQ(lists.size(), size_t{2});
    CHECK_EQ(lists[0].id, 0x1122334455667788ull);
    CHECK_EQ(lists[0].size, 40u);
    CHECK(lists[0].words == w);
    CHECK(lists[1].words.empty());
    std::vector<uint8_t> bad = pack_file({{1, 4, w}});
    bad[0] = 'X';
    CHECK(!ds::model_pack_parse(bad, lists, error));
    bad = pack_file({{1, 4, w}});
    bad[4] = 3;
    CHECK(!ds::model_pack_parse(bad, lists, error));
    for (size_t cut = 0; cut + 1 < pack_file({{1, 4, w}}).size(); ++cut) {
        bad = pack_file({{1, 4, w}});
        bad.resize(cut);
        CHECK(!ds::model_pack_parse(bad, lists, error));
    }
}

TEST(model_pack_replaces_sent_lists) {
    Cpu cpu = scene();
    const std::vector<uint32_t> game = packed(triangle(rgb(31, 0, 0)));
    const uint32_t size = 4 * static_cast<uint32_t>(game.size());
    // The replacement: two blue triangles (a quad over the middle).
    Cmds blue = {{0x29, {kOpaqueBoth}}, {0x40, {0}}, {0x20, {rgb(0, 0, 31)}}};
    for (const auto& p : {std::pair{-0x800, -0x800}, {0x800, -0x800}, {0x800, 0x800}, {-0x800, -0x800}, {0x800, 0x800}, {-0x800, 0x800}})
        blue.push_back({0x23, {vtx16(p.first, p.second), 0}});
    blue.push_back({0x41, {}});
    const fs::path dir = folder("send");
    write_bytes(dir / "obj_star.smdl", pack_file({{fnv(game), size, packed(blue)}}));
    write_bytes(dir / "kaputt.smdl", {'S', 'M', 'D', 'L', 9});
    write_bytes(dir / "notes.txt", {'h', 'i'});
    const ds::ModelPackInfo info = ds::model_pack_open(dir);
    CHECK_EQ(info.files, 1);
    CHECK_EQ(info.lists, 1);
    CHECK_EQ(info.problems.size(), size_t{1});
    CHECK(ds::model_pack_active());

    // The game's list: drawn as the replacement, and the game's own send gets nothing to do.
    const uint32_t at = 0x02100000;
    store(cpu, at, game);
    cpu.r[1] = at;
    cpu.r[2] = size;
    const uint64_t hits = ds::model_pack_hits();
    hle_gx_send_hook(cpu);
    CHECK_EQ(cpu.r[2], 0u);
    CHECK_EQ(ds::model_pack_hits(), hits + 1);
    CHECK_EQ(polygons_now(cpu), 2u);
    write32(cpu, 0x04000540, 0);  // SWAP_BUFFERS
    ds::advance(cpu, ds::kFrameCycles);
    CHECK_EQ(ds::gpu3d_line(96)[128], (31u << 24) | 0x3F0000u);  // blue
    CHECK_EQ(ds::gpu3d_line(20)[128], 31u << 24);              // the game's triangle would reach here: not drawn

    // Another list of the same size, and one of another size: they go through as they are.
    std::vector<uint32_t> other = game;
    other[2] ^= 1;  // another colour
    store(cpu, at, other);
    cpu.r[1] = at;
    cpu.r[2] = size;
    hle_gx_send_hook(cpu);
    CHECK_EQ(cpu.r[2], size);
    cpu.r[2] = size - 4;
    hle_gx_send_hook(cpu);
    CHECK_EQ(cpu.r[2], size - 4);
    CHECK_EQ(polygons_now(cpu), 0u);
    CHECK_EQ(ds::model_pack_hits(), hits + 1);

    // Without replacements nothing changes.
    ds::model_pack_close();
    store(cpu, at, game);
    cpu.r[2] = size;
    hle_gx_send_hook(cpu);
    CHECK_EQ(cpu.r[2], size);
    CHECK(!ds::model_pack_active());
    CHECK(!ds::model_pack_open(dir / "missing").lists);
    fs::remove_all(dir);
}

TEST(model_pack_raises_the_polygon_limit) {
    // New models have more polygons than the DS takes in a frame: with replacements loaded, more fit.
    auto many = [](Cpu& cpu, int n) {
        write32(cpu, 0x040004A4, kOpaqueBoth);
        for (int i = 0; i < n; ++i) {
            write32(cpu, 0x04000500, 0);
            const int x = -0x1000 + (i % 64) * 0x40, y = -0x1000 + (i / 64 % 64) * 0x40;
            for (const auto& p : {std::pair{x, y}, {x + 0x40, y}, {x, y + 0x40}}) {
                write32(cpu, 0x0400048C, vtx16(p.first, p.second));
                write32(cpu, 0x0400048C, 0);
            }
            write32(cpu, 0x04000504, 0);
        }
        write32(cpu, 0x04000540, 0);
        ds::advance(cpu, ds::kFrameCycles);
        return ds::gpu3d_stats.polygons;
    };
    Cpu cpu = scene();
    CHECK_EQ(many(cpu, 3000), 2048u);
    const fs::path dir = folder("limit");
    write_bytes(dir / "a.smdl", pack_file({{1, 4, {}}}));
    CHECK_EQ(ds::model_pack_open(dir).lists, 1);
    CHECK_EQ(many(cpu, 3000), 3000u);
    CHECK_EQ(read32(cpu, 0x04000604) & 0xFFF, 0u);
    ds::model_pack_close();
    CHECK_EQ(many(cpu, 3000), 2048u);
    fs::remove_all(dir);
}

namespace {

struct PicList {
    uint64_t id;
    uint32_t size;
    std::vector<uint32_t> words;
    std::vector<uint32_t> marks;
    bool material;
};

std::vector<uint8_t> pack_file2(const std::vector<std::vector<uint8_t>>& pngs, int side, const std::vector<PicList>& lists) {
    std::vector<uint8_t> b = {'S', 'M', 'D', 'L'};
    put(b, 2);
    put(b, static_cast<uint32_t>(pngs.size()));
    put(b, static_cast<uint32_t>(lists.size()));
    for (const auto& png : pngs) {
        put(b, static_cast<uint32_t>(side));
        put(b, static_cast<uint32_t>(side));
        put(b, static_cast<uint32_t>(png.size()));
        b.insert(b.end(), png.begin(), png.end());
        while (b.size() % 4) b.push_back(0);
    }
    for (const PicList& l : lists) {
        put(b, static_cast<uint32_t>(l.id));
        put(b, static_cast<uint32_t>(l.id >> 32));
        put(b, l.size);
        put(b, l.material ? 1 : 0);
        put(b, static_cast<uint32_t>(l.words.size()));
        for (const uint32_t w : l.words) put(b, w);
        put(b, static_cast<uint32_t>(l.marks.size()));
        for (const uint32_t w : l.marks) put(b, w);
    }
    return b;
}

// A 16 x 16 picture: the left half `left`, the right half `right` (0xAARRGGBB).
std::vector<uint8_t> halves(uint32_t left, uint32_t right) {
    std::vector<uint32_t> px(16 * 16);
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x) px[static_cast<size_t>(y) * 16 + x] = x < 8 ? left : right;
    return ds::image::encode_png(px.data(), 16, 16);
}

}  // namespace

TEST(model_pack_pictures) {
    // A replacement that draws a picture of its own over the whole screen: direct colors, 16 x 16, the
    // picture named in PLTT_BASE with the mark; the game's texture and vertex color come back after it.
    Cmds own = {{0x2A, {(1u << 16) | (1u << 17) | (1u << 20) | (1u << 23) | (7u << 26)}},
                {0x2B, {ds::tex3d::kHostTextureMark | (0u << 13)}},
                {0x29, {kOpaqueBoth}},
                {0x20, {0x7FFF}},
                {0x40, {0}}};
    const int corners[6][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
    for (const auto& c : corners) {
        own.push_back({0x22, {vtx16((c[0] + 1) * 128, (1 - c[1]) * 128)}});
        own.push_back({0x23, {vtx16(c[0] * 0x1000, c[1] * 0x1000), 0}});
    }
    own.push_back({0x41, {}});
    const std::vector<uint32_t> words = packed(own);
    uint32_t mark = 0;
    while (words[mark] != ds::tex3d::kHostTextureMark) ++mark;
    const std::vector<uint32_t> game = packed(triangle(rgb(31, 0, 0)));
    const uint32_t size = 4 * static_cast<uint32_t>(game.size());

    std::vector<ds::ModelPackList> lists;
    std::vector<ds::ModelPackPicture> pics;
    std::string error;
    const std::vector<uint8_t> file = pack_file2({halves(0xFFFF0000u, 0xFF00FF00u)}, 16, {{fnv(game), size, words, {mark}, true}});
    CHECK(ds::model_pack_parse(file, lists, error, &pics));
    CHECK_EQ(pics.size(), size_t{1});
    CHECK(pics[0].width == 16 && pics[0].height == 16);
    CHECK(lists.size() == 1 && lists[0].material && lists[0].texture_words == std::vector<uint32_t>{mark});
    const auto pic = ds::model_pack_picture(pics[0], error);
    CHECK(pic && pic->shift == 0 && pic->texels.size() == 256u);
    CHECK(pic && pic->texels[0] == ((31u << 24) | 0x3Fu) && pic->texels[15] == ((31u << 24) | 0x3F00u));
    // A mark that names no picture, a picture of a size the DS has not: not a file this reads.
    CHECK(!ds::model_pack_parse(pack_file2({}, 16, {{1, 4, words, {mark}, true}}), lists, error));
    CHECK(!ds::model_pack_parse(pack_file2({halves(0, 0)}, 12, {}), lists, error));
    CHECK(!ds::model_pack_parse(pack_file2({halves(0, 0)}, 16, {{1, 4, words, {0}, true}}), lists, error));
    for (size_t cut = 0; cut + 1 < file.size(); cut += 7) {
        std::vector<uint8_t> bad = file;
        bad.resize(cut);
        CHECK(!ds::model_pack_parse(bad, lists, error));
    }

    // Two files: the second file's picture gets the number after the first's.
    const fs::path dir = folder("pictures");
    write_bytes(dir / "a.smdl", pack_file2({halves(0xFF0000FFu, 0xFF0000FFu)}, 16, {{5, 8, {}, {}, false}}));
    write_bytes(dir / "b.smdl", file);
    const ds::ModelPackInfo info = ds::model_pack_open(dir);
    CHECK_EQ(info.files, 2);
    CHECK_EQ(info.pictures, 2);
    CHECK(ds::tex3d::host_texture(0) && ds::tex3d::host_texture(1) && !ds::tex3d::host_texture(2));
    CHECK(ds::tex3d::host_texture(0)->texels[0] == ((31u << 24) | 0x3F0000u));  // a.smdl's, blue

    Cpu cpu = scene();
    write32(cpu, 0x04000060, 1);           // DISP3DCNT: textures on
    write32(cpu, 0x040004A8, 0);           // the game's material: no texture,
    write32(cpu, 0x04000480, rgb(0, 0, 31));  // blue
    const uint32_t at = 0x02100000;
    store(cpu, at, game);
    cpu.r[1] = at;
    cpu.r[2] = size;
    hle_gx_send_hook(cpu);
    CHECK_EQ(cpu.r[2], 0u);
    // After it, a list of the game's in its color: the material is the game's again (no texture).
    for (const uint32_t w : packed({{0x29, {kOpaqueBoth}},
                                     {0x40, {0}},
                                     {0x23, {vtx16(-0x1000, 0x800), 0xFC00}},
                                     {0x23, {vtx16(-0x800, 0x800), 0xFC00}},
                                     {0x23, {vtx16(-0x800, 0x1000), 0xFC00}},
                                     {0x41, {}}}))
        write32(cpu, 0x04000400, w);
    write32(cpu, 0x04000540, 0);
    ds::advance(cpu, ds::kFrameCycles);
    CHECK_EQ(ds::gpu3d_line(100)[60], (31u << 24) | 0x3Fu);     // left: the picture's red
    CHECK_EQ(ds::gpu3d_line(100)[200], (31u << 24) | 0x3F00u);  // right: its green
    // The game's triangle in the top left corner: blue and untextured again (the replacement had white).
    CHECK_EQ(ds::gpu3d_line(40)[56], (31u << 24) | 0x3F0000u);
    ds::model_pack_close();
    CHECK(!ds::tex3d::host_texture(0));
    fs::remove_all(dir);
}
