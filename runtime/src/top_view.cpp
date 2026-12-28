#include "top_view.hpp"

#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "scene.hpp"

#include <cmath>

namespace ds {

namespace {

// Offsets in the game's structures (tangosdev decomp: dView_c.h, dCamera_c.h, fBase_c.h, dActor_c.h).
constexpr uint32_t kCamViewMat = 0x50, kCamLookAt = 0x80, kCamPos = 0x8c, kCamTargetPos = 0x98;
constexpr uint32_t kBaseShouldBeKilled = 0x0f, kBasePauseFlags = 0x13, kActorPos = 0x5c, kActorFlags = 0xb0;
constexpr uint32_t kFlagSkipRenderOffscreen = 0x02, kFlagOffscreen = 0x08, kFlagAreaHidden = 0x20;

bool on = false, turn = true;
TopZoom zoom = TopZoom::Middle;
TopViewStats stats;

// The camera of this frame's Camera::Render (0 before one), and what it holds.
uint32_t camera = 0;
int32_t look_at[3]{}, eye[3]{}, mario[3]{};
bool ready = false;           // the top view's matrix is set for the camera's view
bool seen = false;            // the camera's view was seen in this scene: at screens.frame seen_frame
uint64_t seen_frame = 0, seen_scene = 0;
constexpr uint64_t kSeenFrames = 30;  // half a second: the window keeps showing the top view that long
double forward[2] = {0, -1};  // the last usable way the camera looks (x, z), for its up
// Around one dActor_c::BeforeRender run.
uint32_t actor = 0;

void stop() {
    if (!ready) return;
    ready = false;
    static const double zero[16] = {};
    gpu3d_set_top_matrix(zero, false);
}

bool read_vec(recomp::Cpu& cpu, uint32_t addr, int32_t (&v)[3]) {
    if (!cpu_readable(addr) || !cpu_readable(addr + 11)) return false;
    for (uint32_t i = 0; i < 3; ++i) v[i] = static_cast<int32_t>(recomp::read32(cpu, addr + 4 * i));
    return true;
}

}  // namespace

bool top_view_matrix(const int32_t (&view)[12], const int32_t (&look)[3], const int32_t (&from)[3], const int32_t (&center)[3],
                     TopZoom z, bool turning, double (&out)[16]) {
    // The view matrix in real numbers: v_view = v_world * R + t (1/8 of the world units).
    double r[3][3], t[3];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) r[i][j] = view[i * 3 + j] / 4096.0;
        t[i] = view[9 + i] / 4096.0;
    }
    // Its inverse: v_world = (v_view - t) * R^-1.
    const double det = r[0][0] * (r[1][1] * r[2][2] - r[1][2] * r[2][1]) - r[0][1] * (r[1][0] * r[2][2] - r[1][2] * r[2][0]) +
                       r[0][2] * (r[1][0] * r[2][1] - r[1][1] * r[2][0]);
    if (!(std::fabs(det) > 1e-6)) return false;
    double ri[3][3];
    ri[0][0] = (r[1][1] * r[2][2] - r[1][2] * r[2][1]) / det;
    ri[0][1] = (r[0][2] * r[2][1] - r[0][1] * r[2][2]) / det;
    ri[0][2] = (r[0][1] * r[1][2] - r[0][2] * r[1][1]) / det;
    ri[1][0] = (r[1][2] * r[2][0] - r[1][0] * r[2][2]) / det;
    ri[1][1] = (r[0][0] * r[2][2] - r[0][2] * r[2][0]) / det;
    ri[1][2] = (r[0][2] * r[1][0] - r[0][0] * r[1][2]) / det;
    ri[2][0] = (r[1][0] * r[2][1] - r[1][1] * r[2][0]) / det;
    ri[2][1] = (r[0][1] * r[2][0] - r[0][0] * r[2][1]) / det;
    ri[2][2] = (r[0][0] * r[1][1] - r[0][1] * r[1][0]) / det;
    double inv[4][4] = {};
    for (int i = 0; i < 3; ++i)
        for (int j = 0; j < 3; ++j) inv[i][j] = ri[i][j];
    for (int j = 0; j < 3; ++j) inv[3][j] = -(t[0] * ri[0][j] + t[1] * ri[1][j] + t[2] * ri[2][j]);
    inv[3][3] = 1;

    // The view from above, in the same units: Mario in the middle; the screen's up the camera's way
    // (from its position to its look-at point, level) or the world's -Z; right is up turned clockwise.
    constexpr double kUnit = 4096.0 * 8;  // world fx32 to 1/8 of the world units
    const double c[3] = {center[0] / kUnit, center[1] / kUnit, center[2] / kUnit};
    double fx = 0, fz = -1;
    if (turning) {
        const double dx = (look[0] - from[0]) / kUnit, dz = (look[2] - from[2]) / kUnit, len = std::hypot(dx, dz);
        if (len > 1e-3) {
            forward[0] = dx / len;
            forward[1] = dz / len;
        }
        fx = forward[0];
        fz = forward[1];
    }
    const double up[3] = {fx, 0, fz}, right[3] = {-fz, 0, fx};
    const double hy = kTopZoomHalf[static_cast<int>(z)] / 8.0, hx = hy * 4 / 3;
    const double cut = kTopCut / 8.0, below = kTopBelow / 8.0, depth = cut + below;
    double top[4][4] = {};
    for (int i = 0; i < 3; ++i) {
        top[i][0] = right[i] / hx;
        top[i][1] = up[i] / hy;
    }
    top[1][2] = -2 / depth;  // the depth: -1 at the cut above Mario, 1 far below
    top[3][0] = -(c[0] * right[0] + c[2] * right[2]) / hx;
    top[3][1] = -(c[0] * up[0] + c[2] * up[2]) / hy;
    top[3][2] = 2 * (cut + c[1]) / depth - 1;
    top[3][3] = 1;

    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += inv[i][k] * top[k][j];
            out[i * 4 + j] = sum;
        }
    return true;
}

