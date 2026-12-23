// Widescreen: the 3D frame drawn 16:9 (kWideWidth x 192 at 1x). Its middle must be the DS's own frame;
// the sides show only what a perspective view over the whole screen width sees further out; flat
// (orthographic) drawing and partial viewports stay in the middle; BOX_TEST answers for the wider view;
// engine A's wide picture has the DS's picture in the middle and the 3D frame over the backdrop outside.

#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "recomp/ops.hpp"
#include "fixtures.hpp"
#include "test.hpp"

#include <initializer_list>
#include <vector>

using namespace recomp;
using namespace fixtures;

namespace {

constexpr uint32_t kOpaqueBoth = (31u << 16) | 0xC0;
constexpr int kWW = ds::kWideWidth, kM = ds::kWideMargin;

void frame(Cpu& cpu) { ds::advance(cpu, ds::kFrameCycles); }

void gx(Cpu& cpu, uint8_t cmd, std::initializer_list<uint32_t> params = {}) {
    const uint32_t port = 0x04000400 + cmd * 4u;
    if (params.size() == 0) write32(cpu, port, 0);
    for (uint32_t p : params) write32(cpu, port, p);
}

uint32_t vtx16(int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xFFFF) | (static_cast<uint32_t>(y) << 16); }

// A perspective projection looking down -Z (W = -z), identity position matrix, full viewport.
void perspective(Cpu& cpu) {
    gx(cpu, 0x10, {0});
    gx(cpu, 0x16, {0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0, 0xFFFFF000u, 0, 0, 0, 0});
    gx(cpu, 0x10, {2});
    gx(cpu, 0x15);
    gx(cpu, 0x60, {0xBFFF0000});
}

// An orthographic one: identity everywhere.
void orthographic(Cpu& cpu) {
    gx(cpu, 0x10, {0});
    gx(cpu, 0x15);
    gx(cpu, 0x10, {2});
    gx(cpu, 0x15);
}

// A quad at depth z (4.12) from (x0, y0) to (x1, y1).
void quad(Cpu& cpu, uint32_t color, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t z) {
    gx(cpu, 0x29, {kOpaqueBoth});
    gx(cpu, 0x40, {1});
    gx(cpu, 0x20, {color});
    const uint32_t zw = static_cast<uint32_t>(z) & 0xFFFF;
    gx(cpu, 0x23, {vtx16(x0, y0), zw});
    gx(cpu, 0x23, {vtx16(x1, y0), zw});
    gx(cpu, 0x23, {vtx16(x1, y1), zw});
    gx(cpu, 0x23, {vtx16(x0, y1), zw});
    gx(cpu, 0x41);
}

// 3D on, widescreen on and one swap done (the wide list is complete from the next frame on).
Cpu wide_scene() {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x820F);
    write32(cpu, 0x04000060, 0);
    write32(cpu, 0x04000350, 0);  // transparent clear plane
    write16(cpu, 0x04000354, 0x7FFF);
    ds::gpu3d_set_wide(true);
    gx(cpu, 0x50, {0});
    frame(cpu);
    return cpu;
}

bool covered(const std::vector<uint32_t>& f, int w, int x, int y) { return f[static_cast<size_t>(y) * w + x] != 0; }

}  // namespace

