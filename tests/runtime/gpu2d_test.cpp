// The 2D engines with hand-made graphics: register, VRAM and palette set-ups whose pixels follow from
// GBATEK "DS Video". Colors on screen: a 5-bit channel c becomes 6 bits (c * 2), then 8 bits
// (c6 * 4 + c6 / 16): 31 -> 251 (0xFB), 15 -> 121 (0x79).

#include "gpu2d.hpp"
#include "png.hpp"
#include "hw.hpp"
#include "recomp/ops.hpp"
#include "fixtures.hpp"
#include "test.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace recomp;
using namespace fixtures;

namespace {

constexpr uint32_t kRed = 0xFFFB0000u, kGreen = 0xFF00FB00u, kBlue = 0xFF0000FBu, kWhite = 0xFFFBFBFBu;

uint32_t pixel(int engine, int x, int y) { return ds::gpu2d_engine_output(engine)[static_cast<size_t>(y) * 256 + x]; }

void frame(Cpu& cpu) { ds::advance(cpu, ds::kFrameCycles); }

// LCD on, both engines on; `swap`: engine A on the upper screen.
Cpu powered(bool swap = false) {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x0203u | (swap ? 0x8000u : 0));
    return cpu;
}

void hide_all_objs(Cpu& cpu, uint32_t oam) {
    for (int i = 0; i < 128; ++i) write16(cpu, oam + 8 * i, 0x0200);  // not affine, disabled
}

}  // namespace

// Text BGs: a 16-color tile with horizontal flip on BG0, a 256-color tile with an extended palette on
// BG1 behind it, the backdrop elsewhere.
TEST(gpu2d_text_bgs) {
    Cpu cpu = powered();
    write8(cpu, 0x04000240, 0x81);  // bank A: engine A BG at 0
    write8(cpu, 0x04000244, 0x80);  // bank E: LCDC, to write the extended palette
    write16(cpu, 0x05000000, 0x001F);           // backdrop red
    write16(cpu, 0x05000000 + 2 * 35, 0x03E0);  // palette 2, color 3: green
    // BG0: char base 0x4000, screen base 0. Tile 1, row 0: pixel 0 has color 3.
    write16(cpu, 0x04000008, 1 << 2);
    write16(cpu, 0x06004000 + 32, 0x0003);  // byte writes to VRAM are ignored, as on hardware
    write16(cpu, 0x06000000, 0x2401);  // tile 1, h-flip, palette 2
    // BG1: 256 colors, char base 0x8000, screen base 0x800, priority 1. Tile 0, row 0: pixel 2 is 5.
    write16(cpu, 0x0400000A, 0x80 | (2 << 2) | (1 << 8) | 1);
    write16(cpu, 0x06008002, 0x0005);
    write16(cpu, 0x06000800, 0x1000);  // tile 0, extended palette 1
    write16(cpu, 0x06880000 + 0x2000 + 2 * (256 + 5), 0x7C00);  // slot 1, palette 1, color 5: blue
    write8(cpu, 0x04000244, 0x84);  // bank E: engine A BG extended palettes
    write32(cpu, 0x04000000, 0x40010300);  // display on, mode 0, BG0 + BG1, extended palettes
    frame(cpu);
    CHECK_EQ(pixel(0, 0, 0), kRed);
    CHECK_EQ(pixel(0, 2, 0), kBlue);
    CHECK_EQ(pixel(0, 7, 0), kGreen);
    CHECK_EQ(pixel(0, 10, 0), 0xFF000000u);  // the next tile of BG1: palette 0, color 5 (black)
    CHECK_EQ(pixel(0, 7, 1), kRed);
    write16(cpu, 0x04000010, 1);  // BG0 scrolled by one pixel
    frame(cpu);
    CHECK_EQ(pixel(0, 6, 0), kGreen);
    CHECK_EQ(pixel(0, 7, 0), kRed);
}

