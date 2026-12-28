// The top view (runtime/src/top_view.hpp): the matrix from the game's view space to a view from above
// Mario; the geometry engine's second list for it (only perspective drawing over the whole screen), its
// frame from the thread of the large frames and the picture for the window; the hooks with stand-ins for
// the game's camera (dCamera_c, layout of the tangosdev decomp) and dActor_c::BeforeRender's result.

#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "recomp/ops.hpp"
#include "top_view.hpp"
#include "fixtures.hpp"
#include "test.hpp"

#include <array>
#include <cmath>
#include <initializer_list>
#include <vector>

using namespace recomp;
using namespace fixtures;

namespace {

using Vec = std::array<double, 3>;

Vec sub(const Vec& a, const Vec& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec cross(const Vec& a, const Vec& b) { return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]}; }
double dot(const Vec& a, const Vec& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Vec norm(const Vec& a) {
    const double l = std::sqrt(dot(a, a));
    return {a[0] / l, a[1] / l, a[2] / l};
}
int32_t fx(double v) { return static_cast<int32_t>(std::lround(v * 4096)); }

// The game's camera: a look-at view matrix (as G3i_LookAt_, row vectors) from eye to target, world units;
// the matrix is in 1/8 of them.
struct Camera {
    Vec eye, target, mario;
    int32_t view[12]{}, eye_fx[3]{}, target_fx[3]{}, mario_fx[3]{};
    Camera(Vec e, Vec t, Vec m) : eye(e), target(t), mario(m) {
        const Vec z = norm(sub(eye, target)), x = norm(cross({0, 1, 0}, z)), y = cross(z, x);
        const Vec e8 = {eye[0] / 8, eye[1] / 8, eye[2] / 8};
        for (int i = 0; i < 3; ++i) {
            view[i * 3 + 0] = fx(x[i]);
            view[i * 3 + 1] = fx(y[i]);
            view[i * 3 + 2] = fx(z[i]);
        }
        view[9] = fx(-dot(e8, x));
        view[10] = fx(-dot(e8, y));
        view[11] = fx(-dot(e8, z));
        for (int i = 0; i < 3; ++i) {
            eye_fx[i] = fx(eye[i]);
            target_fx[i] = fx(target[i]);
            mario_fx[i] = fx(mario[i]);
        }
    }
    // A world point in the game's view space (what the geometry engine gets), 1/8 of the world units.
    Vec to_view(const Vec& p) const {
        Vec v{};
        for (int j = 0; j < 3; ++j) v[j] = view[9 + j] / 4096.0;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) v[j] += p[i] / 8 * (view[i * 3 + j] / 4096.0);
        return v;
    }
};

// clip = (view, 1) * m
std::array<double, 4> clip(const double (&m)[16], const Vec& v) {
    std::array<double, 4> c{};
    for (int j = 0; j < 4; ++j) c[j] = v[0] * m[j] + v[1] * m[4 + j] + v[2] * m[8 + j] + m[12 + j];
    return c;
}

bool near(double a, double b, double eps = 0.01) { return std::fabs(a - b) <= eps; }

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

void orthographic(Cpu& cpu) {
    gx(cpu, 0x10, {0});
    gx(cpu, 0x15);
    gx(cpu, 0x10, {2});
    gx(cpu, 0x15);
}

// A level quad (a floor) at height y from (x0, z0) to (x1, z1), 4.12, both sides drawn.
void floor_quad(Cpu& cpu, uint32_t color, int32_t x0, int32_t z0, int32_t x1, int32_t z1, int32_t y) {
    gx(cpu, 0x29, {(31u << 16) | 0xC0});
    gx(cpu, 0x40, {1});
    gx(cpu, 0x20, {color});
    auto v = [&](int32_t x, int32_t z) { gx(cpu, 0x23, {vtx16(x, y), static_cast<uint32_t>(z) & 0xFFFF}); };
    v(x0, z0);
    v(x1, z0);
    v(x1, z1);
    v(x0, z1);
    gx(cpu, 0x41);
}

// A quad facing the camera at depth z, from (x0, y0) to (x1, y1).
void wall_quad(Cpu& cpu, uint32_t color, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t z) {
    gx(cpu, 0x29, {(31u << 16) | 0xC0});
    gx(cpu, 0x40, {1});
    gx(cpu, 0x20, {color});
    const uint32_t zw = static_cast<uint32_t>(z) & 0xFFFF;
    gx(cpu, 0x23, {vtx16(x0, y0), zw});
    gx(cpu, 0x23, {vtx16(x1, y0), zw});
    gx(cpu, 0x23, {vtx16(x1, y1), zw});
    gx(cpu, 0x23, {vtx16(x0, y1), zw});
    gx(cpu, 0x41);
}

