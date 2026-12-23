// The 3D engine with hand-made scenes: commands written to the ports as a game does, results read back
// from the registers (GXSTAT, RAM counters, matrices, tests) or from the rendered frame. Expected values
// follow from GBATEK "DS 3D Video" by hand.
//
// Numbers used throughout: matrices have 12 fractional bits (1.0 = 0x1000). With identity matrices and
// the full-screen viewport, clip (x, y) maps to the screen as ((x + 1) * 128, (1 - y) * 96). A 5-bit
// vertex color c reaches the frame as 6 bits: c ? 2c + 1 : 0 (31 -> 63 = 0x3F). Frame pixels hold red in
// bits 0-5, green 8-13, blue 16-21 and alpha 24-28.

#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "recomp/ops.hpp"
#include "fixtures.hpp"
#include "test.hpp"

#include <initializer_list>

using namespace recomp;
using namespace fixtures;

namespace {

constexpr uint32_t kOne = 0x1000;
constexpr uint32_t kAlpha31 = 31u << 24;
constexpr uint32_t kRed3d = kAlpha31 | 0x3F, kGreen3d = kAlpha31 | 0x3F00, kBlue3d = kAlpha31 | 0x3F0000;

void frame(Cpu& cpu) { ds::advance(cpu, ds::kFrameCycles); }

// LCD, both 2D engines, the 3D rendering and geometry engines on.
Cpu powered() {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x020F);
    return cpu;
}

// A command through its port; one write per parameter (a dummy one if it has none).
void gx(Cpu& cpu, uint8_t cmd, std::initializer_list<uint32_t> params = {}) {
    const uint32_t port = 0x04000400 + cmd * 4u;
    if (params.size() == 0) write32(cpu, port, 0);
    for (uint32_t p : params) write32(cpu, port, p);
}

uint32_t gxstat(Cpu& cpu) { return read32(cpu, 0x04000600); }
uint32_t clip_matrix(Cpu& cpu, int i) { return read32(cpu, 0x04000640 + 4u * i); }
uint32_t vtx16(int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xFFFF) | (static_cast<uint32_t>(y) << 16); }
uint32_t rgb(int r, int g, int b) { return static_cast<uint32_t>(r | (g << 5) | (b << 10)); }
uint32_t px(int x, int y) { return ds::gpu3d_line(y)[x]; }

// Identity projection and position matrices, full-screen viewport, clear plane black (alpha 31, depth
// far, polygon ID 0).
void identity_scene(Cpu& cpu, uint32_t disp3dcnt = 0) {
    write32(cpu, 0x04000060, disp3dcnt);
    write32(cpu, 0x04000350, 31u << 16);
    write16(cpu, 0x04000354, 0x7FFF);
    gx(cpu, 0x10, {0});
    gx(cpu, 0x15);
    gx(cpu, 0x10, {2});
    gx(cpu, 0x15);
    gx(cpu, 0x60, {0xBFFF0000});  // viewport 0,0 - 255,191
}

// A triangle covering the screen's middle: clip (-1,-1), (1,-1), (0,1), counter-clockwise (front side).
void big_triangle(Cpu& cpu, uint32_t attr, uint32_t color, int32_t z = 0) {
    gx(cpu, 0x29, {attr});
    gx(cpu, 0x40, {0});
    gx(cpu, 0x20, {color});
    gx(cpu, 0x23, {vtx16(-0x1000, -0x1000), static_cast<uint32_t>(z) & 0xFFFF});
    gx(cpu, 0x23, {vtx16(0x1000, -0x1000), static_cast<uint32_t>(z) & 0xFFFF});
    gx(cpu, 0x23, {vtx16(0, 0x1000), static_cast<uint32_t>(z) & 0xFFFF});
    gx(cpu, 0x41);
}

// A quad from clip (x0, y0) to (x1, y1) at depth z, with texture coordinates (in 1/16 texel) from
// (0, t1) at the bottom left to (s1, 0) at the top right.
void quad(Cpu& cpu, uint32_t attr, uint32_t color, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t z,
          int32_t s1 = 0, int32_t t1 = 0) {
    gx(cpu, 0x29, {attr});
    gx(cpu, 0x40, {1});
    gx(cpu, 0x20, {color});
    const uint32_t zz = static_cast<uint32_t>(z) & 0xFFFF;
    gx(cpu, 0x22, {vtx16(0, t1)});
    gx(cpu, 0x23, {vtx16(x0, y0), zz});
    gx(cpu, 0x22, {vtx16(s1, t1)});
    gx(cpu, 0x23, {vtx16(x1, y0), zz});
    gx(cpu, 0x22, {vtx16(s1, 0)});
    gx(cpu, 0x23, {vtx16(x1, y1), zz});
    gx(cpu, 0x22, {vtx16(0, 0)});
    gx(cpu, 0x23, {vtx16(x0, y1), zz});
    gx(cpu, 0x41);
}