// A semi-transparent OBJ on engine B blends with the backdrop (second target); bitmap OBJs blend with
// their own alpha; master brightness darkens the whole line.
TEST(gpu2d_objs_and_effects) {
    Cpu cpu = powered();
    write8(cpu, 0x04000242, 0x84);  // bank C: engine B BG
    write8(cpu, 0x04000243, 0x84);  // bank D: engine B OBJ
    hide_all_objs(cpu, 0x07000400);
    write16(cpu, 0x05000400, 0x7C00);            // engine B backdrop blue
    write16(cpu, 0x05000600 + 2 * 17, 0x001F);   // engine B OBJ palette 1, color 1: red
    for (int i = 0; i < 4; i += 2) write16(cpu, 0x06600000 + i, 0x1111);  // tile 0, row 0: color 1
    write16(cpu, 0x07000400, 4 | (1 << 10));     // OBJ 0: y 4, semi-transparent, 8x8, 16 colors
    write16(cpu, 0x07000402, 16);                // x 16
    write16(cpu, 0x07000404, 1 << 12);           // tile 0, palette 1
    // OBJ 1: bitmap 8x8 at (40, 4), alpha 3 (weight 4/16), 1D bitmap mapping, tile 8 (1024 bytes in).
    write16(cpu, 0x07000408, 4 | (3 << 10));
    write16(cpu, 0x0700040A, 40);
    write16(cpu, 0x0700040C, 8 | (3 << 12));
    for (int x = 0; x < 8; ++x) write16(cpu, 0x06600000 + 8 * 128 + 2 * x, 0x83E0);  // green, opaque
    write16(cpu, 0x04001050, 0x2000);  // second target: backdrop
    write16(cpu, 0x04001052, 0x0808);  // EVA 8, EVB 8
    write32(cpu, 0x04001000, 0x00011050);  // display on, OBJ on, 1D tiles, 1D bitmaps
    frame(cpu);
    CHECK_EQ(pixel(1, 15, 4), kBlue);
    CHECK_EQ(pixel(1, 16, 4), 0xFF790079u);  // (31,0,0) and (0,0,31) half each: (15,0,15)
    CHECK_EQ(pixel(1, 23, 4), 0xFF790079u);
    CHECK_EQ(pixel(1, 24, 4), kBlue);
    CHECK_EQ(pixel(1, 16, 5), kBlue);         // row 1 of the tile is empty
    // Bitmap OBJ: green * 4/16 + blue * 12/16 = (0, 7, 23) -> 6 bits (0, 14, 46) -> 8 bits (0, 56, 186)
    CHECK_EQ(pixel(1, 40, 4), 0xFF0038BAu);
    write16(cpu, 0x0400106C, (2 << 14) | 16);  // master brightness: fully darkened
    frame(cpu);
    CHECK_EQ(pixel(1, 15, 4), 0xFF000000u);
    CHECK_EQ(pixel(1, 16, 4), 0xFF000000u);
}

// Window 0 shows only the effect (no BG0) in x 8-15: the backdrop there is brightened to white; outside
// BG0 shows without effects.
TEST(gpu2d_window_and_brighten) {
    Cpu cpu = powered();
    write8(cpu, 0x04000240, 0x81);
    write16(cpu, 0x05000000, 0x001F);  // backdrop red
    write16(cpu, 0x05000002, 0x03E0);  // palette 0, color 1: green
    for (int row = 0; row < 8; ++row)
        for (int i = 0; i < 4; i += 2) write16(cpu, 0x06000000 + 32 + 4 * row + i, 0x1111);  // tile 1: color 1
    for (int t = 0; t < 32 * 32; ++t) write16(cpu, 0x06008000 + 2 * t, 1);           // map: tile 1 everywhere
    write16(cpu, 0x04000008, 16 << 8);  // BG0: char base 0, screen base 0x8000
    write16(cpu, 0x04000040, (8 << 8) | 16);  // WIN0H: x 8 to 16
    write16(cpu, 0x04000044, (0 << 8) | 192); // WIN0V: lines 0 to 192
    write16(cpu, 0x04000048, 0x20);  // inside window 0: effects only
    write16(cpu, 0x0400004A, 0x01);  // outside: BG0 only
    write16(cpu, 0x04000050, 0x20 | (2 << 6));  // brighten the backdrop
    write16(cpu, 0x04000054, 16);
    write32(cpu, 0x04000000, 0x00012100);  // display on, BG0, window 0
    frame(cpu);
    CHECK_EQ(pixel(0, 7, 50), kGreen);
    CHECK_EQ(pixel(0, 8, 50), kWhite);
    CHECK_EQ(pixel(0, 15, 50), kWhite);
    CHECK_EQ(pixel(0, 16, 50), kGreen);
}

// A direct-color bitmap BG (mode 5, BG3) scaled 2x horizontally, starting at x 8; the reference point
// moves by PD each line.
TEST(gpu2d_affine_bitmap) {
    Cpu cpu = powered();
    write8(cpu, 0x04000240, 0x81);
    write16(cpu, 0x05000000, 0x7C00);  // backdrop blue
    write16(cpu, 0x06000000 + 2 * 8, 0x801F);              // (8, 0) red
    write16(cpu, 0x06000000 + 2 * 9, 0x83E0);              // (9, 0) green
    write16(cpu, 0x06000000 + 2 * (2 * 256 + 8), 0x801F);  // (8, 2) red
    write16(cpu, 0x0400000E, 0x4084);  // BG3: direct-color bitmap, 256x256, base 0
    write16(cpu, 0x04000030, 0x0080);  // PA: half a pixel per pixel
    write16(cpu, 0x04000032, 0);
    write16(cpu, 0x04000034, 0);
    write16(cpu, 0x04000036, 0x0100);  // PD: one line per line
    write32(cpu, 0x04000038, 8 << 8);  // X reference: 8
    write32(cpu, 0x0400003C, 0);
    write32(cpu, 0x04000000, 0x00010805);  // display on, mode 5, BG3
    frame(cpu);
    CHECK_EQ(pixel(0, 0, 0), kRed);
    CHECK_EQ(pixel(0, 1, 0), kRed);
    CHECK_EQ(pixel(0, 2, 0), kGreen);
    CHECK_EQ(pixel(0, 3, 0), kGreen);
    CHECK_EQ(pixel(0, 4, 0), kBlue);
    CHECK_EQ(pixel(0, 0, 1), kBlue);
    CHECK_EQ(pixel(0, 1, 2), kRed);
}