// From the game's view space (identity: the camera at the origin looking down -Z) to a view from above:
// x -2..2 across, z -4..0 from bottom to top, the depth from y = 1 (near) to -1 (far).
void hand_top_matrix(double (&m)[16]) {
    for (double& v : m) v = 0;
    m[0 * 4 + 0] = 0.5;   // x
    m[2 * 4 + 1] = -0.5;  // -z up
    m[3 * 4 + 1] = -1;
    m[1 * 4 + 2] = -1;    // higher is nearer
    m[3 * 4 + 3] = 1;
}

// 3D on with a transparent clear plane and the top view on at 1x, one swap done.
Cpu top_scene() {
    Cpu cpu = fresh();
    write32(cpu, 0x04000304, 0x820F);
    write32(cpu, 0x04000060, 0);
    write32(cpu, 0x04000350, 0);
    write16(cpu, 0x04000354, 0x7FFF);
    ds::gpu3d_set_top_view(true, 1);
    double m[16];
    hand_top_matrix(m);
    ds::gpu3d_set_top_matrix(m, true);
    gx(cpu, 0x50, {0});
    frame(cpu);
    return cpu;
}

bool covered(const uint32_t* f, int x, int y) { return f[y * 256 + x] != 0; }

constexpr uint32_t kCam = 0x02200000, kActor = 0x02201000;

void put_vec(Cpu& cpu, uint32_t a, const int32_t (&v)[3]) {
    for (uint32_t i = 0; i < 3; ++i) write32(cpu, a + 4 * i, static_cast<uint32_t>(v[i]));
}

// The camera object as Camera::Render finds it, and its view matrix at +0x50 as it then installs it.
void put_camera(Cpu& cpu, const Camera& c) {
    put_vec(cpu, kCam + 0x80, c.target_fx);
    put_vec(cpu, kCam + 0x8c, c.eye_fx);
    put_vec(cpu, kCam + 0x98, c.mario_fx);
    for (uint32_t i = 0; i < 12; ++i) write32(cpu, kCam + 0x50 + 4 * i, static_cast<uint32_t>(c.view[i]));
}

// dActor_c::BeforeRender with the hooks around it: `result` is what the game's code returns.
uint32_t before_render(Cpu& cpu, uint32_t result) {
    cpu.r[0] = kActor;
    hle_top_actor_before(cpu);
    cpu.r[0] = result;
    hle_top_actor_after(cpu);
    return cpu.r[0];
}

}  // namespace

TEST(top_view_matrix_centers_mario_and_turns_with_the_camera) {
    // The camera behind and above Mario, looking past him along +X.
    const Vec mario = {1000, 200, -3000};
    const Camera cam({mario[0] - 800, mario[1] + 400, mario[2]}, {mario[0] + 200, mario[1] + 50, mario[2]}, mario);
    double m[16];
    CHECK(ds::top_view_matrix(cam.view, cam.target_fx, cam.eye_fx, cam.mario_fx, ds::TopZoom::Middle, true, m));
    const double h = ds::kTopZoomHalf[1], hx = h * 4 / 3;
    auto at = [&](double dx, double dy, double dz) { return clip(m, cam.to_view({mario[0] + dx, mario[1] + dy, mario[2] + dz})); };
    const auto c = at(0, 0, 0);
    CHECK(near(c[0], 0) && near(c[1], 0) && near(c[3], 1));
    CHECK(c[2] > -1 && c[2] < 1);
    // Up on the screen is where the camera looks (+X), right is turned clockwise from it (+Z).
    const auto ahead = at(h, 0, 0), right = at(0, 0, hx);
    CHECK(near(ahead[0], 0) && near(ahead[1], 1));
    CHECK(near(right[0], 1) && near(right[1], 0));
    // Higher is nearer; above the cut it is gone (in front of the near plane), and far below too.
    CHECK(at(0, 100, 0)[2] < c[2]);
    CHECK(at(0, ds::kTopCut - 20, 0)[2] > -1);
    CHECK(at(0, ds::kTopCut + 20, 0)[2] < -1);
    CHECK(at(0, -ds::kTopBelow + 50, 0)[2] < 1);
    CHECK(at(0, -ds::kTopBelow - 50, 0)[2] > 1);
    // Not mirrored: the screen's right, up and the depth as the game's own projection has them.
    const auto r0 = at(0, 0, 0), rx = at(0, 0, 100), ry = at(100, 0, 0);
    CHECK((rx[0] - r0[0]) * (ry[1] - r0[1]) - (rx[1] - r0[1]) * (ry[0] - r0[0]) > 0);
    // Fixed: up is the world's -Z whichever way the camera looks; nearer shows less far.
    CHECK(ds::top_view_matrix(cam.view, cam.target_fx, cam.eye_fx, cam.mario_fx, ds::TopZoom::Near, false, m));
    const auto north = at(0, 0, -ds::kTopZoomHalf[0]), east = at(ds::kTopZoomHalf[0] * 4.0 / 3, 0, 0);
    CHECK(near(north[0], 0) && near(north[1], 1));
    CHECK(near(east[0], 1) && near(east[1], 0));
    // Looking straight down keeps the last way it looked.
    CHECK(ds::top_view_matrix(cam.view, cam.target_fx, cam.eye_fx, cam.mario_fx, ds::TopZoom::Middle, true, m));
    const Camera down({mario[0], mario[1] + 900, mario[2]}, {mario[0] + 0.0001, mario[1], mario[2]}, mario);
    CHECK(ds::top_view_matrix(down.view, cam.target_fx, cam.target_fx, down.mario_fx, ds::TopZoom::Middle, true, m));
    const auto still = clip(m, down.to_view({mario[0] + h, mario[1], mario[2]}));
    CHECK(near(still[0], 0) && near(still[1], 1));
    // A view matrix that cannot be inverted.
    const int32_t flat[12] = {};
    CHECK(!ds::top_view_matrix(flat, cam.target_fx, cam.eye_fx, cam.mario_fx, ds::TopZoom::Middle, true, m));
}