TEST(wide_frame_middle_is_the_ds_frame_and_sides_go_on) {
    Cpu cpu = wide_scene();
    perspective(cpu);
    quad(cpu, 31, -0x800, -0x800, 0x800, 0x800, -0x1000);           // inside the DS's view: x 64-191, y 48-143
    quad(cpu, 31 << 5, -0x2000, 0x0A00, 0x2000, 0x0E00, -0x1000);    // wider than the screen, near the top
    orthographic(cpu);
    quad(cpu, 31 << 10, -0x2000, -0x0E00, 0x2000, -0x0A00, 0);       // flat drawing, wider than the screen, near the bottom
    gx(cpu, 0x50, {0});
    frame(cpu);
    const ds::RenderList& list = ds::gpu3d_render_list();
    CHECK(list.has_wide);
    CHECK_EQ(list.polygons.size(), 3u);
    CHECK_EQ(list.wide.size(), 3u);
    ds::RenderInput in;
    ds::render3d_input(list, in);
    std::vector<uint32_t> native(256 * 192), wide(static_cast<size_t>(kWW) * 192);
    ds::render3d(in, 1, native.data());
    ds::render3d(in, 1, wide.data(), true);
    // The middle is the DS's frame, pixel for pixel.
    int differ = 0;
    for (int y = 0; y < 192; ++y)
        for (int x = 0; x < 256; ++x) differ += native[static_cast<size_t>(y) * 256 + x] != wide[static_cast<size_t>(y) * kWW + kM + x];
    CHECK_EQ(differ, 0);
    for (int y = 0; y < 192; ++y)
        CHECK_EQ(native.data()[y * 256 + 100] != 0, covered(wide, kWW, kM + 100, y));
    // The perspective quad goes on to both edges; the flat one stops where the DS's screen does.
    const int top = 30, bottom = 165;
    CHECK(covered(native, 256, 0, top) && covered(native, 256, 255, top));
    CHECK(covered(wide, kWW, 0, top));
    CHECK(covered(wide, kWW, kWW - 1, top));
    CHECK(covered(wide, kWW, kM - 1, top));
    CHECK(covered(native, 256, 0, bottom) && covered(native, 256, 255, bottom));
    CHECK(!covered(wide, kWW, kM - 1, bottom));
    CHECK(covered(wide, kWW, kM, bottom));
    CHECK(covered(wide, kWW, kM + 255, bottom));
    CHECK(!covered(wide, kWW, kM + 256, bottom));
    CHECK(!covered(wide, kWW, 0, 96));  // nothing beside the middle quad
    ds::gpu3d_set_wide(false);
}

TEST(wide_partial_viewport_stays_in_the_middle) {
    Cpu cpu = wide_scene();
    perspective(cpu);
    gx(cpu, 0x60, {0xBF7F0000});  // viewport x 0-127
    quad(cpu, 31, -0x2000, -0x800, 0x2000, 0x800, -0x1000);
    gx(cpu, 0x50, {0});
    frame(cpu);
    ds::RenderInput in;
    ds::render3d_input(ds::gpu3d_render_list(), in);
    std::vector<uint32_t> wide(static_cast<size_t>(kWW) * 192);
    ds::render3d(in, 1, wide.data(), true);
    CHECK(!covered(wide, kWW, kM - 1, 96));
    CHECK(covered(wide, kWW, kM, 96));
    CHECK(covered(wide, kWW, kM + 127, 96));
    CHECK(!covered(wide, kWW, kM + 128, 96));
    ds::gpu3d_set_wide(false);
}

TEST(wide_box_test_sees_the_sides) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x020F);
    perspective(cpu);
    // A box left of the DS's view at depth 1 (x -1.25 to -1.1), inside the wider one (to -1.33).
    const uint32_t box[3] = {vtx16(-0x1400, 0), (static_cast<uint32_t>(-0x1000) & 0xFFFF) | (0x0100u << 16), 0x0100u | (0x0100u << 16)};
    auto test = [&] {
        gx(cpu, 0x70, {box[0], box[1], box[2]});
        return (read32(cpu, 0x04000600) & 2) != 0;
    };
    CHECK(!test());
    ds::gpu3d_set_wide(true);
    CHECK(test());
    ds::gpu3d_set_wide(false);
    CHECK(!test());
}