constexpr uint32_t kOpaqueBoth = (31u << 16) | 0xC0;  // alpha 31, front and back drawn

void swap_and_render(Cpu& cpu, uint32_t flags = 0) {
    gx(cpu, 0x50, {flags});
    frame(cpu);
}

}  // namespace

// Matrix commands, the clip matrix (position * projection), the stacks and their levels in GXSTAT.
TEST(gpu3d_matrices_and_stacks) {
    Cpu cpu = powered();
    identity_scene(cpu);
    gx(cpu, 0x10, {1});
    gx(cpu, 0x1B, {2 * kOne, 3 * kOne, 4 * kOne});  // M = S * I
    gx(cpu, 0x1C, {kOne, kOne, kOne});              // M = T * S: row 3 is (2, 3, 4, 1)
    CHECK_EQ(clip_matrix(cpu, 0), 2 * kOne);
    CHECK_EQ(clip_matrix(cpu, 5), 3 * kOne);
    CHECK_EQ(clip_matrix(cpu, 12), 2 * kOne);
    CHECK_EQ(clip_matrix(cpu, 13), 3 * kOne);
    CHECK_EQ(clip_matrix(cpu, 14), 4 * kOne);
    CHECK_EQ(clip_matrix(cpu, 15), kOne);
    // The projection multiplies after the position matrix: a projection scaled by 2 doubles everything.
    gx(cpu, 0x10, {0});
    gx(cpu, 0x1B, {2 * kOne, 2 * kOne, 2 * kOne});
    CHECK_EQ(clip_matrix(cpu, 12), 4 * kOne);
    CHECK_EQ(clip_matrix(cpu, 15), kOne);  // row 3, column 3 of the scale stays 1
    gx(cpu, 0x15);

    // Position stack: push, change, pop restores; the level shows in GXSTAT bits 8-12.
    gx(cpu, 0x10, {1});
    gx(cpu, 0x11);
    CHECK_EQ((gxstat(cpu) >> 8) & 31, 1u);
    gx(cpu, 0x15);
    CHECK_EQ(clip_matrix(cpu, 12), 0u);
    gx(cpu, 0x12, {1});
    CHECK_EQ((gxstat(cpu) >> 8) & 31, 0u);
    CHECK_EQ(clip_matrix(cpu, 12), 2 * kOne);
    // Store to slot 5, change, restore.
    gx(cpu, 0x13, {5});
    gx(cpu, 0x15);
    gx(cpu, 0x14, {5});
    CHECK_EQ(clip_matrix(cpu, 13), 3 * kOne);
    CHECK_EQ(gxstat(cpu) & 0x8000, 0u);
    // Popping the empty projection stack is an error (GXSTAT bit 15) until acknowledged.
    gx(cpu, 0x10, {0});
    gx(cpu, 0x12, {1});
    CHECK(gxstat(cpu) & 0x8000);
    write32(cpu, 0x04000600, 0x8000);
    CHECK_EQ(gxstat(cpu) & 0x8000, 0u);

    // Mode 2 changes the vector matrix as well (read back as 3x3 at 0x680): a 90 degree rotation.
    gx(cpu, 0x10, {2});
    gx(cpu, 0x15);
    gx(cpu, 0x1A, {0, kOne, 0, static_cast<uint32_t>(-0x1000), 0, 0, 0, 0, kOne});
    CHECK_EQ(read32(cpu, 0x04000680), 0u);
    CHECK_EQ(read32(cpu, 0x04000684), kOne);
    CHECK_EQ(read32(cpu, 0x0400068C), static_cast<uint32_t>(-0x1000));
    CHECK_EQ(read32(cpu, 0x040006A0), kOne);
    // MTX_SCALE leaves the vector matrix alone.
    gx(cpu, 0x1B, {2 * kOne, 2 * kOne, 2 * kOne});
    CHECK_EQ(read32(cpu, 0x04000684), kOne);
}

