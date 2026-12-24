// The DS's rendering engine on the graphics card (OpenGL 3.3 core), for the window's large frames: the
// same polygon list, textures and registers as render3d (render3d.cpp), drawn by the graphics card and
// read back in render3d's format, so that the 2D engine mixes it in as before. At high resolutions the
// processor then only decodes the textures that changed.
//
// What it does as the processor's renderer does: depth test with Z- or W-buffer, the "equal" test, the
// toon/highlight table, decal and modulation, alpha test, translucency with polygon IDs (a translucent
// polygon is not blended twice over itself, and nothing is blended over pixels that are empty), shadow
// volumes, wireframe polygons, the rear plane (color or bitmap), edge marking and fog.
// Where it differs a little (not visible at high resolutions): quads are drawn as two triangles (the
// hardware walks their edges, so a quad whose attributes do not lie in one plane shades differently),
// polygons thinner than a pixel may leave gaps, lines are drawn connected (the processor's renderer
// draws one pixel per row of them), and edge marking also marks where polygons with different IDs
// intersect.
#pragma once

#include <cstdint>
#include <string>

#include "gpu3d.hpp"

namespace ds {

// Looks up an OpenGL function (SDL_GL_GetProcAddress, eglGetProcAddress).
using GlLoader = void* (*)(const char* name);

// Sets the renderer up in the OpenGL context that is current on this thread (3.3 core or later); all
// later calls on this thread with that context current. false, with the reason in `error`: it cannot
// be used (the processor's renderer draws instead).
bool gl3d_init(GlLoader load, std::string& error);
// As render3d(in, scale, out, wide), on the graphics card. false: an OpenGL error (logged); `out` is
// not usable and the renderer stays off from then on.
bool gl3d_render(const RenderInput& in, int scale, uint32_t* out, bool wide);
// Deletes what gl3d_init and gl3d_render made, with the same context current; gl3d_init sets it up
// again (also in another context).
void gl3d_shutdown();
// The graphics card and driver ("renderer, OpenGL version"), after gl3d_init.
std::string gl3d_description();

struct Gl3dStats {
    uint64_t frames = 0;
    uint64_t draws = 0;            // draw calls, in all
    uint64_t texture_uploads = 0;  // textures sent to the graphics card (new or changed)
    uint64_t atlas_resets = 0;     // times the texture space ran full and was filled anew
};
Gl3dStats gl3d_stats();

}  // namespace ds
