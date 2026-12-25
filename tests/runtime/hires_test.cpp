// High resolution: the 3D frame drawn at a multiple of 256x192 and engine A's picture composed with it.
// The DS's own frame must not change; the large one must cover the same shapes on the finer grid, and
// the composition must give the DS's picture wherever the large frame has the small one's colors.

#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "recomp/ops.hpp"
#include "fixtures.hpp"
#include "test.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <random>
#include <thread>
#include <vector>

using namespace recomp;
using namespace fixtures;

namespace {

constexpr uint32_t kAlpha31 = 31u << 24;
constexpr uint32_t kRed3d = kAlpha31 | 0x3F;

void frame(Cpu& cpu) { ds::advance(cpu, ds::kFrameCycles); }

void gx(Cpu& cpu, uint8_t cmd, std::initializer_list<uint32_t> params = {}) {
    const uint32_t port = 0x04000400 + cmd * 4u;
    if (params.size() == 0) write32(cpu, port, 0);
    for (uint32_t p : params) write32(cpu, port, p);
}

uint32_t vtx16(int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xFFFF) | (static_cast<uint32_t>(y) << 16); }

// Identity matrices, full-screen viewport, a black clear plane.
void identity_scene(Cpu& cpu, uint32_t disp3dcnt = 0, uint32_t clear = 31u << 16) {
    write32(cpu, 0x04000060, disp3dcnt);
    write32(cpu, 0x04000350, clear);
    write16(cpu, 0x04000354, 0x7FFF);
    gx(cpu, 0x10, {0});
    gx(cpu, 0x15);
    gx(cpu, 0x10, {2});
    gx(cpu, 0x15);
    gx(cpu, 0x60, {0xBFFF0000});
}

void quad(Cpu& cpu, uint32_t attr, uint32_t color, int32_t x0, int32_t y0, int32_t x1, int32_t y1) {
    gx(cpu, 0x29, {attr});
    gx(cpu, 0x40, {1});
    gx(cpu, 0x20, {color});
    gx(cpu, 0x23, {vtx16(x0, y0), 0});
    gx(cpu, 0x23, {vtx16(x1, y0), 0});
    gx(cpu, 0x23, {vtx16(x1, y1), 0});
    gx(cpu, 0x23, {vtx16(x0, y1), 0});
    gx(cpu, 0x41);
}

constexpr uint32_t kOpaqueBoth = (31u << 16) | 0xC0;

// Runs until the start of VBlank (the frame is complete, the next 3D frame just drawn).
void to_vblank(Cpu& cpu) {
    while (ds::display.vcount != 192) ds::advance(cpu, ds::kLineCycles);
}

std::vector<uint32_t> upscale(const uint32_t* src, int scale) {
    const int w = 256 * scale;
    std::vector<uint32_t> out(static_cast<size_t>(w) * 192 * scale);
    for (int y = 0; y < 192 * scale; ++y)
        for (int x = 0; x < w; ++x) out[static_cast<size_t>(y) * w + x] = src[(y / scale) * 256 + x / scale];
    return out;
}

}  // namespace

// A quad from screen (64, 48) to (192, 144) at scales 1, 2 and 4: the same rectangle on each grid, and the
// DS's own frame as before. Its vertices are exact on every grid: (clip + 1) * 128 * scale.
TEST(hires_render_scales) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x020F);
    identity_scene(cpu);
    quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
    gx(cpu, 0x50, {0});
    frame(cpu);
    CHECK_EQ(ds::gpu3d_line(48)[64], kRed3d);
    CHECK_EQ(ds::gpu3d_line(47)[64], kAlpha31);
    CHECK_EQ(ds::gpu3d_line(143)[191], kRed3d);
    CHECK_EQ(ds::gpu3d_line(144)[191], kAlpha31);
    ds::RenderInput in;
    ds::render3d_input(ds::gpu3d_render_list(), in);
    for (int s : {1, 2, 4}) {
        std::vector<uint32_t> out(static_cast<size_t>(256 * s) * 192 * s);
        ds::render3d(in, s, out.data());
        const int w = 256 * s;
        auto at = [&](int x, int y) { return out[static_cast<size_t>(y) * w + x]; };
        CHECK_EQ(at(64 * s, 48 * s), kRed3d);
        CHECK_EQ(at(64 * s - 1, 48 * s), kAlpha31);
        CHECK_EQ(at(64 * s, 48 * s - 1), kAlpha31);
        CHECK_EQ(at(192 * s - 1, 144 * s - 1), kRed3d);
        CHECK_EQ(at(192 * s, 144 * s - 1), kAlpha31);
        CHECK_EQ(at(192 * s - 1, 144 * s), kAlpha31);
        size_t red = 0;
        for (uint32_t v : out) red += v == kRed3d;
        CHECK_EQ(red, static_cast<size_t>(128 * s) * (96 * s));
        if (s == 1) {
            bool same = true;
            for (int y = 0; y < 192; ++y)
                for (int x = 0; x < 256; ++x) same = same && at(x, y) == ds::gpu3d_line(y)[x];
            CHECK(same);
        }
    }
}