// Packed commands through GXFIFO do the same as the ports: parameters follow the command word in order;
// commands without parameters run at once.
TEST(gpu3d_fifo_packed) {
    Cpu cpu = powered();
    identity_scene(cpu);
    write32(cpu, 0x04000400, 0x001C1510);  // MTX_MODE, MTX_IDENTITY, MTX_TRANS, NOP
    write32(cpu, 0x04000400, 1);
    write32(cpu, 0x04000400, kOne);
    write32(cpu, 0x04000400, 2 * kOne);
    write32(cpu, 0x04000400, 3 * kOne);
    CHECK_EQ(clip_matrix(cpu, 12), kOne);
    CHECK_EQ(clip_matrix(cpu, 13), 2 * kOne);
    CHECK_EQ(clip_matrix(cpu, 14), 3 * kOne);
    write32(cpu, 0x04000400, 0x00001111);  // two pushes, no parameters
    CHECK_EQ((gxstat(cpu) >> 8) & 31, 2u);

    // The same through DMA in GXFIFO mode, from main memory.
    const uint32_t words[] = {0x00121510, 1, 1};  // MTX_MODE 1, MTX_IDENTITY, MTX_POP 1
    for (int i = 0; i < 3; ++i) write32(cpu, 0x02100000 + 4u * i, words[i]);
    write32(cpu, 0x040000B0, 0x02100000);
    write32(cpu, 0x040000B4, 0x04000400);
    write32(cpu, 0x040000B8, 0x80000000u | (7u << 27) | (1u << 26) | (2u << 21) | 3);  // dst fixed, words
    CHECK_EQ((gxstat(cpu) >> 8) & 31, 1u);
    CHECK_EQ(clip_matrix(cpu, 12), kOne);  // the pushed translation is back
}

// A triangle: one polygon with three vertices, drawn after the swap at VBlank; the back side culled.
TEST(gpu3d_triangle_and_culling) {
    Cpu cpu = powered();
    identity_scene(cpu);
    big_triangle(cpu, (31u << 16) | 0x80, rgb(31, 0, 0));  // front side only
    CHECK_EQ(read32(cpu, 0x04000604), 1u | (3u << 16));
    gx(cpu, 0x50, {0});
    CHECK(gxstat(cpu) & (1u << 27));  // busy until VBlank
    frame(cpu);
    CHECK_EQ(gxstat(cpu) & (1u << 27), 0u);
    CHECK_EQ(read32(cpu, 0x04000604), 0u);  // the lists were swapped
    CHECK_EQ(px(128, 96), kRed3d);
    CHECK_EQ(px(2, 2), kAlpha31);  // clear plane: black
    // The left edge runs from (0, 192) to (128, 0): on row 100 it is at x = 61.
    CHECK_EQ(px(60, 100), kAlpha31);
    CHECK_EQ(px(61, 100), kRed3d);
    CHECK_EQ(ds::gpu3d_stats.polygons, 1u);

    big_triangle(cpu, (31u << 16) | 0x40, rgb(31, 0, 0));  // back side only: culled
    CHECK_EQ(read32(cpu, 0x04000604), 0u);
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kAlpha31);
}

// The nearer of two overlapping polygons wins, whichever is drawn first; with the "equal" depth test
// only the same depth passes.
TEST(gpu3d_depth_test) {
    Cpu cpu = powered();
    identity_scene(cpu);
    quad(cpu, kOpaqueBoth, rgb(0, 31, 0), -0x1000, -0x1000, 0, 0x1000, -0x800);  // left half, near
    quad(cpu, kOpaqueBoth, rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0x800);  // all, far
    swap_and_render(cpu);
    CHECK_EQ(px(30, 96), kGreen3d);
    CHECK_EQ(px(200, 96), kRed3d);
    quad(cpu, kOpaqueBoth, rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0x800);
    quad(cpu, kOpaqueBoth, rgb(0, 31, 0), -0x1000, -0x1000, 0, 0x1000, -0x800);
    swap_and_render(cpu);
    CHECK_EQ(px(30, 96), kGreen3d);
    CHECK_EQ(px(200, 96), kRed3d);
    // Depth "equal" (attribute bit 14): a blue quad at the red one's depth replaces it, at another not.
    quad(cpu, kOpaqueBoth, rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0x800);
    quad(cpu, kOpaqueBoth | 0x4000, rgb(0, 0, 31), 0, -0x1000, 0x1000, 0x1000, 0x800);
    quad(cpu, kOpaqueBoth | 0x4000, rgb(0, 31, 0), -0x1000, -0x1000, 0, 0x1000, 0);
    swap_and_render(cpu);
    CHECK_EQ(px(200, 96), kBlue3d);
    CHECK_EQ(px(30, 96), kRed3d);
}

