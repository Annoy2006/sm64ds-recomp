// The two 2D graphics engines (A and B) of the DS, drawn line by line at each HBlank as the hardware
// does, so that register changes during the frame show where they happen. Specs: GBATEK "DS Video".
//
// Per engine: text, affine, extended (affine map, 256-color and direct-color bitmap) and large bitmap
// BGs, OBJs (tiles 16/256 colors, bitmap, affine, 1D/2D mapping, extended palettes), windows 0/1/OBJ,
// color effects (alpha, brighten, darken, semi-transparent and bitmap OBJs), master brightness,
// display modes (off, normal, VRAM display), the 3D frame as BG0 of engine A (gpu3d.hpp), display
// capture. Not yet: mosaic, main memory display.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace ds {

constexpr int kScreenWidth = 256;
constexpr int kScreenHeight = 192;
using ScreenBuffer = std::array<uint32_t, kScreenWidth * kScreenHeight>;  // 0xFFRRGGBB per pixel

// The last complete frame of both screens (taken at VBlank, POWCNT1's display swap applied).
struct Screens {
    ScreenBuffer top{}, bottom{};
    uint64_t frame = 0;  // display.frames when it was taken
    bool a_top = true;   // engine A (the one with the 3D frame) is on the upper screen (POWCNT1 bit 15)
};
extern Screens screens;
extern Screens previous_screens;  // the frame before (games that alternate 3D between the screens)

// With high resolution or widescreen on (gpu3d_set_hires_scale, gpu3d_set_wide): engine A's screen of the
// last frame with the 3D frame `scale` times as large, (width * scale) x (192 * scale) pixels; the 2D
// layers stay at their size. A wide picture (width kWideWidth) has the DS's screen in its middle, from
// kWideMargin * scale on. scale 0: none for this frame (off, or its 3D frame not drawn yet).
struct HiresScreen {
    std::vector<uint32_t> pixels;
    int scale = 0;
    int width = 256;     // at 1x: 256 or kWideWidth
    bool top = true;     // engine A is on the top screen
    uint64_t frame = 0;  // as Screens::frame
};
extern HiresScreen hires_screen;

// With the top view on (gpu3d_set_top_view): its frame of the same 3D frame, (256 * scale) x (192 * scale)
// pixels as 0xAARRGGBB, opaque, laid over kTopBackground where it is transparent. scale 0: none.
struct TopScreen {
    std::vector<uint32_t> pixels;
    int scale = 0;
    uint64_t frame = 0;  // as Screens::frame
};
extern TopScreen top_screen;
constexpr uint32_t kTopBackground = 0xFF1C2026;

// Display captures done (DISPCAPCNT), and those that wrote nothing: the bank was not mapped to the CPU.
struct CaptureStats {
    uint64_t captures = 0, not_lcdc = 0;
};
extern CaptureStats capture_stats;

void gpu2d_reset();
// Draws `line` (0-191) of both engines with the registers as they are now.
void gpu2d_render_line(int line);
// Start of VBlank: the frame is complete.
void gpu2d_vblank();
// A BG2/BG3 reference point register of `engine` (0 = A, 1 = B) was written: reload the internal one.
void gpu2d_affine_written(int engine, int bg);

// Time spent at the VBlanks mixing engine A's picture with the large 3D frame (in ms, in all): part of
// what a higher resolution costs the game, besides drawing the frame.
double gpu2d_hires_compose_ms();

// An engine's output (before the screen swap), for tests.
const ScreenBuffer& gpu2d_engine_output(int engine);
// For tests: keep what high resolution needs also at scale 1, and compose engine A's last frame with a
// 3D frame of `scale` and `width` (at scale 1 with gpu3d_line's frame it must equal gpu2d_engine_output(0)).
void gpu2d_record_hires(bool always);
void gpu2d_compose_hires(const uint32_t* frame3d, int scale, int width, std::vector<uint32_t>& out);

}  // namespace ds