// A diagonal edge gets finer steps at a higher scale: the triangle (0,192)-(256,192)-(128,0) has its left
// edge at x = 128 - y * 2/3. On the 4x grid it is at 512 - Y * 2/3; row 403 (center 403.5) has it at 243,
// so 243 is its first pixel, where the native row 100 (edge at 61) starts at 61 * 4 = 244.
TEST(hires_finer_edges) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x020F);
    identity_scene(cpu);
    gx(cpu, 0x29, {(31u << 16) | 0x80});
    gx(cpu, 0x40, {0});
    gx(cpu, 0x20, {31});
    gx(cpu, 0x23, {vtx16(-0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0, 0x1000), 0});
    gx(cpu, 0x41);
    gx(cpu, 0x50, {0});
    frame(cpu);
    ds::RenderInput in;
    ds::render3d_input(ds::gpu3d_render_list(), in);
    std::vector<uint32_t> out(1024 * 768);
    ds::render3d(in, 4, out.data());
    CHECK_EQ(out[403 * 1024 + 242], kAlpha31);
    CHECK_EQ(out[403 * 1024 + 243], kRed3d);
    CHECK_EQ(ds::gpu3d_line(100)[60], kAlpha31);
    CHECK_EQ(ds::gpu3d_line(100)[61], kRed3d);
}

// With high resolution on, the window's picture comes at the chosen scale once the large 3D frame of
// the shown frame is there, the 3D part at that scale and the 2D part (the backdrop) in blocks; off
// again, there is none.
TEST(hires_pipeline) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x820F);  // engine A on the upper screen
    identity_scene(cpu, 0, 0);         // transparent clear plane
    write16(cpu, 0x05000000, 0x7C00);  // backdrop blue
    write32(cpu, 0x04000000, 0x00010108);
    ds::gpu3d_set_hires_scale(3);
    quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
    gx(cpu, 0x50, {0});
    for (int i = 0; i < 3; ++i) frame(cpu);
    CHECK_EQ(ds::hires_screen.scale, 3);
    CHECK(ds::hires_screen.top);
    CHECK_EQ(ds::hires_screen.frame, ds::screens.frame);
    CHECK_EQ(ds::hires_screen.pixels.size(), static_cast<size_t>(768 * 576));
    const auto at = [](int x, int y) { return ds::hires_screen.pixels[static_cast<size_t>(y) * 768 + x]; };
    CHECK_EQ(at(64 * 3, 48 * 3), 0xFFFB0000u);      // red 3D
    CHECK_EQ(at(64 * 3 - 1, 48 * 3), 0xFF0000FBu);  // the backdrop right next to it
    CHECK_EQ(at(0, 0), 0xFF0000FBu);
    const ds::HiresStats st = ds::gpu3d_hires_stats();
    CHECK(st.frames >= 1);
    CHECK_EQ(st.scale, 3);
    ds::gpu3d_set_hires_scale(1);
    frame(cpu);
    frame(cpu);
    CHECK_EQ(ds::hires_screen.scale, 0);
}

// Another renderer for the large frames (the graphics card's place): its frame is used when it says it
// drew one, the processor draws when it says it could not, and gpu3d_on_hires_thread runs on the thread
// that calls it.
namespace other {
int calls = 0;
bool works = true;
std::thread::id thread;
bool draw(const ds::RenderInput&, int scale, uint32_t* out, bool wide) {
    ++calls;
    thread = std::this_thread::get_id();
    if (!works) return false;
    std::fill(out, out + static_cast<size_t>((wide ? ds::kWideWidth : 256) * scale) * 192 * scale, kAlpha31 | (0x3Fu << 8));
    return true;
}
std::thread::id task_thread;
void task() { task_thread = std::this_thread::get_id(); }
}  // namespace other