// Engine A's wide picture at scale 2: in the middle the DS's picture in blocks; outside, the 3D frame
// where it has pixels and the backdrop elsewhere, darkened as the line's effect says.
TEST(wide_picture_sides) {
    Cpu cpu = wide_scene();
    write16(cpu, 0x05000000, 0x7C00);          // backdrop blue
    write32(cpu, 0x04000000, 0x00010108);      // BG0 = 3D
    write16(cpu, 0x04000050, 0x00E1);          // darken BG0 and the backdrop
    write16(cpu, 0x04000054, 16);              // fully: black
    ds::gpu3d_set_hires_scale(2);
    perspective(cpu);
    quad(cpu, 31, -0x2000, 0x0A00, 0x2000, 0x0E00, -0x1000);  // red band near the top, wider than the screen
    gx(cpu, 0x50, {0});
    for (int i = 0; i < 3; ++i) frame(cpu);
    CHECK_EQ(ds::hires_screen.scale, 2);
    CHECK_EQ(ds::hires_screen.width, kWW);
    CHECK_EQ(ds::hires_screen.pixels.size(), static_cast<size_t>(kWW * 2) * 384);
    const int W = kWW * 2;
    const auto at = [&](int x, int y) { return ds::hires_screen.pixels[static_cast<size_t>(y) * W + x]; };
    // Everything is darkened to black: the 3D band and the backdrop, in the middle and outside.
    CHECK_EQ(at(0, 60), 0xFF000000u);
    CHECK_EQ(at(W - 1, 60), 0xFF000000u);
    CHECK_EQ(at(0, 200), 0xFF000000u);
    // Without the effect: red band outside too, blue backdrop below it, the middle as the DS's picture.
    write16(cpu, 0x04000050, 0);
    for (int i = 0; i < 2; ++i) frame(cpu);
    CHECK_EQ(at(0, 60), 0xFFFB0000u);
    CHECK_EQ(at(W - 1, 60), 0xFFFB0000u);
    CHECK_EQ(at(0, 200), 0xFF0000FBu);
    CHECK_EQ(at(W - 1, 200), 0xFF0000FBu);
    int differ = 0;
    for (int y = 0; y < 384; ++y)
        for (int x = 0; x < 512; ++x) differ += at(kM * 2 + x, y) != ds::screens.top[static_cast<size_t>(y / 2) * 256 + x / 2];
    CHECK_EQ(differ, 0);
    ds::gpu3d_set_hires_scale(1);
    ds::gpu3d_set_wide(false);
    frame(cpu);
    frame(cpu);
    CHECK_EQ(ds::hires_screen.scale, 0);
}

// Widescreen turned on after the last swap (the game keeps its 3D frame): the DS's frame in the middle of
// the wide one, nothing at the sides.
TEST(wide_without_a_wide_list) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x820F);
    write32(cpu, 0x04000060, 0);
    write32(cpu, 0x04000350, 0);
    write16(cpu, 0x04000354, 0x7FFF);
    perspective(cpu);
    quad(cpu, 31, -0x2000, -0x800, 0x2000, 0x800, -0x1000);
    gx(cpu, 0x50, {0});
    frame(cpu);
    CHECK(!ds::gpu3d_render_list().has_wide);
    ds::gpu3d_set_wide(true);
    ds::RenderInput in;
    ds::render3d_input(ds::gpu3d_render_list(), in);
    CHECK(in.has_wide);
    std::vector<uint32_t> native(256 * 192), wide(static_cast<size_t>(kWW) * 192);
    ds::render3d(in, 1, native.data());
    ds::render3d(in, 1, wide.data(), true);
    int differ = 0;
    for (int y = 0; y < 192; ++y)
        for (int x = 0; x < 256; ++x) differ += native[static_cast<size_t>(y) * 256 + x] != wide[static_cast<size_t>(y) * kWW + kM + x];
    CHECK_EQ(differ, 0);
    CHECK(covered(native, 256, 0, 96));
    CHECK(!covered(wide, kWW, kM - 1, 96));
    CHECK(covered(wide, kWW, kM, 96));
    // Through the pipeline: engine A's wide picture comes at once.
    write32(cpu, 0x04000000, 0x00010108);
    for (int i = 0; i < 3; ++i) frame(cpu);
    CHECK_EQ(ds::hires_screen.scale, 1);
    CHECK_EQ(ds::hires_screen.width, kWW);
    ds::gpu3d_set_wide(false);
    frame(cpu);
    frame(cpu);
}