// Display mode 2 shows a VRAM bank; POWCNT1 bit 15 puts engine A on the upper screen.
TEST(gpu2d_vram_display_and_swap) {
    Cpu cpu = powered(true);
    write8(cpu, 0x04000241, 0x80);  // bank B: LCDC
    write16(cpu, 0x06820000 + 2 * (3 * 256 + 5), 0x7FFF);
    write32(cpu, 0x04000000, (2u << 16) | (1u << 18));  // VRAM display of bank B
    write16(cpu, 0x05000400, 0x001F);                   // engine B: backdrop red
    write32(cpu, 0x04001000, 0x00010000);
    frame(cpu);
    CHECK_EQ(pixel(0, 5, 3), kWhite);
    CHECK_EQ(pixel(0, 6, 3), 0xFF000000u);
    CHECK_EQ(ds::screens.top[3 * 256 + 5], kWhite);
    CHECK_EQ(ds::screens.bottom[0], kRed);
    write32(cpu, 0x04000304, 0x0203);  // no swap: engine A below
    frame(cpu);
    CHECK_EQ(ds::screens.bottom[3 * 256 + 5], kWhite);
    CHECK_EQ(ds::screens.top[0], kRed);
}

// The PNG checksums against known values (PNG spec: the CRC of an empty IEND chunk; Adler-32 of
// "Wikipedia" from RFC 1950's algorithm), and the file layout of a picture that needs several stored blocks.
TEST(png_encoder) {
    const uint8_t iend[] = {'I', 'E', 'N', 'D'};
    CHECK_EQ(ds::crc32(iend, 4), 0xAE426082u);
    const uint8_t wiki[] = {'W', 'i', 'k', 'i', 'p', 'e', 'd', 'i', 'a'};
    CHECK_EQ(ds::adler32(wiki, 9), 0x11E60398u);

    std::vector<uint32_t> pixels(200 * 150);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = 0xFF000000u | static_cast<uint32_t>(i * 2654435761u >> 8);
    const std::vector<uint8_t> png = ds::encode_png(pixels.data(), 200, 150);
    const size_t raw = 150 * (1 + 3 * 200);  // 90150 bytes: two stored blocks
    CHECK_EQ(png.size(), 8 + 25 + (12 + 2 + 2 * 5 + raw + 4) + 12);
    CHECK_EQ(png[0], 0x89);
    CHECK_EQ(png[12], 'I');
    CHECK_EQ(png[19], 200);  // width, big-endian
    CHECK_EQ(png[23], 150);
    CHECK_EQ(png[24], 8);
    CHECK_EQ(png[25], 2);
    const size_t idat = 8 + 25 + 8;  // the zlib stream
    CHECK_EQ(png[idat], 0x78);
    CHECK_EQ((png[idat] * 256 + png[idat + 1]) % 31, 0);
    CHECK_EQ(png[idat + 2], 0);     // first block: not final
    CHECK_EQ(png[idat + 3], 0xFF);  // 65535 bytes
    CHECK_EQ(png[idat + 4], 0xFF);
    CHECK_EQ(png[idat + 2 + 5 + 65535], 1);  // second block: final
    CHECK_EQ(png[png.size() - 8], 'I');
}

// The text picture: a white top screen and a black bottom screen with a white upper-left quarter.
TEST(screens_text_picture) {
    ds::Screens s;
    s.top.fill(0xFFFFFFFFu);
    s.bottom.fill(0xFF000000u);
    for (int y = 0; y < 96; ++y)
        for (int x = 0; x < 128; ++x) s.bottom[y * 256 + x] = 0xFFFFFFFFu;
    const std::string t = ds::screens_text(s, 4, 2);
    CHECK(t == std::string("  top screen: 1 colors; most common: #ffffff 100%\n"
                            "  +----+\n  |@@@@|\n  |@@@@|\n  +----+\n"
                            "  bottom screen: 2 colors; most common: #000000 75% #ffffff 25%\n"
                            "  +----+\n  |@@  |\n  |    |\n  +----+\n"));
    if (t.find("|@@  |") == std::string::npos) std::fprintf(stderr, "%s", t.c_str());
}