TEST(top_view_list_from_the_same_geometry) {
    Cpu cpu = top_scene();
    perspective(cpu);
    floor_quad(cpu, 31, -0x1000, -0x2000, 0x1000, -0x800, -0x400);  // a floor below and ahead of the camera
    orthographic(cpu);
    wall_quad(cpu, 31 << 5, -0x800, -0x800, 0x800, 0x800, 0);         // flat drawing (2D): not from above
    perspective(cpu);
    gx(cpu, 0x60, {0xBF7F0000});                                       // half the screen: not from above
    floor_quad(cpu, 31 << 10, -0x1000, -0x2000, 0x1000, -0x800, -0x400);
    gx(cpu, 0x50, {0});
    frame(cpu);
    const ds::RenderList& list = ds::gpu3d_render_list();
    CHECK_EQ(list.polygons.size(), 3u);
    CHECK(list.has_top);
    CHECK_EQ(list.top.size(), 1u);
    int scale = 0;
    const uint32_t* f = ds::gpu3d_top_frame(scale);  // the thread of the large frames is done with it
    ds::RenderInput in;
    ds::render3d_input(list, in);
    std::vector<uint32_t> top(256 * 192);
    ds::render3d_top(in, 1, top.data());
    // x -1..1 is 64-191; z -2 (screen y 96) to -0.5 (y 168).
    CHECK(covered(top.data(), 128, 130));
    CHECK(covered(top.data(), 66, 100) && covered(top.data(), 189, 165));
    CHECK(!covered(top.data(), 60, 130) && !covered(top.data(), 195, 130));
    CHECK(!covered(top.data(), 128, 92) && !covered(top.data(), 128, 172));
    const uint32_t floor_px = top[130 * 256 + 128];  // red: the floor, not the flat or the half-screen one
    CHECK((floor_px & 63u) >= 60u && ((floor_px >> 8) & 63u) == 0u && ((floor_px >> 16) & 63u) == 0u);

    // The same from the thread of the large frames and as the window's picture over the background.
    CHECK(f != nullptr);
    CHECK_EQ(scale, 1);
    if (f) CHECK(covered(f, 128, 130) && !covered(f, 128, 60));
    frame(cpu);
    CHECK_EQ(ds::top_screen.scale, 1);
    if (ds::top_screen.scale == 1) {
        CHECK_EQ(ds::top_screen.pixels[60 * 256 + 128], ds::kTopBackground);
        const uint32_t p = ds::top_screen.pixels[130 * 256 + 128];
        CHECK((p >> 24) == 0xFFu && ((p >> 16) & 255u) >= 0xF0u && (p & 0xFFFFu) == 0u);
    }

    // Without a valid matrix (another view of the game's) nothing goes into it; off, no list and no frame.
    double m[16];
    hand_top_matrix(m);
    ds::gpu3d_set_top_matrix(m, false);
    perspective(cpu);
    floor_quad(cpu, 31, -0x1000, -0x2000, 0x1000, -0x800, -0x400);
    gx(cpu, 0x50, {0});
    frame(cpu);
    CHECK_EQ(ds::gpu3d_render_list().polygons.size(), 1u);
    CHECK(!ds::gpu3d_render_list().has_top);
    ds::gpu3d_set_top_view(false, 1);
    frame(cpu);
    CHECK(ds::gpu3d_top_frame(scale) == nullptr);
    frame(cpu);
    CHECK_EQ(ds::top_screen.scale, 0);
}