void top_view_configure(bool want, TopZoom z, bool turning) {
    if (want != on) log(std::string("top view: ") + (want ? "on" : "off"));
    on = want;
    zoom = z;
    turn = turning;
    if (!on) stop();
}

bool top_view_ready() { return on && seen && seen_scene == scene_changes() && screens.frame - seen_frame <= kSeenFrames; }

TopViewStats top_view_stats() { return stats; }

void top_view_reset() {  // what the window chose (on, zoom, turn) stays
    ready = false;
    seen = false;
    camera = 0;
    actor = 0;
    forward[0] = 0;
    forward[1] = -1;
    stats = {};
}

}  // namespace ds

using namespace ds;

void hle_top_camera(recomp::Cpu& cpu) {
    camera = 0;
    if (!on) return;
    const uint32_t cam = cpu.r[0];
    if (!read_vec(cpu, cam + kCamLookAt, look_at) || !read_vec(cpu, cam + kCamPos, eye) || !read_vec(cpu, cam + kCamTargetPos, mario))
        return;
    camera = cam;
    ++stats.cameras;
}

void hle_top_view_matrix(recomp::Cpu& cpu) {
    if (!on) return;
    const uint32_t src = cpu.r[0];
    if (camera == 0 || src != camera + kCamViewMat || !cpu_readable(src) || !cpu_readable(src + 47)) {
        ++stats.other_views;
        stop();
        return;
    }
    int32_t view[12];
    for (uint32_t i = 0; i < 12; ++i) view[i] = static_cast<int32_t>(recomp::read32(cpu, src + 4 * i));
    double m[16];
    if (!top_view_matrix(view, look_at, eye, mario, zoom, turn, m)) {
        stop();
        return;
    }
    gpu3d_set_top_matrix(m, true);
    if (!seen || seen_scene != scene_changes()) log("top view: the camera's view seen");
    ready = true;
    seen = true;
    seen_frame = screens.frame;
    seen_scene = scene_changes();
    ++stats.matrices;
}

void hle_top_actor_before(recomp::Cpu& cpu) { actor = top_view_ready() ? cpu.r[0] : 0; }

void hle_top_actor_after(recomp::Cpu& cpu) {
    const uint32_t a = actor;
    actor = 0;
    if (a == 0 || cpu.r[0] != 0 || !cpu_readable(a) || !cpu_readable(a + kActorFlags + 3)) return;
    const uint32_t flags = recomp::read32(cpu, a + kActorFlags);
    if ((flags & kFlagAreaHidden) || !(flags & kFlagOffscreen) || !(flags & kFlagSkipRenderOffscreen)) return;
    if (recomp::read8(cpu, a + kBaseShouldBeKilled) != 0 || (recomp::read8(cpu, a + kBasePauseFlags) & 8)) return;
    // Only within the top view's square around Mario (and its depth): from farther away nothing shows.
    int32_t pos[3];
    if (!read_vec(cpu, a + kActorPos, pos)) return;
    const double reach = kTopZoomHalf[static_cast<int>(zoom)] * 4.0 / 3 * 1.5;  // the square's corners, a margin
    const double dx = (pos[0] - mario[0]) / 4096.0, dy = (pos[1] - mario[1]) / 4096.0, dz = (pos[2] - mario[2]) / 4096.0;
    if (std::fabs(dx) > reach || std::fabs(dz) > reach || dy > kTopCut + 400 || dy < -kTopBelow) return;
    cpu.r[0] = 1;
    ++stats.drawn_anyway;
}