// Normal OBJs take a fast path (a tile row at a time); affine ones with the identity matrix the general
// one. Both must give the same picture for random sizes, color depths, mappings, tiles and positions.
TEST(gpu2d_obj_fast_path_matches_affine) {
    Cpu cpu = powered();
    write8(cpu, 0x04000241, 0x82);  // bank B: engine A OBJ
    uint32_t seed = 12345;
    auto rnd = [&] { return seed = seed * 1664525u + 1013904223u, seed >> 8; };
    for (uint32_t a = 0; a < 0x20000; a += 2) write16(cpu, 0x06400000 + a, static_cast<uint16_t>(rnd()));
    for (uint32_t a = 0; a < 0x200; a += 2) write16(cpu, 0x05000200 + a, static_cast<uint16_t>(rnd()) & 0x7FFF);
    hide_all_objs(cpu, 0x07000000);
    write16(cpu, 0x07000006, 0x100);  // affine parameters 0: identity
    write16(cpu, 0x0700000E, 0);
    write16(cpu, 0x07000016, 0);
    write16(cpu, 0x0700001E, 0x100);
    int mismatches = 0;
    for (int trial = 0; trial < 300 && mismatches == 0; ++trial) {
        const uint32_t shape = rnd() % 3, size = rnd() % 4, c256 = rnd() & 1, one_d = rnd() & 1, step = rnd() % 4;
        const uint32_t y = rnd() % 192, x = (rnd() % 400 + 512 - 72) & 0x1FF, tile = rnd() % 1024, pal = rnd() % 16;
        const uint32_t prio = rnd() % 4;
        write32(cpu, 0x04000000, 0x00011000u | (one_d << 4) | (step << 20));
        write16(cpu, 0x07000000, static_cast<uint16_t>(y | (c256 << 13) | (shape << 14)));
        write16(cpu, 0x07000002, static_cast<uint16_t>(x | (size << 14)));
        write16(cpu, 0x07000004, static_cast<uint16_t>(tile | (prio << 10) | (pal << 12)));
        frame(cpu);
        const ds::ScreenBuffer fast = ds::gpu2d_engine_output(0);
        write16(cpu, 0x07000000, static_cast<uint16_t>(y | 0x100 | (c256 << 13) | (shape << 14)));  // affine, parameters 0
        frame(cpu);
        const ds::ScreenBuffer& general = ds::gpu2d_engine_output(0);
        for (size_t i = 0; i < fast.size() && mismatches < 3; ++i)
            if (fast[i] != general[i]) {
                std::fprintf(stderr, "  trial %d (shape %u size %u c256 %u 1d %u step %u x %u y %u tile %u): pixel %zu %08x != %08x\n",
                             trial, shape, size, c256, one_d, step, x, y, tile, i, fast[i], general[i]);
                ++mismatches;
            }
    }
    CHECK_EQ(mismatches, 0);
}

// Flipping: a 16x8 OBJ of 256 colors in 2D mapping, tiles 0 and 1 (2D: tile 2 is the second one), pixel
// (0, 0) of tile 0 is color 1, (7, 1) of the second tile color 2. Flipped both ways, they land mirrored.
TEST(gpu2d_obj_flip) {
    Cpu cpu = powered();
    write8(cpu, 0x04000241, 0x82);
    hide_all_objs(cpu, 0x07000000);
    write16(cpu, 0x05000202, 0x001F);           // OBJ color 1: red
    write16(cpu, 0x05000204, 0x03E0);           // color 2: green
    write16(cpu, 0x05000000, 0x7C00);           // backdrop blue
    write16(cpu, 0x06400000, 0x0001);           // tile 0, row 0, pixel 0: color 1
    write16(cpu, 0x06400000 + 64 + 8 + 6, 0x0200);  // second tile (2D, 256 colors: +64), row 1, pixel 7: color 2
    write16(cpu, 0x07000000, 10 | 0x2000 | (1u << 14));  // y 10, 256 colors, wide
    write16(cpu, 0x07000002, 20);                        // x 20, size 0 (16x8)
    write16(cpu, 0x07000004, 0);
    write32(cpu, 0x04000000, 0x00011000);  // OBJs, 2D mapping
    frame(cpu);
    CHECK_EQ(pixel(0, 20, 10), kRed);
    CHECK_EQ(pixel(0, 35, 11), kGreen);
    CHECK_EQ(pixel(0, 21, 10), kBlue);
    write16(cpu, 0x07000002, 20 | 0x1000 | 0x2000);  // flipped horizontally and vertically
    frame(cpu);
    CHECK_EQ(pixel(0, 35, 17), kRed);
    CHECK_EQ(pixel(0, 20, 16), kGreen);
    CHECK_EQ(pixel(0, 20, 10), kBlue);
}
