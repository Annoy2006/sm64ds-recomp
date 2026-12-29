// The 3D engine of the DS (GBATEK "DS 3D Video"), in two parts as on the hardware:
//
// - The geometry engine (gpu3d.cpp) takes the commands the game writes to GXFIFO (0x4000400) or to the
//   command ports (0x4000440-0x40005FF): matrices and their stacks, lighting, texture coordinates,
//   vertices and polygons. It transforms, culls and clips the polygons and keeps them in a list.
//   SWAP_BUFFERS hands that list to the renderer at the next VBlank; until then the engine is busy and
//   later commands wait in the FIFO.
// - The rendering engine (render3d.cpp) draws the list into a 256x192 frame with depth buffer,
//   textures, translucency, shadows, fog and edge marking. The 2D engine A shows it as BG0.
//   For the window it can also draw the same list at a multiple of that size (the resolution setting);
//   the game only ever sees the 256x192 frame.
//
// Commands take no time here: the FIFO is empty except while a swap waits for VBlank.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

namespace recomp {
struct Cpu;
}

namespace ds {

// A vertex after clipping and the viewport transform.
struct Vertex3D {
    int32_t x = 0, y = 0;         // screen position in pixels (x 0-256, y 0-192)
    int32_t xf = 0, yf = 0;       // the same in 1/256 pixel (x == xf >> 8), for drawing at a higher resolution
    int32_t z = 0;                // depth for the Z-buffer, 0-0xFFFFFF
    int32_t w = 1;                // clip-space W (1-0xFFFFFF), for perspective and the W-buffer
    int32_t r = 0, g = 0, b = 0;  // color, 9 bits per channel (5-bit color c as c ? c * 16 + 15 : 0)
    int32_t s = 0, t = 0;         // texture coordinates in 1/16 texel
};

struct Polygon3D {
    std::array<Vertex3D, 10> v{};
    int count = 0;
    uint32_t attr = 0;      // POLYGON_ATTR as latched by BEGIN_VTXS
    uint32_t texparam = 0;  // TEXIMAGE_PARAM
    uint32_t pltt = 0;      // PLTT_BASE
    bool translucent = false;
};

// Widescreen: the 3D frame also drawn 16:9, kWideMargin pixels more on each side (342 x 192 at 1x). The
// DS's picture is its middle, unchanged; the sides show what a camera with a wider view sees.
constexpr int kWideMargin = 43, kWideWidth = 256 + 2 * kWideMargin;

// What SWAP_BUFFERS hands to the renderer.
struct RenderList {
    std::vector<Polygon3D> polygons;  // in drawing order: opaque ones first
    bool wbuffer = false;
    // With widescreen on: the same polygons for the wide frame (x from 0 to kWideWidth), clipped at the
    // wider sides where the projection is a perspective one over the whole screen width.
    std::vector<Polygon3D> wide;
    bool has_wide = false;
    // With the top view on (gpu3d_set_top_view): the same polygons seen from above, in a 256 x 192 frame.
    std::vector<Polygon3D> top;
    bool has_top = false;
};

// Everything the rendering engine reads, taken at one moment: the list, the 3D registers and the
// texture memory. A frame can then be drawn while the game goes on.
struct RenderInput {
    std::vector<Polygon3D> polygons, wide, top;
    bool has_wide = false, has_top = false;
    bool wbuffer = false;
    uint32_t disp3dcnt = 0, clear_color = 0, fog_color = 0;
    uint16_t clear_depth = 0, clear_offset = 0, alpha_ref = 0, fog_offset = 0;
    std::array<uint16_t, 8> edge_colors{};
    std::array<uint8_t, 32> fog_table{};
    std::array<uint16_t, 32> toon{};
    std::vector<uint8_t> texture, palette;  // the texture image and texture palette VRAM as mapped now
};
// The input for `list` from the registers and VRAM as they are now.
void render3d_input(const RenderList& list, RenderInput& in);
// Draws the frame `scale` (1-8) times as large in each direction: (256 * scale) x (192 * scale) pixels
// into `out`, bits 0-5 red, 8-13 green, 16-21 blue, 24-28 alpha, 0 where nothing was drawn. Scale 1 is
// the DS's own frame. With `wide` (and in.has_wide), the wide polygons into (kWideWidth * scale) x
// (192 * scale). Uses the worker threads (workers.hpp); one call at a time for the DS's frame (scale 1,
// not wide) and one for the others.
void render3d(const RenderInput& in, int scale, uint32_t* out, bool wide = false);
constexpr int kMaxRenderScale = 8;
// The top view's list (in.top) into (256 * scale) x (192 * scale) pixels: with a Z-buffer, without fog
// and the rear-plane bitmap. On the thread of the large frames (its buffers are its own).
void render3d_top(const RenderInput& in, int scale, uint32_t* out);

struct Gpu3dStats {
    uint64_t commands = 0, swaps = 0, frames_rendered = 0;
    uint32_t polygons = 0, vertices = 0;  // in the last swapped list
    bool overflow = false;                // the polygon or vertex RAM ran full
    uint64_t wide_lists = 0;     // swaps with a widescreen list (gpu3d_set_wide)
    uint64_t widened_lists = 0;  // of them, those with a perspective view over the screen, made wider
    uint64_t native_skipped = 0;  // frames whose small frame waited (the graphics card drew the large one)
    uint64_t native_late = 0;     // of them, drawn later because something read them
    uint64_t top_lists = 0;       // swaps with a top view list (gpu3d_set_top_view)
    uint64_t top_polygons = 0;    // the polygons in them, all together
    uint64_t top_boxes = 0;       // BOX_TESTs inside only for the top view (the game then draws what only it sees)
};
extern Gpu3dStats gpu3d_stats;

void gpu3d_reset();
// A word written to GXFIFO: packed commands and their parameters.
void gpu3d_write_fifo(recomp::Cpu& cpu, uint32_t value);
// A word written to a command port: one parameter of `command` (or the command itself if it has none).
void gpu3d_write_port(recomp::Cpu& cpu, uint8_t command, uint32_t value);
// Reads of GXSTAT, the RAM counters, test results and matrices (0x600-0x6A3); false if not one of them.
bool gpu3d_read(uint32_t off, uint32_t& value);
void gpu3d_write_gxstat(recomp::Cpu& cpu, uint32_t value, uint32_t mask);
// Requests the GXFIFO interrupt again if its condition holds (it is level-triggered).
void gpu3d_check_irq(recomp::Cpu& cpu);
// Start of VBlank: a pending swap takes effect, the next frame is rendered, waiting commands run.
void gpu3d_vblank(recomp::Cpu& cpu);

// The rendered frame: per pixel 0 (nothing drawn: transparent) or bits 0-5 red, 8-13 green, 16-21 blue
// (6 bits each), 24-28 alpha (1-31). While the graphics card draws the large frame (gpu3d_set_hires_renderer)
// this one is drawn only when first read here.
const uint32_t* gpu3d_line(int y);
// For the 2D engine's own picture: nullptr while that frame waits and nothing needs it (the window shows
// the large frame; no display capture on, no gpu3d_want_native), else gpu3d_line(y).
const uint32_t* gpu3d_line_for_2d(int y);
// The small frame drawn as usual for the next `frames` frames (a screenshot of the DS's picture).
void gpu3d_want_native(int frames);
// The frame being shown waits (is not drawn) yet.
bool gpu3d_native_skipped();

// The renderer (render3d.cpp): draws `list` with the 3D registers as they are now (DISP3DCNT, clear
// color and depth, fog, edge and toon tables) into `out` (256x192, format of gpu3d_line).
void render3d(const RenderList& list, uint32_t* out);  // render3d_input, then render3d at scale 1

// The list the renderer draws now (from the last SWAP_BUFFERS), for tests.
const RenderList& gpu3d_render_list();

// High resolution for the window: each frame is also drawn `scale` (1-8) times as large, by a thread of
// its own while the game goes on with the next frame (1: off). The game still sees only gpu3d_line.
void gpu3d_set_hires_scale(int scale);
int gpu3d_hires_scale();
// Widescreen: the geometry also makes the wide list, BOX_TEST answers for the wider view, and the large
// frame is drawn wide (also at scale 1).
void gpu3d_set_wide(bool on);
bool gpu3d_wide();
// For replacement models (model_pack.hpp), in order with the commands around it: keeps the material (texture
// image, palette, vertex color, light colors), or puts the one kept back.
void gpu3d_push_material(bool restore);
// The green star (challenge.hpp), in order with the commands around it: from on to off every vertex color is
// tinted green (kept in the color's green, red and blue cut down), and a decal polygon (whose texture would
// hide the vertex color) is drawn modulated.
void gpu3d_set_tint(bool on);
// The tint on a 9-bit vertex color channel (0 red, 1 green, 2 blue).
int32_t gpu3d_tint_channel(int channel, int32_t value);
// How many polygons and vertices a frame may hold: the DS's 2048 and 6144 (`raised` off), or 16 times as
// many for replacement models with more polygons than the game's (model_pack.hpp).
void gpu3d_set_raised_limits(bool raised);
// Whether a large frame is drawn at all (scale > 1 or widescreen).
bool gpu3d_hires_active();
// The large frame that belongs to what gpu3d_line shows now: (width * scale) x (192 * scale) pixels in the
// format of gpu3d_line, width 256 or kWideWidth, waited for if it is still being drawn. nullptr (and
// scale 0) if there is none: off, or not drawn yet since it was turned on or changed.
const uint32_t* gpu3d_hires_frame(int& scale, int& width);

// The top view: the touchscreen's picture showing the 3D world from above (the window's choice). The
// geometry engine transforms every vertex once more, from the game's view space with `view_to_top`
// (row vectors, v' = v * M, in the geometry's units: 1.0 = 4096 in its 12-bit fixed point) into clip
// space of an orthographic view from above (-1 to 1 in X, Y and Z, W 1), and keeps those polygons as a
// list of their own; the thread of the large frames draws it `scale` (1-8) times as large. Only what the
// game draws with a perspective projection over the whole screen counts (its 3D world), and only while a
// matrix is set (`valid`: the game's camera was seen this frame).
void gpu3d_set_top_view(bool on, int scale);
bool gpu3d_top_view();
void gpu3d_set_top_matrix(const double (&view_to_top)[16], bool valid);
// The top view's frame that belongs to what gpu3d_line shows now ((256 * scale) x (192 * scale), format of
// gpu3d_line), waited for; nullptr (scale 0) if there is none.
const uint32_t* gpu3d_top_frame(int& scale);

// Another renderer for the large frames (the graphics card: render3d_gl.hpp, set by the window), called
// like render3d(input, scale, out, wide) on the thread that draws them; when it returns false the
// processor draws that frame (render3d). nullptr: always the processor.
using HiresRenderer = bool (*)(const RenderInput& input, int scale, uint32_t* out, bool wide);
// Takes effect from the next large frame on: when it returns, the old one is no longer being called.
void gpu3d_set_hires_renderer(HiresRenderer renderer);
// Runs `task` on the thread that draws the large frames (where the graphics card's context is current)
// once it is not drawing, and waits for it.
void gpu3d_on_hires_thread(void (*task)());
// Waits until the thread of the large frames has finished the frame it draws (at the end of a run: its
// buffers and worker threads are freed as the program ends).
void gpu3d_hires_idle();

struct HiresStats {
    int width = 256;  // of the last frame at 1x: 256 or kWideWidth
    int scale = 0;         // of the last frame drawn
    uint64_t frames = 0;   // drawn at a higher resolution
    uint64_t gpu_frames = 0;  // of them by the other renderer (the graphics card)
    double draw_ms = 0;    // time spent drawing them, in all
    double max_ms = 0;     // the longest one
    double wait_ms = 0;    // time the game waited for one to be finished, in all
    uint64_t waits = 0;    // times it had to wait
};
HiresStats gpu3d_hires_stats();

}  // namespace ds
