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
#include "recomp/ops.hpp"
#include "test.hpp"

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
    bad[4] = 2;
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