// BOX_TEST: a box out of the game's view but in the top view's counts as inside (the game then draws it);
// with the top view off it is outside as before.
TEST(top_view_box_test) {
    Cpu cpu = top_scene();
    perspective(cpu);
    const uint32_t gxstat = 0x04000600;
    // x -0.25..0.25, y -0.9..-0.8, z -0.3..-0.2: far below the game's view, in the top view.
    auto box = [&] { gx(cpu, 0x70, {vtx16(-0x400, -0xE66), vtx16(-0x4CD, 0x800), vtx16(0x19A, 0x19A)}); };
    box();
    CHECK(read32(cpu, gxstat) & 2);
    CHECK_EQ(ds::gpu3d_stats.top_boxes, 1u);
    // x 5..6: in neither.
    gx(cpu, 0x70, {vtx16(0x5000, -0x400), vtx16(-0x1000, 0x1000), vtx16(0x800, 0x800)});
    CHECK_EQ(read32(cpu, gxstat) & 2, 0u);
    ds::gpu3d_set_top_view(false, 1);
    box();
    CHECK_EQ(read32(cpu, gxstat) & 2, 0u);
    CHECK_EQ(ds::gpu3d_stats.top_boxes, 1u);
}

TEST(top_view_hooks_follow_the_camera) {
    Cpu cpu = fresh();
    const Vec mario = {0, 0, 0};
    const Camera cam({-800, 400, 0}, {200, 50, 0}, mario);
    put_camera(cpu, cam);
    ds::top_view_configure(true, ds::TopZoom::Middle, true);
    ds::gpu3d_set_top_view(true, 1);
    CHECK(!ds::top_view_ready());
    // Camera::Render, then its view matrix installed: the top view is ready.
    cpu.r[0] = kCam;
    hle_top_camera(cpu);
    cpu.r[0] = kCam + 0x50;
    hle_top_view_matrix(cpu);
    CHECK(ds::top_view_ready());
    CHECK_EQ(ds::top_view_stats().matrices, 1u);
    // Another view (a special drawing): counted, the window keeps showing it for a while.
    cpu.r[0] = 0x02202000;
    hle_top_view_matrix(cpu);
    CHECK_EQ(ds::top_view_stats().other_views, 1u);
    CHECK(ds::top_view_ready());

    // An actor the game leaves undrawn for being out of its camera's sight, near Mario: drawn anyway.
    const int32_t near_pos[3] = {fx(300), fx(-200), fx(500)}, far_pos[3] = {fx(9000), 0, 0};
    put_vec(cpu, kActor + 0x5c, near_pos);
    write32(cpu, kActor + 0xb0, 0x0A);
    CHECK_EQ(before_render(cpu, 0), 1u);
    CHECK_EQ(before_render(cpu, 1), 1u);  // drawn by the game: as it is
    write32(cpu, kActor + 0xb0, 0x2A);    // its area hidden
    CHECK_EQ(before_render(cpu, 0), 0u);
    write32(cpu, kActor + 0xb0, 0x08);    // the profile draws it anyway when out of sight: not this one
    CHECK_EQ(before_render(cpu, 0), 0u);
    write32(cpu, kActor + 0xb0, 0x0A);
    write8(cpu, kActor + 0x0f, 1);        // being removed
    CHECK_EQ(before_render(cpu, 0), 0u);
    write8(cpu, kActor + 0x0f, 0);
    write8(cpu, kActor + 0x13, 8);        // paused
    CHECK_EQ(before_render(cpu, 0), 0u);
    write8(cpu, kActor + 0x13, 0);
    put_vec(cpu, kActor + 0x5c, far_pos);  // outside the top view
    CHECK_EQ(before_render(cpu, 0), 0u);
    CHECK_EQ(ds::top_view_stats().drawn_anyway, 1u);

    // Half a second later without the camera: no longer ready, actors as the game has them.
    for (int i = 0; i < 31; ++i) frame(cpu);
    CHECK(!ds::top_view_ready());
    put_vec(cpu, kActor + 0x5c, near_pos);
    CHECK_EQ(before_render(cpu, 0), 0u);
    // Off: the hooks do nothing.
    ds::top_view_configure(false, ds::TopZoom::Middle, true);
    cpu.r[0] = kCam;
    hle_top_camera(cpu);
    cpu.r[0] = kCam + 0x50;
    hle_top_view_matrix(cpu);
    CHECK(!ds::top_view_ready());
    ds::gpu3d_set_top_view(false, 1);
}
