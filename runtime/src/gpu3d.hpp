// The 3D engine of the DS (GBATEK "DS 3D Video"), in two parts as on the hardware:
//
// - The geometry engine (gpu3d.cpp) takes the commands the game writes to GXFIFO (0x4000400) or to the
//   command ports (0x4000440-0x40005FF): matrices and their stacks, lighting, texture coordinates,
//   vertices and polygons. It transforms, culls and clips the polygons and keeps them in a list.
//   SWAP_BUFFERS hands that list to the renderer at the next VBlank; until then the engine is busy and
//   later commands wait in the FIFO.
// - The rendering engine (render3d.cpp) draws the list into a 256x192 frame with depth buffer,
//   textures, translucency, shadows, fog and edge marking. The 2D engine A shows it as BG0.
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

// What SWAP_BUFFERS hands to the renderer.
struct RenderList {
    std::vector<Polygon3D> polygons;  // in drawing order: opaque ones first
    bool wbuffer = false;
};

struct Gpu3dStats {
    uint64_t commands = 0, swaps = 0, frames_rendered = 0;
    uint32_t polygons = 0, vertices = 0;  // in the last swapped list
    bool overflow = false;                // the polygon or vertex RAM ran full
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
// (6 bits each), 24-28 alpha (1-31).
const uint32_t* gpu3d_line(int y);

// The renderer (render3d.cpp): draws `list` with the 3D registers as they are now (DISP3DCNT, clear
// color and depth, fog, edge and toon tables) into `out` (256x192, format of gpu3d_line).
void render3d(const RenderList& list, uint32_t* out);

}  // namespace ds
