// The top view: the touchscreen's small picture shows Super Mario 64 DS's 3D world from above, around
// Mario, instead of the game's map (the window's choice, V or the panel).
//
// The game draws its world once, for its camera; the geometry engine transforms every vertex a second
// time for a camera above Mario (gpu3d_set_top_view, gpu3d_set_top_matrix), so nothing is drawn twice by
// the game. The vertices arrive in the game's view space (the model matrices the game sends already hold
// its view matrix), so the matrix to the top view undoes the game's view matrix and applies the view
// from above. Hooks (config/overrides.txt), with the layout of the tangosdev decomp:
//
// - Camera::Render (0x0200da04, dCamera_c::Render in the decomp) at its start: the camera, its look-at
//   point (+0x80), its position (+0x8c) and Mario's position (+0x98, mTargetPos), all world units in
//   fx32. Render then builds the view matrix at +0x50 from them (1/8 of the world units) and installs it.
// - CopyToViewMat (0x0200f470) at its start: the view matrix the game draws with from now on (r0: a
//   Matrix4x3, row vectors). The camera's own (r0 = camera + 0x50) makes the top view's matrix: the
//   inverse of it, then the view from above: Mario in the middle, orthographic, the screen's up the
//   camera's way (or fixed: the world's -Z), everything above Mario plus a margin cut away (ceilings,
//   roofs) and the depth range far below. Any other view (a special drawing, menus) stops the top view
//   until the camera's next one, and so does a new scene.
// - dActor_c::BeforeRender (0x02010f78), before and after: an actor the game leaves undrawn only for
//   being out of its camera's sight (mFlags 0x08 with the profile's 0x02; not when its area is hidden,
//   0x20, or it is being removed or paused) is drawn anyway while the top view is on and it is within the
//   top view's square around Mario: from above it may show. Its behaviour is the game's as before (that
//   check is in BeforeBehavior); the game's camera clips what it draws out of its own view.
//
// The game's own map (and touches on the small picture) are not available while the top view shows.
#pragma once

#include <cstdint>

namespace ds {

// How far the top view reaches: half its height in world units.
enum class TopZoom { Near, Middle, Far };
constexpr int kTopZoomHalf[3] = {600, 1200, 2400};
// What is above Mario plus this is cut away (world units; Mario is 150 tall).
constexpr int kTopCut = 400;
// How far below Mario the top view still sees (world units).
constexpr int kTopBelow = 8000;

// The window: the top view on or off, how far it reaches, whether its up turns with the camera.
void top_view_configure(bool on, TopZoom zoom, bool turn);
// The game's camera made the top view's matrix in the last half second, in this scene: the window shows
// the top view (between, a view of the game's own, e.g. for a special drawing, may have stopped it).
bool top_view_ready();

struct TopViewStats {
    uint64_t cameras = 0;       // Camera::Render runs seen
    uint64_t matrices = 0;      // top view matrices made from the camera's view
    uint64_t other_views = 0;   // CopyToViewMat with another matrix (the top view stops)
    uint64_t drawn_anyway = 0;  // actors drawn although out of the camera's sight
};
TopViewStats top_view_stats();

// The matrix from the game's view space to the top view's clip space for a view matrix (fx32, a
// Matrix4x3: rows 0-2 the rotation, row 3 the translation, in 1/8 of the world units), the camera's
// look-at point, its position and Mario's position (world units, fx32). False if the view matrix cannot
// be inverted. For the hooks and for tests.
bool top_view_matrix(const int32_t (&view)[12], const int32_t (&look_at)[3], const int32_t (&eye)[3], const int32_t (&mario)[3],
                     TopZoom zoom, bool turn, double (&out)[16]);

// A new run: the camera and matrix seen so far are forgotten; what top_view_configure chose stays.
void top_view_reset();

}  // namespace ds

// The hooks (config/overrides.txt), global like the generated code's functions.
namespace recomp {
struct Cpu;
}
void hle_top_camera(recomp::Cpu& cpu);        // Camera::Render, entry
void hle_top_view_matrix(recomp::Cpu& cpu);   // CopyToViewMat, entry
void hle_top_actor_before(recomp::Cpu& cpu);  // dActor_c::BeforeRender, entry
void hle_top_actor_after(recomp::Cpu& cpu);   // dActor_c::BeforeRender, return