// Clipping: a triangle reaching past the left edge becomes a quad (4 vertices); far-plane polygons are
// dropped unless attribute bit 12 asks for them to be clipped.
TEST(gpu3d_clipping) {
    Cpu cpu = powered();
    identity_scene(cpu);
    gx(cpu, 0x29, {kOpaqueBoth});
    gx(cpu, 0x40, {0});
    gx(cpu, 0x20, {rgb(31, 0, 0)});
    gx(cpu, 0x23, {vtx16(-0x3000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0x1000, 0x1000), 0});
    CHECK_EQ(read32(cpu, 0x04000604), 1u | (4u << 16));
    // One vertex past the far plane (z = 1.5 > w): the triangle is dropped, or clipped with bit 12.
    for (uint32_t attr : {kOpaqueBoth, kOpaqueBoth | 0x1000}) {
        gx(cpu, 0x29, {attr});
        gx(cpu, 0x40, {0});
        gx(cpu, 0x23, {vtx16(-0x1000, -0x1000), 0});
        gx(cpu, 0x23, {vtx16(0x1000, -0x1000), 0});
        gx(cpu, 0x23, {vtx16(0, 0x1000), 0x1800});
    }
    CHECK_EQ(read32(cpu, 0x04000604) & 0xFFF, 2u);
    gx(cpu, 0x29, {kOpaqueBoth | 0x1000});
    big_triangle(cpu, kOpaqueBoth | 0x1000, rgb(0, 31, 0), 0x1800);
    CHECK_EQ(read32(cpu, 0x04000604) & 0xFFF, 2u);  // entirely beyond: nothing left after clipping
    swap_and_render(cpu);
    CHECK_EQ(px(250, 150), kRed3d);
    CHECK_EQ(px(5, 20), kAlpha31);
}

// Textures: an 8x8 direct-color texture (left half red, right half blue) stretched over the screen, and a
// 16-color one whose color 0 is transparent.
TEST(gpu3d_textures) {
    Cpu cpu = powered();
    identity_scene(cpu, 1);  // texture mapping on
    write8(cpu, 0x04000240, 0x80);  // bank A to the CPU (LCDC) to write the texture
    write8(cpu, 0x04000244, 0x80);  // bank E likewise for the palette
    for (int t = 0; t < 8; ++t)
        for (int s = 0; s < 8; ++s) write16(cpu, 0x06800000 + 2u * (t * 8 + s), static_cast<uint16_t>(0x8000 | (s < 4 ? 0x001F : 0x7C00)));
    // 16 colors at 0x80: 8x8 texels of 4 bits; left half color 0, right half color 1 (green).
    for (int t = 0; t < 8; ++t) {
        write16(cpu, 0x06800080 + 4u * t, 0x0000);
        write16(cpu, 0x06800082 + 4u * t, 0x1111);
    }
    write16(cpu, 0x06880002, 0x03E0);
    write8(cpu, 0x04000240, 0x83);  // bank A: texture slot 0
    write8(cpu, 0x04000244, 0x83);  // bank E: texture palette slots 0-3
    gx(cpu, 0x2A, {7u << 26});  // direct color, 8x8, at 0
    quad(cpu, kOpaqueBoth, rgb(31, 31, 31), -0x1000, -0x1000, 0x1000, 0x1000, 0, 8 * 16, 8 * 16);
    swap_and_render(cpu);
    CHECK_EQ(px(64, 96), kRed3d);
    CHECK_EQ(px(200, 96), kBlue3d);
    // White vertex color times the texel: unchanged. Half-bright vertex color halves it (modulation).
    gx(cpu, 0x2A, {(3u << 26) | (1u << 29) | (0x80 >> 3)});  // 16 colors, color 0 transparent
    gx(cpu, 0x2B, {0});
    quad(cpu, kOpaqueBoth, rgb(31, 31, 31), -0x1000, -0x1000, 0x1000, 0x1000, 0, 8 * 16, 8 * 16);
    swap_and_render(cpu);
    CHECK_EQ(px(64, 96), kAlpha31);  // transparent texel: the clear plane
    CHECK_EQ(px(200, 96), kGreen3d);
    gx(cpu, 0x2A, {7u << 26});
    quad(cpu, kOpaqueBoth, rgb(15, 15, 15), -0x1000, -0x1000, 0x1000, 0x1000, 0, 8 * 16, 8 * 16);
    swap_and_render(cpu);
    CHECK_EQ(px(64, 96), kAlpha31 | 0x1F);  // ((63 + 1) * (31 + 1) - 1) >> 6 = 31
}