TEST(hires_other_renderer) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x820F);
    identity_scene(cpu, 0, 0);
    write32(cpu, 0x04000000, 0x00010108);
    other::calls = 0;
    other::works = true;
    ds::gpu3d_set_hires_renderer(other::draw);
    ds::gpu3d_set_hires_scale(2);
    quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
    gx(cpu, 0x50, {0});
    for (int i = 0; i < 3; ++i) frame(cpu);
    int scale = 0, width = 0;
    const uint32_t* px = ds::gpu3d_hires_frame(scale, width);
    CHECK_EQ(scale, 2);
    CHECK(px != nullptr);
    if (px) {
        CHECK_EQ(px[0], kAlpha31 | (0x3Fu << 8));  // green everywhere: from the other renderer
        CHECK_EQ(px[96 * 2 * 512 + 128 * 2], kAlpha31 | (0x3Fu << 8));
    }
    CHECK(other::calls >= 1);
    CHECK(other::thread != std::this_thread::get_id());
    ds::HiresStats st = ds::gpu3d_hires_stats();
    CHECK(st.gpu_frames >= 1);
    CHECK_EQ(st.gpu_frames, st.frames);
    ds::gpu3d_on_hires_thread(other::task);
    CHECK(other::task_thread == other::thread);

    // The DS's own picture went without the 3D (the window shows the large frame); read, the small 3D
    // frame is drawn then.
    CHECK(ds::gpu3d_stats.native_skipped >= 1);
    CHECK(ds::gpu3d_native_skipped());
    CHECK(ds::screens.top[96 * 256 + 128] != 0xFFFB0000u);
    const uint64_t late = ds::gpu3d_stats.native_late;
    CHECK_EQ(ds::gpu3d_line(96)[128], kRed3d);
    CHECK_EQ(ds::gpu3d_stats.native_late, late + 1);
    CHECK(!ds::gpu3d_native_skipped());
    // With display capture on, the 2D engine's picture has the 3D.
    quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
    gx(cpu, 0x50, {0});
    for (int i = 0; i < 3; ++i) {
        write32(cpu, 0x04000064, 0x80000000u);
        frame(cpu);
    }
    CHECK_EQ(ds::screens.top[96 * 256 + 128], 0xFFFB0000u);
    write32(cpu, 0x04000064, 0);
    // Asked for (a screenshot): drawn as usual.
    ds::gpu3d_want_native(4);
    const uint64_t skipped = ds::gpu3d_stats.native_skipped;
    for (int i = 0; i < 2; ++i) {
        quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
        gx(cpu, 0x50, {0});
        frame(cpu);
    }
    CHECK_EQ(ds::gpu3d_stats.native_skipped, skipped);
    CHECK_EQ(ds::screens.top[96 * 256 + 128], 0xFFFB0000u);

    // It cannot: the processor's frame (red in the middle, transparent around it). The counts once the
    // frame still being drawn is done (else it may count after this).
    ds::gpu3d_hires_idle();
    st = ds::gpu3d_hires_stats();
    other::works = false;
    const int before = other::calls;
    quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
    gx(cpu, 0x50, {0});
    for (int i = 0; i < 3; ++i) frame(cpu);
    px = ds::gpu3d_hires_frame(scale, width);
    CHECK(other::calls > before);
    CHECK(px != nullptr);
    if (px) {
        CHECK_EQ(px[0], 0u);
        CHECK_EQ(px[96 * 2 * 512 + 128 * 2], kRed3d);
    }
    const ds::HiresStats st2 = ds::gpu3d_hires_stats();
    CHECK(st2.frames > st.frames);
    CHECK_EQ(st2.gpu_frames, st.gpu_frames);

    // None: not called any more.
    ds::gpu3d_set_hires_renderer(nullptr);
    const int calls = other::calls;
    quad(cpu, kOpaqueBoth, 31, -0x800, -0x800, 0x800, 0x800);
    gx(cpu, 0x50, {0});
    for (int i = 0; i < 3; ++i) frame(cpu);
    CHECK_EQ(other::calls, calls);
    ds::gpu3d_set_hires_scale(1);
}

