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

namespace ds {

constexpr int kScreenWidth = 256;
constexpr int kScreenHeight = 192;
using ScreenBuffer = std::array<uint32_t, kScreenWidth * kScreenHeight>;  // 0xFFRRGGBB per pixel

// The last complete frame of both screens (taken at VBlank, POWCNT1's display swap applied).
struct Screens {
    ScreenBuffer top{}, bottom{};
    uint64_t frame = 0;  // display.frames when it was taken
};
extern Screens screens;
extern Screens previous_screens;  // the frame before (games that alternate 3D between the screens)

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

// An engine's output (before the screen swap), for tests.
const ScreenBuffer& gpu2d_engine_output(int engine);

}  // namespace ds