// Translucency: blended over the opaque pixel with the polygon's alpha; a second translucent polygon of
// the same ID does not blend again, one of another ID does.
TEST(gpu3d_translucency) {
    Cpu cpu = powered();
    identity_scene(cpu, 8);  // alpha blending on
    quad(cpu, kOpaqueBoth, rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0x800);
    const uint32_t half = (15u << 16) | 0xC0 | (1u << 24);  // alpha 15, polygon ID 1
    quad(cpu, half, rgb(0, 31, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0);
    quad(cpu, half, rgb(0, 31, 0), -0x1000, -0x1000, 0x1000, 0x1000, -0x400);
    swap_and_render(cpu);
    // (63 * 16 + 0 * 16) >> 5 = 31 for both channels; alpha max(15, 31) = 31.
    CHECK_EQ(px(128, 96), kAlpha31 | 0x1F1F);
    quad(cpu, kOpaqueBoth, rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0x800);
    quad(cpu, half, rgb(0, 31, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0);
    quad(cpu, (15u << 16) | 0xC0 | (2u << 24), rgb(0, 31, 0), -0x1000, -0x1000, 0x1000, 0x1000, -0x400);
    swap_and_render(cpu);
    // Again: green (63 * 16 + 31 * 16) >> 5 = 47, red 31 * 16 >> 5 = 15.
    CHECK_EQ(px(128, 96), kAlpha31 | (47u << 8) | 15u);
    // Over a transparent clear plane (alpha 0) nothing is blended: the polygon's color and alpha.
    write32(cpu, 0x04000350, 0);
    quad(cpu, half, rgb(0, 31, 0), 0, -0x1000, 0x1000, 0x1000, 0);  // right half
    swap_and_render(cpu);
    CHECK_EQ(px(200, 96), (15u << 24) | 0x3F00);
    CHECK_EQ(px(30, 96), 0u);
}

// Commands after SWAP_BUFFERS wait in the FIFO until VBlank, then run.
TEST(gpu3d_swap_waits_for_vblank) {
    Cpu cpu = powered();
    identity_scene(cpu);
    gx(cpu, 0x50, {0});
    gx(cpu, 0x10, {1});
    gx(cpu, 0x1C, {kOne, 0, 0});
    CHECK_EQ(clip_matrix(cpu, 12), 0u);
    CHECK_EQ((gxstat(cpu) >> 16) & 0x1FF, 4u);  // MTX_MODE and the three parameters of MTX_TRANS
    CHECK_EQ(gxstat(cpu) & (1u << 26), 0u);     // not empty
    frame(cpu);
    CHECK_EQ(clip_matrix(cpu, 12), kOne);
    CHECK(gxstat(cpu) & (1u << 26));
}

// Lighting: a light shining along -Z onto a normal facing +Z with a red diffuse material.
// Diffuse level 511 (of 512): red = (31 * 31 * 511) >> 14 = 29, which reaches the frame as 2 * 29 + 1 = 59.
// A normal facing away gets no light: black (no emission, no ambient).
TEST(gpu3d_lighting) {
    Cpu cpu = powered();
    identity_scene(cpu);
    gx(cpu, 0x32, {(0x200u << 20)});        // light 0: direction (0, 0, -1.0)
    gx(cpu, 0x33, {rgb(31, 31, 31)});       // light 0: white
    gx(cpu, 0x30, {rgb(31, 0, 0)});         // diffuse red, ambient black
    gx(cpu, 0x31, {0});                     // no specular, no emission
    gx(cpu, 0x29, {kOpaqueBoth | 1});       // light 0 on
    gx(cpu, 0x40, {0});
    gx(cpu, 0x21, {0x1FFu << 20});          // normal (0, 0, 0.998)
    gx(cpu, 0x23, {vtx16(-0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0, 0x1000), 0});
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kAlpha31 | 59u);
    gx(cpu, 0x29, {kOpaqueBoth | 1});
    gx(cpu, 0x40, {0});
    gx(cpu, 0x21, {0x200u << 20});          // normal (0, 0, -1.0)
    gx(cpu, 0x23, {vtx16(-0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0x1000, -0x1000), 0});
    gx(cpu, 0x23, {vtx16(0, 0x1000), 0});
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kAlpha31);
}