// The composition at scale 1 with the shown 3D frame gives exactly engine A's picture, for random
// layers, windows, blending, brightness and 3D frames with alpha; and at scales 2 and 3 with that 3D
// frame repeated in blocks it gives the picture repeated in blocks.
TEST(hires_compose_matches_the_ds_picture) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x820F);
    std::mt19937 rng(std::getenv("HIRES_SEED") ? static_cast<unsigned>(std::atoi(std::getenv("HIRES_SEED"))) : 12345u);
    // VRAM with random contents: A and B for engine A's BGs, C for its OBJs, D for textures, E palettes.
    for (uint32_t r = 0x04000240; r <= 0x04000244; ++r) write8(cpu, r, 0x80);
    for (uint32_t a = 0x06800000; a < 0x06800000 + 0x80000 + 0x10000; a += 4) write32(cpu, a, rng());
    write8(cpu, 0x04000240, 0x81);
    write8(cpu, 0x04000241, 0x89);
    write8(cpu, 0x04000242, 0x82);
    write8(cpu, 0x04000243, 0x83);
    write8(cpu, 0x04000244, 0x83);
    for (uint32_t a = 0x05000000; a < 0x05000400; a += 4) write32(cpu, a, rng());
    for (uint32_t a = 0x07000000; a < 0x07000400; a += 4) write32(cpu, a, rng());
    ds::gpu2d_record_hires(true);
    to_vblank(cpu);
    int frames = 0, with_3d = 0, bad = 0, bad_scaled = 0;
    std::vector<uint32_t> out, empty(256 * 192, 0), without;
    for (int f = 0; f < 40; ++f) {
        // The next 3D frame: random quads with random alpha (blending on), drawn at the next VBlank.
        identity_scene(cpu, 8 | (rng() & 4), (rng() % 3 == 0 ? 31u : rng() % 31) << 16);
        for (int i = 0; i < 12; ++i) {
            const int32_t x0 = static_cast<int32_t>(rng() % 0x2000) - 0x1000, y0 = static_cast<int32_t>(rng() % 0x2000) - 0x1000;
            const int32_t x1 = x0 + 0x200 + static_cast<int32_t>(rng() % 0xC00), y1 = y0 + 0x200 + static_cast<int32_t>(rng() % 0xC00);
            const uint32_t alpha = rng() % 2 ? 31 : rng() % 31;
            quad(cpu, (alpha << 16) | 0xC0 | ((rng() % 64) << 24), rng() & 0x7FFF, x0, y0, x1, y1);
        }
        gx(cpu, 0x50, {0});
        // The 2D registers for the frame after: any mode, layers, windows, effects, brightness, scroll.
        const uint32_t windows = rng() % 3 == 0 ? rng() & 0xE000 : 0;
        write32(cpu, 0x04000000, (1u << 16) | (rng() % 6) | 8 | 0x100 | (rng() & 0x1E00) | windows | (rng() & 0x70) | (rng() & 0xC0F00000u));
        for (uint32_t r = 0x04000008; r < 0x04000010; r += 2) write16(cpu, r, static_cast<uint16_t>(rng()));
        for (uint32_t r = 0x04000010; r < 0x04000020; r += 2) write16(cpu, r, static_cast<uint16_t>(rng() % 4 ? rng() % 64 : rng()));
        for (uint32_t r = 0x04000040; r < 0x0400004C; r += 2) write16(cpu, r, static_cast<uint16_t>(rng()));
        write16(cpu, 0x04000050, static_cast<uint16_t>(rng()));
        write16(cpu, 0x04000052, static_cast<uint16_t>(rng() & 0x1F1F));
        write16(cpu, 0x04000054, static_cast<uint16_t>(rng() & 0x1F));
        write16(cpu, 0x0400006C, static_cast<uint16_t>(rng() % 3 == 0 ? rng() & 0xC01F : 0));
        frame(cpu);  // draws the 3D frame at this VBlank ...
        const std::vector<uint32_t> shown(ds::gpu3d_line(0), ds::gpu3d_line(0) + 256 * 192);
        frame(cpu);  // ... which the next frame shows
        const ds::ScreenBuffer& picture = ds::gpu2d_engine_output(0);
        ds::gpu2d_compose_hires(shown.data(), 1, 256, out);
        ds::gpu2d_compose_hires(empty.data(), 1, 256, without);
        int diff = 0, from_3d = 0;
        for (size_t i = 0; i < picture.size(); ++i) {
            diff += out[i] != picture[i];
            from_3d += out[i] != without[i];
        }
        bad += diff != 0;
        with_3d += from_3d > 0;
        if (std::getenv("HIRES_DEBUG")) {
            size_t drawn3d = 0;
            for (uint32_t v : shown) drawn3d += v != 0;
            std::printf("frame %d: %d differ, %d from 3D, 3D pixels %zu, dispcnt %08x\n", f, diff, from_3d, drawn3d, read32(cpu, 0x04000000));
        }
        for (int s : {2, 3}) {
            const std::vector<uint32_t> big = upscale(shown.data(), s);
            ds::gpu2d_compose_hires(big.data(), s, 256, out);
            bad_scaled += out != upscale(picture.data(), s);
        }
        ++frames;
    }
    ds::gpu2d_record_hires(false);
    CHECK_EQ(bad, 0);
    CHECK_EQ(bad_scaled, 0);
    CHECK(with_3d >= frames / 2);  // the 3D frame did show in most of them
}