// BOX_TEST, POS_TEST and VEC_TEST with identity matrices.
TEST(gpu3d_tests) {
    Cpu cpu = powered();
    identity_scene(cpu);
    gx(cpu, 0x70, {vtx16(-0x800, -0x800), vtx16(-0x800, 0x1000), vtx16(0x1000, 0x1000)});  // -0.5..0.5
    CHECK(gxstat(cpu) & 2);
    gx(cpu, 0x70, {vtx16(0x2000, 0), vtx16(0, 0x1000), vtx16(0x1000, 0x1000)});  // x 2..3: outside
    CHECK_EQ(gxstat(cpu) & 2, 0u);
    gx(cpu, 0x71, {vtx16(0x800, 0x400), 0});
    CHECK_EQ(read32(cpu, 0x04000620), 0x800u);
    CHECK_EQ(read32(cpu, 0x04000624), 0x400u);
    CHECK_EQ(read32(cpu, 0x04000628), 0u);
    CHECK_EQ(read32(cpu, 0x0400062C), kOne);
    gx(cpu, 0x72, {0x100});  // normal (0.5, 0, 0)
    CHECK_EQ(read32(cpu, 0x04000630), 0x800u);
    CHECK_EQ(read32(cpu, 0x04000634), 0u);
}

// The 3D frame as BG0 of engine A, the frame after the swap; a translucent 3D pixel blends with the
// backdrop (2nd target) by its own alpha.
TEST(gpu3d_on_screen) {
    Cpu cpu = powered();
    identity_scene(cpu, 8);
    write32(cpu, 0x04000350, 0);  // transparent clear plane
    write16(cpu, 0x05000000, 0x7C00);  // engine A backdrop blue
    write32(cpu, 0x04000000, 0x00010108);  // display on, mode 0, BG0 = 3D
    write16(cpu, 0x04000050, 0x2000);  // backdrop is a 2nd target
    quad(cpu, (15u << 16) | 0xC0, rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0);
    gx(cpu, 0x50, {0});
    frame(cpu);
    frame(cpu);
    // (31 * 16 + 0 * 16) >> 5 = 15 red, 15 blue: 6 bits 30 -> 8 bits 121 (0x79).
    const uint32_t c = ds::gpu2d_engine_output(0)[96 * 256 + 128];
    CHECK_EQ(c, 0xFF790079u);
    // Scrolled by BG0HOFS: the left edge of the screen shows the backdrop where the frame ends.
    quad(cpu, kOpaqueBoth, rgb(31, 0, 0), -0x1000, -0x1000, 0, 0x1000, 0);  // left half
    gx(cpu, 0x50, {0});
    frame(cpu);
    write16(cpu, 0x04000010, 0x1F0);  // -16
    frame(cpu);
    CHECK_EQ(ds::gpu2d_engine_output(0)[96 * 256 + 8], 0xFF0000FBu);   // nothing scrolled in: backdrop
    CHECK_EQ(ds::gpu2d_engine_output(0)[96 * 256 + 100], 0xFFFB0000u);  // frame x 84: red
    CHECK_EQ(ds::gpu2d_engine_output(0)[96 * 256 + 143], 0xFFFB0000u);  // frame x 127: the last red one
    CHECK_EQ(ds::gpu2d_engine_output(0)[96 * 256 + 144], 0xFF0000FBu);
}

// Display capture of the 3D frame (256x192) into bank B; the enable bit clears when it is done.
TEST(gpu3d_display_capture) {
    Cpu cpu = powered();
    identity_scene(cpu);
    write8(cpu, 0x04000241, 0x80);  // bank B: LCDC
    write32(cpu, 0x04000000, 0x00010108);
    big_triangle(cpu, kOpaqueBoth, rgb(31, 0, 0));
    gx(cpu, 0x50, {0});
    frame(cpu);
    write32(cpu, 0x04000064, 0x80000000u | (1u << 24) | (3u << 20) | (1u << 16));
    frame(cpu);
    frame(cpu);
    CHECK_EQ(read32(cpu, 0x04000064) & 0x80000000u, 0u);
    CHECK_EQ(read16(cpu, 0x06820000 + (96 * 256 + 128) * 2), 0x801Fu);
    CHECK_EQ(read16(cpu, 0x06820000 + (2 * 256 + 2) * 2), 0x8000u);  // black clear plane, alpha 31
    // Into a bank that is not mapped to the CPU nothing is written, but the capture ends all the same.
    write16(cpu, 0x06820000 + (96 * 256 + 128) * 2, 0x1234);
    write8(cpu, 0x04000241, 0x83);  // bank B: texture slot 0
    write32(cpu, 0x04000064, 0x80000000u | (1u << 24) | (3u << 20) | (1u << 16));
    frame(cpu);
    frame(cpu);
    CHECK_EQ(read32(cpu, 0x04000064) & 0x80000000u, 0u);
    write8(cpu, 0x04000241, 0x80);
    CHECK_EQ(read16(cpu, 0x06820000 + (96 * 256 + 128) * 2), 0x1234u);
}

// Fog: a polygon with the fog flag at full density takes the fog color; edge marking colors the
// border pixels of an opaque polygon by its ID (8 -> edge color 1).
TEST(gpu3d_fog_and_edges) {
    Cpu cpu = powered();
    identity_scene(cpu, 0x80);  // fog on, shift 0
    write32(cpu, 0x04000358, rgb(0, 0, 31) | (31u << 16));
    write16(cpu, 0x0400035C, 0);
    for (int i = 0; i < 32; i += 4) write32(cpu, 0x04000360 + i, 0x7F7F7F7F);
    big_triangle(cpu, kOpaqueBoth | 0x8000, rgb(31, 0, 0));
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kBlue3d);
    big_triangle(cpu, kOpaqueBoth, rgb(31, 0, 0));
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kRed3d);

    identity_scene(cpu, 0x20);  // edge marking
    write16(cpu, 0x04000332, rgb(0, 31, 0));
    big_triangle(cpu, kOpaqueBoth | (8u << 24), rgb(31, 0, 0));
    swap_and_render(cpu);
    CHECK_EQ(px(61, 100), kGreen3d);
    CHECK_EQ(px(128, 100), kRed3d);
}

// Shadow volume: the mask (ID 0) marks where it is hidden behind the red quad (left half); the shadow
// polygon in front then darkens only there.
TEST(gpu3d_shadow) {
    Cpu cpu = powered();
    identity_scene(cpu, 8);
    quad(cpu, kOpaqueBoth | (1u << 24), rgb(31, 0, 0), -0x1000, -0x1000, 0x1000, 0x1000, 0);
    const uint32_t shadow = (15u << 16) | 0xC0 | 0x30;  // alpha 15, shadow polygon
    quad(cpu, shadow, 0, -0x1000, -0x1000, 0, 0x1000, 0x800);                    // mask, behind
    quad(cpu, shadow | (2u << 24), 0, -0x1000, -0x1000, 0x1000, 0x1000, -0x800);  // shadow, in front
    swap_and_render(cpu, 1);  // translucent ones in the order given
    CHECK_EQ(px(30, 96), kAlpha31 | 31u);  // 63 * (31 - 15) >> 5 = 31
    CHECK_EQ(px(200, 96), kRed3d);
}

// Strips: a triangle strip of four vertices gives two triangles that both face the front (0-1-2, 2-1-3),
// a quad strip of six gives two quads (0-1-3-2, 2-3-5-4).
TEST(gpu3d_strips) {
    Cpu cpu = powered();
    identity_scene(cpu);
    gx(cpu, 0x29, {(31u << 16) | 0x80});  // front side only
    gx(cpu, 0x40, {2});
    gx(cpu, 0x20, {rgb(31, 0, 0)});
    for (uint32_t v : {vtx16(-0x1000, -0x1000), vtx16(0x1000, -0x1000), vtx16(-0x1000, 0x1000), vtx16(0x1000, 0x1000)})
        gx(cpu, 0x23, {v, 0});
    CHECK_EQ(read32(cpu, 0x04000604) & 0xFFF, 2u);
    swap_and_render(cpu);
    CHECK_EQ(px(30, 150), kRed3d);
    CHECK_EQ(px(220, 40), kRed3d);

    gx(cpu, 0x29, {(31u << 16) | 0x80});
    gx(cpu, 0x40, {3});
    gx(cpu, 0x20, {rgb(0, 31, 0)});
    for (uint32_t v : {vtx16(-0x1000, 0x1000), vtx16(-0x1000, -0x1000), vtx16(0, 0x1000), vtx16(0, -0x1000),
                       vtx16(0x1000, 0x1000), vtx16(0x1000, -0x1000)})
        gx(cpu, 0x23, {v, 0});
    CHECK_EQ(read32(cpu, 0x04000604) & 0xFFF, 2u);
    swap_and_render(cpu);
    CHECK_EQ(px(30, 96), kGreen3d);
    CHECK_EQ(px(220, 96), kGreen3d);
}

// A 4x4-compressed texture (8x8: four blocks). Texel data in slot 0, the blocks' palette words in slot 1.
// Palette: red, blue, -, green. Block 0: texel value 2 in mode 1 (half red, half blue); block 1: value 3
// in mode 0 (transparent); block 2: value 3 in mode 2 (the fourth color); block 3: value 1 (blue).
TEST(gpu3d_compressed_texture) {
    Cpu cpu = powered();
    identity_scene(cpu, 1);
    write8(cpu, 0x04000240, 0x80);
    write8(cpu, 0x04000241, 0x80);
    write8(cpu, 0x04000244, 0x80);
    const uint32_t texels[4] = {0xAAAAAAAA, 0xFFFFFFFF, 0xFFFFFFFF, 0x55555555};
    const uint16_t infos[4] = {0x4000, 0x0000, 0x8000, 0x0000};
    for (int b = 0; b < 4; ++b) {
        write32(cpu, 0x06800000 + 4u * b, texels[b]);
        write16(cpu, 0x06820000 + 2u * b, infos[b]);
    }
    write16(cpu, 0x06880000, 0x001F);
    write16(cpu, 0x06880002, 0x7C00);
    write16(cpu, 0x06880006, 0x03E0);
    write8(cpu, 0x04000240, 0x83);  // slot 0
    write8(cpu, 0x04000241, 0x8B);  // slot 1
    write8(cpu, 0x04000244, 0x83);
    gx(cpu, 0x2A, {5u << 26});
    quad(cpu, kOpaqueBoth, rgb(31, 31, 31), -0x1000, -0x1000, 0x1000, 0x1000, 0, 8 * 16, 8 * 16);
    swap_and_render(cpu);
    CHECK_EQ(px(64, 48), kAlpha31 | 0x1F001F);  // (31 + 0) / 2 = 15 per channel: 6 bits 31
    CHECK_EQ(px(200, 48), kAlpha31);             // transparent: the clear plane
    CHECK_EQ(px(64, 150), kGreen3d);
    CHECK_EQ(px(200, 150), kBlue3d);
}

// Perspective: W grows from 1 on the left to 2 on the right (projection: w = z + 1). At the screen's
// middle the texture coordinate is 1/3 of the way, not 1/2: s = 16 * 0.335 = 5.4 (texels 0-5 red).
TEST(gpu3d_perspective_texture) {
    Cpu cpu = powered();
    identity_scene(cpu, 1);
    write8(cpu, 0x04000240, 0x80);
    for (int t = 0; t < 8; ++t)
        for (int s = 0; s < 16; ++s) write16(cpu, 0x06800000 + 2u * (t * 16 + s), static_cast<uint16_t>(0x8000 | (s < 6 ? 0x001F : 0x7C00)));
    write8(cpu, 0x04000240, 0x83);
    gx(cpu, 0x10, {0});
    gx(cpu, 0x16, {kOne, 0, 0, 0, 0, kOne, 0, 0, 0, 0, kOne, kOne, 0, 0, 0, kOne});  // w = z + 1
    gx(cpu, 0x2A, {(7u << 26) | (1u << 20)});  // direct color, 16x8
    gx(cpu, 0x29, {kOpaqueBoth});
    gx(cpu, 0x40, {1});
    gx(cpu, 0x20, {rgb(31, 31, 31)});
    const struct { int32_t x, y, z, s, t; } v[4] = {
        {-0x1000, -0x1000, 0, 0, 8 * 16}, {0x2000, -0x2000, 0x1000, 16 * 16, 8 * 16},
        {0x2000, 0x2000, 0x1000, 16 * 16, 0}, {-0x1000, 0x1000, 0, 0, 0}};
    for (const auto& e : v) {
        gx(cpu, 0x22, {vtx16(e.s, e.t)});
        gx(cpu, 0x23, {vtx16(e.x, e.y), static_cast<uint32_t>(e.z)});
    }
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kRed3d);
    CHECK_EQ(px(200, 96), kBlue3d);
}

// Toon shading replaces the vertex color by the toon table entry of its red component (6 bits / 2);
// highlight shading sets green and blue to red and adds the entry.
TEST(gpu3d_toon_and_highlight) {
    Cpu cpu = powered();
    identity_scene(cpu);
    write16(cpu, 0x04000380 + 2 * 10, static_cast<uint16_t>(rgb(0, 10, 0)));  // red 10 -> 6 bits 21 -> entry 10
    big_triangle(cpu, kOpaqueBoth | 0x20, rgb(10, 0, 0));
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kAlpha31 | (21u << 8));
    write32(cpu, 0x04000060, 2);  // highlight
    big_triangle(cpu, kOpaqueBoth | 0x20, rgb(10, 0, 0));
    swap_and_render(cpu);
    CHECK_EQ(px(128, 96), kAlpha31 | 21u | (42u << 8) | (21u << 16));
}
