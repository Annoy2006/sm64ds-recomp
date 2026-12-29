// The geometry engine of the DS (GBATEK "DS 3D Matrix Load/Multiply", "DS 3D Matrix Stack", "DS 3D
// Polygon Attributes", "DS 3D Polygon Definitions by Vertices", "DS 3D Polygon Light Parameters", "DS 3D
// Texture Coordinates", "DS 3D Viewport", "DS 3D Tests", "DS 3D Status"). Where GBATEK leaves the exact
// integer steps open (lighting, culling), the hardware tests of the melonDS project were the reference.

#include "gpu3d.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include "hw.hpp"
#include "io.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "texture_pack.hpp"

namespace ds {

Gpu3dStats gpu3d_stats;

namespace {

HiresStats hires_stats;  // under Hires::mutex

// Matrices are row-major with 12 fractional bits; vectors are rows (v' = v * M).
using Mat = std::array<int32_t, 16>;
constexpr Mat kIdentity = {0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0x1000, 0, 0, 0, 0, 0x1000};

Mat mul(const Mat& a, const Mat& b) {
    Mat r{};
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            int64_t sum = 0;
            for (int k = 0; k < 4; ++k) sum += int64_t{a[i * 4 + k]} * b[k * 4 + j];
            r[i * 4 + j] = static_cast<int32_t>(sum >> 12);
        }
    return r;
}

int32_t sext(uint32_t v, int bits) { return static_cast<int32_t>(v << (32 - bits)) >> (32 - bits); }
int32_t s16(uint32_t v) { return static_cast<int16_t>(v & 0xFFFF); }

int param_count(uint8_t c) {
    switch (c) {
        case 0x16: case 0x18: return 16;
        case 0x17: case 0x19: return 12;
        case 0x1A: return 9;
        case 0x1B: case 0x1C: case 0x70: return 3;
        case 0x23: case 0x71: return 2;
        case 0x34: return 32;
        case 0x10: case 0x12: case 0x13: case 0x14: case 0x20: case 0x21: case 0x22: case 0x24: case 0x25:
        case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x30: case 0x31: case 0x32:
        case 0x33: case 0x40: case 0x50: case 0x60: case 0x72: return 1;
        default: return 0;  // 0x00 NOP, 0x11 MTX_PUSH, 0x15 MTX_IDENTITY, 0x41 END_VTXS, undefined ones
    }
}

// A vertex in clip space, before clipping.
struct ClipVertex {
    std::array<int32_t, 4> pos{};
    std::array<int32_t, 3> color{};  // 9 bits per channel
    int32_t s = 0, t = 0;
    std::array<int32_t, 4> top{};  // the top view's clip position (gpu3d_set_top_view), if top_ok
    bool top_ok = false;
};

int32_t color9(int c5) { return c5 ? (c5 << 4) | 0xF : 0; }

// Where `in` (inside, distance din >= 0) to `out` (distance dout < 0) crosses a plane (sign * pos[comp] =
// w * k with k = knum / kden).
ClipVertex intersect(const ClipVertex& in, const ClipVertex& out, int64_t din, int64_t dout, int comp, int sign,
                     int64_t knum, int64_t kden) {
    const int64_t num = din, den = din - dout;
    auto lerp = [&](int32_t a, int32_t b) { return static_cast<int32_t>(a + (int64_t{b} - a) * num / den); };
    ClipVertex r;
    for (int i = 0; i < 4; ++i) r.pos[i] = lerp(in.pos[i], out.pos[i]);
    r.pos[comp] = static_cast<int32_t>(sign * (knum == kden ? int64_t{r.pos[3]} : int64_t{r.pos[3]} * knum / kden));
    for (int i = 0; i < 3; ++i) r.color[i] = lerp(in.color[i], out.color[i]);
    r.s = lerp(in.s, out.s);
    r.t = lerp(in.t, out.t);
    return r;
}

// Keeps the part of the polygon where sign * pos[comp] <= w * knum / kden.
int clip_plane(const ClipVertex* in, int n, ClipVertex* out, int comp, int sign, int64_t knum = 1, int64_t kden = 1) {
    int m = 0;
    for (int i = 0; i < n; ++i) {
        const ClipVertex& a = in[i];
        const ClipVertex& b = in[(i + 1) % n];
        const int64_t da = int64_t{a.pos[3]} * knum - int64_t{sign} * a.pos[comp] * kden;
        const int64_t db = int64_t{b.pos[3]} * knum - int64_t{sign} * b.pos[comp] * kden;
        if (da >= 0) out[m++] = a;
        // Always from the inside vertex, so that an edge two polygons share is cut the same way in both.
        if (da >= 0 && db < 0) out[m++] = intersect(a, b, da, db, comp, sign, knum, kden);
        else if (da < 0 && db >= 0) out[m++] = intersect(b, a, db, da, comp, sign, knum, kden);
    }
    return m;
}

// Clips against the view volume (-w <= x, y, z <= w; for the wide frame -w * k <= x <= w * k with
// k = xnum / xden); returns the new vertex count (0: nothing left).
int clip_polygon(ClipVertex* v, int n, int64_t xnum = 1, int64_t xden = 1) {
    ClipVertex tmp[12];
    for (int comp = 2; comp >= 0 && n > 0; --comp) {  // Z, then Y, then X, as the hardware does
        const int64_t knum = comp == 0 ? xnum : 1, kden = comp == 0 ? xden : 1;
        n = clip_plane(v, n, tmp, comp, 1, knum, kden);
        n = n ? clip_plane(tmp, n, v, comp, -1, knum, kden) : 0;
    }
    return n;
}

// Not a DS command: gpu3d_push_material's entry, with one of the two values as its parameter.
constexpr uint8_t kInternal = 0xFF;
constexpr uint32_t kSaveMaterial = 0x534D4C31u, kRestoreMaterial = 0x534D4C32u;
constexpr uint32_t kTintOn = 0x54494E31u, kTintOff = 0x54494E30u;  // gpu3d_set_tint
constexpr int32_t kTint[3] = {72, 256, 96};  // per channel, of 256

struct SavedMaterial {
    uint32_t texparam = 0, pltt = 0;
    std::array<int, 3> color{}, diffuse{}, ambient{}, specular{}, emission{};
    bool shine_table_on = false;
};

struct Geometry {
    Mat proj = kIdentity, pos = kIdentity, vec = kIdentity, tex = kIdentity, clip = kIdentity;
    bool clip_dirty = false;
    Mat proj_stack = kIdentity, tex_stack = kIdentity;
    std::array<Mat, 32> pos_stack{}, vec_stack{};
    int proj_sp = 0, tex_sp = 0, pos_sp = 0;
    int matrix_mode = 0;
    bool box_result = false, stack_error = false;

    std::array<int32_t, 3> vtx{};    // current vertex (s16, 12 fractional bits)
    std::array<int, 3> color{};      // current vertex color (5 bits per channel)
    int32_t raw_s = 0, raw_t = 0, s = 0, t = 0;
    uint32_t attr_pending = 0, attr = 0, texparam = 0, pltt = 0;
    std::array<int, 3> diffuse{}, ambient{}, specular{}, emission{};
    bool shine_table_on = false;
    SavedMaterial saved;
    bool tint = false;  // gpu3d_set_tint
    std::array<uint8_t, 128> shine_table{};
    std::array<std::array<int32_t, 3>, 4> light_dir{};  // direction in view space, negated, 9 fractional bits
    std::array<std::array<int, 3>, 4> light_color{};
    std::array<int32_t, 4> spec_recip{};

    int prim = 0, prim_count = 0;
    bool strip_odd = false;
    std::array<ClipVertex, 4> prim_buf{};
    int vx = 0, vy = 0, vw = 256, vh = 192;  // viewport: left, top, width, height

    std::vector<Polygon3D> list;
    uint32_t vertex_count = 0;
    bool overflow = false;
    // Widescreen: the wide list, made since the last swap (complete if widescreen was on all along).
    std::vector<Polygon3D> wide_list;
    uint32_t wide_vertex_count = 0;
    bool wide_complete = false;
    bool widened = false;  // a polygon of the wide list since the last swap was clipped with the wider view
    // The top view: the list seen from above, made since the last swap; the position matrix times the
    // matrix to the top view's clip space (top_clip_ok: the projection now is a perspective one).
    std::vector<Polygon3D> top_list;
    uint32_t top_vertex_count = 0;
    std::array<double, 16> top_clip{};
    bool top_clip_ok = false;
    bool swap_pending = false;
    uint32_t swap_flags = 0;
    std::deque<std::pair<uint8_t, uint32_t>> queue;  // commands waiting for the swap

    std::array<int32_t, 4> pos_test{};
    std::array<int16_t, 3> vec_test{};
    uint32_t irq_mode = 0;

    // Decoding of packed GXFIFO words, and gathering of a command's parameters.
    uint32_t packed = 0;
    int packed_left = 0, param_left = 0;
    uint8_t gather_cmd = 0;
    int gathered = 0;
    std::array<uint32_t, 32> params{};
};

Geometry geo;
size_t max_polygons = 2048;
uint32_t max_vertices = 6144;
bool wide_on = false;  // widescreen (set by the window, on the game's thread like the geometry)
// The top view (set by the window and by the game's camera, on the game's thread too).
bool top_on = false;
int top_scale = 2;
std::array<double, 16> top_matrix{};
bool top_matrix_ok = false;
RenderList render_list;
std::vector<uint32_t> frame(256 * 192, 0);
std::array<uint32_t, 64> render_key{};  // the 3D registers the last frame was rendered with
bool render_dirty = true;

// The input of the last frame rendered (shared with the high-resolution thread while it draws).
RenderInput render_input;
bool render_input_valid = false;  // false: the 3D engine was off, nothing to draw

// The high-resolution frames: one thread that draws the job it is given (with the worker threads) while
// the game runs on. Only the game's thread starts jobs and reads the result, after waiting for it.
std::atomic<HiresRenderer> hires_renderer{nullptr};
std::atomic<bool> other_works{true};  // the other renderer drew the last large frame given to it

// The DS's own frame (`frame`, gpu3d_line) while the graphics card draws the large one: what the window
// shows then is the large frame, so the small one is drawn only when something reads it (gpu3d_line:
// display capture, a screenshot); the 2D engine leaves it out of its own picture (gpu3d_line_for_2d).
bool native_stale = false;  // `frame` is not drawn yet for the list being shown
int native_wanted = 0;      // frames for which it is drawn anyway (gpu3d_want_native)

struct Hires {
    std::mutex mutex;
    std::condition_variable wake, done;
    void (*task)() = nullptr;    // gpu3d_on_hires_thread
    std::atomic<int> wanted{1};  // set by the window
    bool busy = false;           // a job is being drawn
    int job_scale = 0;           // 0: no large frame, only the top view
    bool job_wide = false;
    bool job_empty = false;      // the 3D engine is off: a transparent frame
    int job_top = 0;             // the top view's scale, 0: none
    std::vector<uint32_t> pixels;
    int scale = 0;               // of `pixels` once done (0: nothing there)
    bool wide = false;           // `pixels` are kWideWidth (not 256) times scale wide
    std::vector<uint32_t> top_pixels;
    int top_scale = 0;           // of `top_pixels` once done (0: nothing there)
    bool started = false;

    void run() {
        for (;;) {
            int s, top;
            bool empty, w;
            void (*t)() = nullptr;
            {
                std::unique_lock<std::mutex> lock(mutex);
                wake.wait(lock, [&] { return busy || task; });
                t = busy ? nullptr : task;
                s = job_scale;
                w = job_wide;
                empty = job_empty;
                top = job_top;
            }
            if (t) {
                t();
                std::lock_guard<std::mutex> lock(mutex);
                task = nullptr;
                done.notify_all();
                continue;
            }
            const auto t0 = std::chrono::steady_clock::now();
            bool other = false;
            if (s > 0) {
                pixels.resize(static_cast<size_t>((w ? kWideWidth : 256) * s) * 192 * s);
                if (empty) {
                    std::fill(pixels.begin(), pixels.end(), 0u);
                } else {
                    const HiresRenderer r = hires_renderer.load();
                    other = r && r(render_input, s, pixels.data(), w);
                    if (r) other_works = other;
                    if (!other) render3d(render_input, s, pixels.data(), w);
                }
            }
            if (top > 0) {  // the top view, by the processor (its frame is small)
                top_pixels.resize(static_cast<size_t>(256 * top) * 192 * top);
                if (empty || !render_input.has_top) std::fill(top_pixels.begin(), top_pixels.end(), 0u);
                else render3d_top(render_input, top, top_pixels.data());
            }
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::lock_guard<std::mutex> lock(mutex);
            scale = s;
            wide = w;
            top_scale = top;
            busy = false;
            if (s > 0) {  // the times count for the large frames (the top view's time with them)
                hires_stats.scale = s;
                hires_stats.width = w ? kWideWidth : 256;
                ++hires_stats.frames;
                if (other) ++hires_stats.gpu_frames;
                hires_stats.draw_ms += ms;
                hires_stats.max_ms = std::max(hires_stats.max_ms, ms);
            }
            done.notify_all();
        }
    }
    void wait() {
        std::unique_lock<std::mutex> lock(mutex);
        if (!busy) return;
        const auto t0 = std::chrono::steady_clock::now();
        done.wait(lock, [&] { return !busy; });
        hires_stats.wait_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++hires_stats.waits;
    }
    void idle() {  // as wait, not counted as the game waiting
        std::unique_lock<std::mutex> lock(mutex);
        done.wait(lock, [&] { return !busy; });
    }
    // Runs `t` on the thread, between frames.
    void call(void (*t)()) {
        std::unique_lock<std::mutex> lock(mutex);
        if (!started) {  // no thread yet: nothing was ever made current there
            lock.unlock();
            t();
            return;
        }
        done.wait(lock, [&] { return !busy && !task; });
        task = t;
        wake.notify_all();
        done.wait(lock, [&] { return task == nullptr; });
    }
    // `s` 0: only the top view (`top` > 0).
    void start(int s, bool w, bool empty, int top) {
        wait();
        std::lock_guard<std::mutex> lock(mutex);
        if (!started) {
            started = true;
            std::thread([this] { run(); }).detach();
        }
        job_scale = s;
        job_wide = w;
        job_empty = empty;
        job_top = top;
        scale = 0;
        top_scale = 0;
        busy = true;
        wake.notify_all();
    }
};
Hires& hires = *new Hires;  // never destroyed: its thread waits on it until the program ends

// ---- Matrices ----------------------------------------------------------------------------------------

void update_clip() {
    if (!geo.clip_dirty) return;
    geo.clip = mul(geo.pos, geo.proj);
    geo.clip_dirty = false;
    // The top view: only for a perspective projection (the game's 3D world, not a 2D-like layer).
    geo.top_clip_ok = top_on && top_matrix_ok && (geo.proj[3] != 0 || geo.proj[7] != 0 || geo.proj[11] != 0);
    if (!geo.top_clip_ok) return;
    for (int i = 0; i < 4; ++i)
        for (int j = 0; j < 4; ++j) {
            double sum = 0;
            for (int k = 0; k < 4; ++k) sum += geo.pos[static_cast<size_t>(i * 4 + k)] * top_matrix[static_cast<size_t>(k * 4 + j)];
            geo.top_clip[static_cast<size_t>(i * 4 + j)] = sum / 4096.0;
        }
}

Mat param_4x4(const uint32_t* p) {
    Mat m{};
    for (int i = 0; i < 16; ++i) m[i] = static_cast<int32_t>(p[i]);
    return m;
}

Mat param_4x3(const uint32_t* p) {
    Mat m{};
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 3; ++c) m[r * 4 + c] = static_cast<int32_t>(p[r * 3 + c]);
    m[15] = 0x1000;
    return m;
}

Mat param_3x3(const uint32_t* p) {
    Mat m{};
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) m[r * 4 + c] = static_cast<int32_t>(p[r * 3 + c]);
    m[15] = 0x1000;
    return m;
}

// Mode 0 projection, 1 position, 2 position and vector, 3 texture.
void load_matrix(const Mat& m) {
    switch (geo.matrix_mode) {
        case 0: geo.proj = m; break;
        case 1: geo.pos = m; break;
        case 2: geo.pos = geo.vec = m; break;
        default: geo.tex = m; return;
    }
    geo.clip_dirty = true;
}

// M = P * M. `vector_too`: whether mode 2 also changes the vector matrix (not for MTX_SCALE).
void mult_matrix(const Mat& p, bool vector_too = true) {
    switch (geo.matrix_mode) {
        case 0: geo.proj = mul(p, geo.proj); break;
        case 1: geo.pos = mul(p, geo.pos); break;
        case 2:
            geo.pos = mul(p, geo.pos);
            if (vector_too) geo.vec = mul(p, geo.vec);
            break;
        default: geo.tex = mul(p, geo.tex); return;
    }
    geo.clip_dirty = true;
}

void push_matrix() {
    switch (geo.matrix_mode) {
        case 0:
            if (geo.proj_sp > 0) geo.stack_error = true;
            geo.proj_stack = geo.proj;
            geo.proj_sp = (geo.proj_sp + 1) & 1;
            break;
        case 3:
            if (geo.tex_sp > 0) geo.stack_error = true;
            geo.tex_stack = geo.tex;
            geo.tex_sp = (geo.tex_sp + 1) & 1;
            break;
        default:
            if (geo.pos_sp >= 31) geo.stack_error = true;
            geo.pos_stack[geo.pos_sp & 31] = geo.pos;
            geo.vec_stack[geo.pos_sp & 31] = geo.vec;
            geo.pos_sp = (geo.pos_sp + 1) & 63;
            break;
    }
}

void pop_matrix(uint32_t p) {
    switch (geo.matrix_mode) {
        case 0:
            if (geo.proj_sp == 0) geo.stack_error = true;
            geo.proj_sp = (geo.proj_sp - 1) & 1;
            geo.proj = geo.proj_stack;
            geo.clip_dirty = true;
            break;
        case 3:
            if (geo.tex_sp == 0) geo.stack_error = true;
            geo.tex_sp = (geo.tex_sp - 1) & 1;
            geo.tex = geo.tex_stack;
            break;
        default:
            geo.pos_sp = (geo.pos_sp - sext(p, 6)) & 63;
            if (geo.pos_sp >= 31) geo.stack_error = true;
            geo.pos = geo.pos_stack[geo.pos_sp & 31];
            geo.vec = geo.vec_stack[geo.pos_sp & 31];
            geo.clip_dirty = true;
            break;
    }
}

void store_matrix(uint32_t p) {
    switch (geo.matrix_mode) {
        case 0: geo.proj_stack = geo.proj; break;
        case 3: geo.tex_stack = geo.tex; break;
        default: {
            const uint32_t i = p & 31;
            if (i == 31) geo.stack_error = true;
            geo.pos_stack[i] = geo.pos;
            geo.vec_stack[i] = geo.vec;
            break;
        }
    }
}

void restore_matrix(uint32_t p) {
    switch (geo.matrix_mode) {
        case 0: geo.proj = geo.proj_stack; geo.clip_dirty = true; break;
        case 3: geo.tex = geo.tex_stack; break;
        default: {
            const uint32_t i = p & 31;
            if (i == 31) geo.stack_error = true;
            geo.pos = geo.pos_stack[i];
            geo.vec = geo.vec_stack[i];
            geo.clip_dirty = true;
            break;
        }
    }
}

// ---- Lighting and texture coordinates ----------------------------------------------------------------

int texcoord_mode() { return static_cast<int>(geo.texparam >> 30); }

void set_normal(uint32_t p) {
    const int32_t n[3] = {sext(p, 10), sext(p >> 10, 10), sext(p >> 20, 10)};  // 9 fractional bits
    const Mat& tm = geo.tex;
    if (texcoord_mode() == 2) {  // texture coordinates from the normal (environment mapping)
        geo.s = s16(geo.raw_s + ((int64_t{n[0]} * tm[0] + int64_t{n[1]} * tm[4] + int64_t{n[2]} * tm[8]) >> 21));
        geo.t = s16(geo.raw_t + ((int64_t{n[0]} * tm[1] + int64_t{n[1]} * tm[5] + int64_t{n[2]} * tm[9]) >> 21));
    }
    const Mat& v = geo.vec;
    int32_t nt[3];  // the normal in view space, 11-bit signed, 9 fractional bits
    for (int i = 0; i < 3; ++i)
        nt[i] = sext(static_cast<uint32_t>((int64_t{n[0]} * v[i] + int64_t{n[1]} * v[4 + i] + int64_t{n[2]} * v[8 + i]) >> 12), 11);

    uint32_t acc[3];
    for (int c = 0; c < 3; ++c) acc[c] = static_cast<uint32_t>(geo.emission[c]) << 14;
    for (int i = 0; i < 4; ++i) {
        if (!(geo.attr & (1u << i))) continue;
        const auto& l = geo.light_dir[i];
        int32_t dot = ((l[0] * nt[0]) >> 9) + ((l[1] * nt[1]) >> 9) + ((l[2] * nt[2]) >> 9);
        int32_t shine = 0;
        if (dot > 0) {
            const int32_t diffuse = sext(static_cast<uint32_t>(dot), 11);
            for (int c = 0; c < 3; ++c)
                acc[c] += static_cast<uint32_t>(geo.diffuse[c] * geo.light_color[i][c] * diffuse) & 0xFFFFF;
            // Specular: the half-way vector between the light and the line of sight (0, 0, -1).
            int32_t h = sext(static_cast<uint32_t>(dot + nt[2]), 11);
            h = ((h * h) >> 10) & 0x3FF;
            shine = ((h * geo.spec_recip[i]) >> 8) - 0x200;
            shine = shine < 0 ? 0 : std::clamp(sext(static_cast<uint32_t>(shine), 14), 0, 0x1FF);
        }
        if (geo.shine_table_on) shine = geo.shine_table[shine >> 2] << 1;
        for (int c = 0; c < 3; ++c)
            acc[c] += static_cast<uint32_t>((geo.specular[c] * shine + (geo.ambient[c] << 9)) * geo.light_color[i][c]);
    }
    for (int c = 0; c < 3; ++c) geo.color[c] = static_cast<int>(std::min<uint32_t>(31, acc[c] >> 14));
}

void set_light_vector(uint32_t p) {
    const int l = static_cast<int>(p >> 30);
    const int32_t d[3] = {sext(p, 10), sext(p >> 10, 10), sext(p >> 20, 10)};
    const Mat& v = geo.vec;
    int32_t z = 0;
    for (int i = 0; i < 3; ++i) {
        const int32_t t = static_cast<int32_t>((int64_t{d[0]} * v[i] + int64_t{d[1]} * v[4 + i] + int64_t{d[2]} * v[8 + i]) >> 12);
        geo.light_dir[l][i] = sext(static_cast<uint32_t>(-t), 11);
        if (i == 2) z = sext(static_cast<uint32_t>(t), 11);
    }
    const int32_t den = 0x200 - z;
    geo.spec_recip[l] = den ? (1 << 18) / den : 0;
}

void set_texcoord(uint32_t p) {
    geo.raw_s = s16(p);
    geo.raw_t = s16(p >> 16);
    if (texcoord_mode() == 1) {
        const Mat& m = geo.tex;
        geo.s = s16(static_cast<uint32_t>((int64_t{geo.raw_s} * m[0] + int64_t{geo.raw_t} * m[4] + m[8] + m[12]) >> 12));
        geo.t = s16(static_cast<uint32_t>((int64_t{geo.raw_s} * m[1] + int64_t{geo.raw_t} * m[5] + m[9] + m[13]) >> 12));
    } else {
        geo.s = geo.raw_s;
        geo.t = geo.raw_t;
    }
}

// ---- Polygons --------------------------------------------------------------------------------------

// Facing: the sign of the determinant of the first three vertices' (x, y, w); > 0 is the front side.
int facing(const ClipVertex& a, const ClipVertex& b, const ClipVertex& c) {
    using I = __int128;
    const I det = I{a.pos[0]} * (I{b.pos[1]} * c.pos[3] - I{b.pos[3]} * c.pos[1]) -
                  I{a.pos[1]} * (I{b.pos[0]} * c.pos[3] - I{b.pos[3]} * c.pos[0]) +
                  I{a.pos[3]} * (I{b.pos[0]} * c.pos[1] - I{b.pos[1]} * c.pos[0]);
    return det > 0 ? 1 : det < 0 ? -1 : 0;
}

// The polygon `v` (n vertices, clipped) on the screen in the viewport (vx, vy, vw, vh), moved right by
// `shift` pixels. False if it is left out (a 1-dot polygon too far away, W out of range).
bool make_polygon(const ClipVertex* v, int n, int shift, Polygon3D& poly, int vx, int vy, int vw, int vh) {
    const uint32_t attr = geo.tint && ((geo.attr >> 4) & 3) == 1 ? geo.attr & ~0x30u : geo.attr;  // tinted: decal drawn modulated
    poly.count = n;
    poly.attr = attr;
    poly.texparam = geo.texparam;
    poly.pltt = geo.pltt;
    const uint32_t alpha = (attr >> 16) & 31, format = (geo.texparam >> 26) & 7;
    poly.translucent = (alpha > 0 && alpha < 31) || format == 1 || format == 6;
    bool same_dot = true;
    bool all_far = true;
    const int64_t dot_limit = int64_t{io::reg16(0x610) & 0x7FFF} << 9;
    for (int i = 0; i < n; ++i) {
        const ClipVertex& c = v[i];
        Vertex3D& o = poly.v[i];
        const int64_t w = c.pos[3] & 0xFFFFFF;  // W is 24 bits from here on
        if (w <= 0) return false;
        o.w = static_cast<int32_t>(w);
        // The shift inside the division: x may lie left of the viewport (wider view), the sum not.
        o.x = static_cast<int32_t>(((int64_t{c.pos[0]} + w) * vw + 2 * w * shift) / (2 * w)) + vx;
        o.y = static_cast<int32_t>((w - int64_t{c.pos[1]}) * vh / (2 * w)) + vy;
        o.xf = static_cast<int32_t>(((int64_t{c.pos[0]} + w) * vw * 256 + 2 * w * shift * 256) / (2 * w)) + vx * 256;
        o.yf = static_cast<int32_t>((w - int64_t{c.pos[1]}) * vh * 256 / (2 * w)) + vy * 256;
        o.z = static_cast<int32_t>(std::clamp<int64_t>((int64_t{c.pos[2]} * 0x4000 / w + 0x3FFF) * 0x200, 0, 0xFFFFFF));
        o.r = c.color[0];
        o.g = c.color[1];
        o.b = c.color[2];
        o.s = c.s;
        o.t = c.t;
        if (o.x != poly.v[0].x || o.y != poly.v[0].y) same_dot = false;
        if (w <= dot_limit) all_far = false;
    }
    return (attr & 0x2000) || !same_dot || !all_far;  // not a 1-dot polygon too far away
}

bool make_polygon(const ClipVertex* v, int n, int shift, Polygon3D& poly) {
    return make_polygon(v, n, shift, poly, geo.vx, geo.vy, geo.vw, geo.vh);
}

// A vertex (4.12) in the top view's clip space, 4.12 (W is 1.0 there); geo.top_clip_ok must hold.
std::array<int32_t, 4> top_position(int64_t x, int64_t y, int64_t z) {
    const auto& t = geo.top_clip;
    const double xr = x / 4096.0, yr = y / 4096.0, zr = z / 4096.0;
    std::array<int32_t, 4> out;
    for (size_t j = 0; j < 4; ++j) {
        const double c = (xr * t[j] + yr * t[4 + j] + zr * t[8 + j] + t[12 + j]) * 4096.0;
        out[j] = static_cast<int32_t>(std::clamp(std::llround(c), -(1ll << 28), 1ll << 28));
    }
    return out;
}

// The top view: the polygon once more, seen from above (its own front and back, clipped to its view),
// into the whole 256 x 192 frame. Only what the game draws over the whole screen.
void add_top_polygon(const ClipVertex* in, int n) {
    if (geo.vx != 0 || geo.vw != 256 || geo.vy != 0 || geo.vh != 192) return;
    ClipVertex v[12];
    for (int i = 0; i < n; ++i) {
        if (!in[i].top_ok) return;
        v[i] = in[i];
        v[i].pos = in[i].top;
    }
    const uint32_t attr = geo.attr;
    const int side = facing(v[0], v[1], v[2]);
    if (side > 0 && !(attr & 0x80)) return;
    if (side < 0 && !(attr & 0x40)) return;
    n = clip_polygon(v, n);
    if (n == 0 || geo.top_list.size() >= 2 * max_polygons || geo.top_vertex_count + n > 2 * max_vertices) return;
    Polygon3D poly;
    if (!make_polygon(v, n, 0, poly, 0, 0, 256, 192)) return;
    geo.top_vertex_count += static_cast<uint32_t>(n);
    geo.top_list.push_back(poly);
}

// Widescreen: whether the view now reaches the wider sides. Only a perspective projection (W from the
// position: the clip matrix's W column is not (0, 0, 0, 1)) over the whole screen width; a 2D-like
// orthographic one, or a viewport over part of the screen, stays as it is (moved to the middle).
bool view_widens() {
    if (geo.vx != 0 || geo.vw != 256) return false;
    update_clip();
    const Mat& m = geo.clip;
    return m[3] != 0 || m[7] != 0 || m[11] != 0;
}

void submit_polygon(const ClipVertex* in, int n) {
    if (top_on) add_top_polygon(in, n);  // before the game's view leaves it out: from above it may show
    const uint32_t attr = geo.attr;
    const int side = facing(in[0], in[1], in[2]);
    if (side > 0 && !(attr & 0x80)) return;  // front side not drawn
    if (side < 0 && !(attr & 0x40)) return;  // back side not drawn

    if (!(attr & 0x1000))  // beyond the far plane: the whole polygon is left out
        for (int i = 0; i < n; ++i)
            if (in[i].pos[2] > in[i].pos[3]) return;

    if (wide_on) {  // the wide frame: the same, the sides further out
        ClipVertex v[12];
        std::copy(in, in + n, v);
        const bool widen = view_widens();
        geo.widened = geo.widened || widen;
        const int m = widen ? clip_polygon(v, n, geo.vw + 2 * kWideMargin, geo.vw) : clip_polygon(v, n);
        Polygon3D poly;  // in the wide frame the DS's screen starts kWideMargin pixels from the left
        if (m > 0 && geo.wide_list.size() < 2 * max_polygons && geo.wide_vertex_count + m <= 2 * max_vertices &&
            make_polygon(v, m, kWideMargin, poly)) {
            geo.wide_vertex_count += static_cast<uint32_t>(m);
            geo.wide_list.push_back(poly);
        }
    }

    ClipVertex v[12];
    std::copy(in, in + n, v);
    n = clip_polygon(v, n);
    if (n == 0) return;
    if (geo.list.size() >= max_polygons || geo.vertex_count + n > max_vertices) {
        geo.overflow = true;
        return;
    }
    Polygon3D poly;
    if (!make_polygon(v, n, 0, poly)) return;
    geo.vertex_count += static_cast<uint32_t>(n);
    geo.list.push_back(poly);
}

void submit_vertex() {
    update_clip();
    const Mat& m = geo.clip;
    const int64_t x = geo.vtx[0], y = geo.vtx[1], z = geo.vtx[2];
    ClipVertex cv;
    for (int j = 0; j < 4; ++j) cv.pos[j] = static_cast<int32_t>((x * m[j] + y * m[4 + j] + z * m[8 + j] + 0x1000 * int64_t{m[12 + j]}) >> 12);
    for (int c = 0; c < 3; ++c) cv.color[c] = geo.tint ? gpu3d_tint_channel(c, color9(geo.color[c])) : color9(geo.color[c]);
    if (geo.top_clip_ok) {  // the top view's clip position (W is 1.0 there)
        cv.top = top_position(x, y, z);
        cv.top_ok = true;
    }
    if (texcoord_mode() == 3) {  // texture coordinates from the vertex position
        const Mat& t = geo.tex;
        cv.s = s16(static_cast<uint32_t>(((x * t[0] + y * t[4] + z * t[8]) >> 24) + geo.raw_s));
        cv.t = s16(static_cast<uint32_t>(((x * t[1] + y * t[5] + z * t[9]) >> 24) + geo.raw_t));
    } else {
        cv.s = geo.s;
        cv.t = geo.t;
    }

    auto& b = geo.prim_buf;
    switch (geo.prim) {
        case 0:  // triangles
            b[geo.prim_count++] = cv;
            if (geo.prim_count == 3) {
                submit_polygon(b.data(), 3);
                geo.prim_count = 0;
            }
            break;
        case 1:  // quads
            b[geo.prim_count++] = cv;
            if (geo.prim_count == 4) {
                submit_polygon(b.data(), 4);
                geo.prim_count = 0;
            }
            break;
        case 2:  // triangle strip: 0-1-2, 2-1-3, 2-3-4, 4-3-5, ...
            if (geo.prim_count < 2) {
                b[geo.prim_count++] = cv;
            } else {
                const ClipVertex tri[3] = {geo.strip_odd ? b[1] : b[0], geo.strip_odd ? b[0] : b[1], cv};
                submit_polygon(tri, 3);
                b[0] = b[1];
                b[1] = cv;
                geo.strip_odd = !geo.strip_odd;
            }
            break;
        default:  // quad strip: 0-1-3-2, 2-3-5-4, ...
            b[geo.prim_count++] = cv;
            if (geo.prim_count == 4) {
                const ClipVertex quad[4] = {b[0], b[1], b[3], b[2]};
                submit_polygon(quad, 4);
                b[0] = b[2];
                b[1] = b[3];
                geo.prim_count = 2;
            }
            break;
    }
}

// ---- Tests -------------------------------------------------------------------------------------------

void box_test(const uint32_t* p) {
    const int32_t x0 = s16(p[0]), y0 = s16(p[0] >> 16), z0 = s16(p[1]);
    const int32_t x1 = static_cast<int16_t>(x0 + s16(p[1] >> 16)), y1 = static_cast<int16_t>(y0 + s16(p[2])),
                  z1 = static_cast<int16_t>(z0 + s16(p[2] >> 16));
    update_clip();
    const Mat& m = geo.clip;
    ClipVertex corner[8];
    for (int i = 0; i < 8; ++i) {
        const int64_t x = (i & 1) ? x1 : x0, y = (i & 2) ? y1 : y0, z = (i & 4) ? z1 : z0;
        for (int j = 0; j < 4; ++j)
            corner[i].pos[j] = static_cast<int32_t>((x * m[j] + y * m[4 + j] + z * m[8 + j] + 0x1000 * int64_t{m[12 + j]}) >> 12);
    }
    // The six faces (corner index bits: 1 = x1, 2 = y1, 4 = z1); inside if any part of one survives clipping.
    static constexpr int kFaces[6][4] = {{0, 1, 3, 2}, {4, 5, 7, 6}, {0, 2, 6, 4}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 3, 7, 6}};
    // Widescreen: inside if in the wider view, so that the game draws what only the sides show.
    const bool widen = wide_on && view_widens();
    geo.box_result = false;
    for (const auto& f : kFaces) {
        ClipVertex face[12] = {corner[f[0]], corner[f[1]], corner[f[2]], corner[f[3]]};
        if ((widen ? clip_polygon(face, 4, geo.vw + 2 * kWideMargin, geo.vw) : clip_polygon(face, 4)) > 0) {
            geo.box_result = true;
            return;
        }
    }
    // The top view: inside if it sees the box, so that the game draws what only the view from above shows.
    if (!geo.top_clip_ok || geo.vx != 0 || geo.vw != 256 || geo.vy != 0 || geo.vh != 192) return;
    for (int i = 0; i < 8; ++i) corner[i].pos = top_position((i & 1) ? x1 : x0, (i & 2) ? y1 : y0, (i & 4) ? z1 : z0);
    for (const auto& f : kFaces) {
        ClipVertex face[12] = {corner[f[0]], corner[f[1]], corner[f[2]], corner[f[3]]};
        if (clip_polygon(face, 4) > 0) {
            geo.box_result = true;
            ++gpu3d_stats.top_boxes;
            return;
        }
    }
}

void pos_test(const uint32_t* p) {
    geo.vtx = {s16(p[0]), s16(p[0] >> 16), s16(p[1])};
    update_clip();
    const Mat& m = geo.clip;
    const int64_t x = geo.vtx[0], y = geo.vtx[1], z = geo.vtx[2];
    for (int j = 0; j < 4; ++j)
        geo.pos_test[j] = static_cast<int32_t>((x * m[j] + y * m[4 + j] + z * m[8 + j] + 0x1000 * int64_t{m[12 + j]}) >> 12);
}

void vec_test(uint32_t p) {
    const int32_t n[3] = {sext(p, 10), sext(p >> 10, 10), sext(p >> 20, 10)};
    const Mat& v = geo.vec;
    for (int i = 0; i < 3; ++i)
        geo.vec_test[i] = static_cast<int16_t>(
            sext(static_cast<uint32_t>((int64_t{n[0]} * v[i] + int64_t{n[1]} * v[4 + i] + int64_t{n[2]} * v[8 + i]) >> 9), 13));
}

// ---- Commands ----------------------------------------------------------------------------------------

void run_command(uint8_t cmd, const uint32_t* p) {
    switch (cmd) {
        case kInternal:  // gpu3d_push_material: in the order of the commands around it
            if (p[0] == kSaveMaterial) {
                geo.saved = {geo.texparam, geo.pltt, geo.color, geo.diffuse, geo.ambient, geo.specular, geo.emission, geo.shine_table_on};
            } else if (p[0] == kTintOn || p[0] == kTintOff) {
                geo.tint = p[0] == kTintOn;
            } else if (p[0] == kRestoreMaterial) {
                const SavedMaterial& s = geo.saved;
                geo.texparam = s.texparam, geo.pltt = s.pltt, geo.color = s.color, geo.diffuse = s.diffuse, geo.ambient = s.ambient;
                geo.specular = s.specular, geo.emission = s.emission, geo.shine_table_on = s.shine_table_on;
            }
            break;
        case 0x10: geo.matrix_mode = static_cast<int>(p[0] & 3); break;
        case 0x11: push_matrix(); break;
        case 0x12: pop_matrix(p[0]); break;
        case 0x13: store_matrix(p[0]); break;
        case 0x14: restore_matrix(p[0]); break;
        case 0x15: load_matrix(kIdentity); break;
        case 0x16: load_matrix(param_4x4(p)); break;
        case 0x17: load_matrix(param_4x3(p)); break;
        case 0x18: mult_matrix(param_4x4(p)); break;
        case 0x19: mult_matrix(param_4x3(p)); break;
        case 0x1A: mult_matrix(param_3x3(p)); break;
        case 0x1B: {  // MTX_SCALE: in mode 2 only the position matrix
            Mat m = kIdentity;
            for (int i = 0; i < 3; ++i) m[i * 5] = static_cast<int32_t>(p[i]);
            mult_matrix(m, false);
            break;
        }
        case 0x1C: {
            Mat m = kIdentity;
            for (int i = 0; i < 3; ++i) m[12 + i] = static_cast<int32_t>(p[i]);
            mult_matrix(m);
            break;
        }
        case 0x20: geo.color = {static_cast<int>(p[0] & 31), static_cast<int>((p[0] >> 5) & 31), static_cast<int>((p[0] >> 10) & 31)}; break;
        case 0x21: set_normal(p[0]); break;
        case 0x22: set_texcoord(p[0]); break;
        case 0x23:
            geo.vtx = {s16(p[0]), s16(p[0] >> 16), s16(p[1])};
            submit_vertex();
            break;
        case 0x24:  // 10-bit coordinates with 6 fractional bits
            geo.vtx = {sext(p[0], 10) << 6, sext(p[0] >> 10, 10) << 6, sext(p[0] >> 20, 10) << 6};
            submit_vertex();
            break;
        case 0x25: geo.vtx[0] = s16(p[0]); geo.vtx[1] = s16(p[0] >> 16); submit_vertex(); break;
        case 0x26: geo.vtx[0] = s16(p[0]); geo.vtx[2] = s16(p[0] >> 16); submit_vertex(); break;
        case 0x27: geo.vtx[1] = s16(p[0]); geo.vtx[2] = s16(p[0] >> 16); submit_vertex(); break;
        case 0x28:
            for (int i = 0; i < 3; ++i) geo.vtx[i] = s16(static_cast<uint32_t>(geo.vtx[i] + sext(p[0] >> (10 * i), 10)));
            submit_vertex();
            break;
        case 0x29: geo.attr_pending = p[0]; break;
        case 0x2A: geo.texparam = p[0]; break;
        // A replacement model's picture keeps its mark (texture_pack.hpp: host_texture).
        case 0x2B: geo.pltt = (p[0] & 0xFF000000u) == tex3d::kHostTextureMark ? p[0] & 0xFFFFE000u : p[0] & 0x1FFF; break;
        case 0x30:
            for (int c = 0; c < 3; ++c) {
                geo.diffuse[c] = static_cast<int>((p[0] >> (5 * c)) & 31);
                geo.ambient[c] = static_cast<int>((p[0] >> (16 + 5 * c)) & 31);
            }
            if (p[0] & 0x8000) geo.color = geo.diffuse;
            break;
        case 0x31:
            for (int c = 0; c < 3; ++c) {
                geo.specular[c] = static_cast<int>((p[0] >> (5 * c)) & 31);
                geo.emission[c] = static_cast<int>((p[0] >> (16 + 5 * c)) & 31);
            }
            geo.shine_table_on = p[0] & 0x8000;
            break;
        case 0x32: set_light_vector(p[0]); break;
        case 0x33:
            for (int c = 0; c < 3; ++c) geo.light_color[p[0] >> 30][c] = static_cast<int>((p[0] >> (5 * c)) & 31);
            break;
        case 0x34:
            for (int i = 0; i < 32; ++i)
                for (int k = 0; k < 4; ++k) geo.shine_table[i * 4 + k] = static_cast<uint8_t>(p[i] >> (8 * k));
            break;
        case 0x40:
            geo.prim = static_cast<int>(p[0] & 3);
            geo.prim_count = 0;
            geo.strip_odd = false;
            geo.attr = geo.attr_pending;
            break;
        case 0x41: break;
        case 0x50:
            geo.swap_pending = true;
            geo.swap_flags = p[0] & 3;
            break;
        case 0x60: {
            const int x1 = static_cast<int>(p[0] & 0xFF), y1 = static_cast<int>((p[0] >> 8) & 0xFF);
            const int x2 = static_cast<int>((p[0] >> 16) & 0xFF), y2 = static_cast<int>(p[0] >> 24);
            geo.vx = x1;
            geo.vw = x2 - x1 + 1;
            geo.vy = 191 - y2;  // the viewport's Y counts from the bottom
            geo.vh = y2 - y1 + 1;
            break;
        }
        case 0x70: box_test(p); break;
        case 0x71: pos_test(p); break;
        case 0x72: vec_test(p[0]); break;
        default: break;
    }
}

// One FIFO entry: a command with one of its parameters. A command runs when all its parameters are there.
void execute(uint8_t cmd, uint32_t param) {
    if (!(io::reg32(0x304) & 8)) return;  // POWCNT1: geometry engine off
    const int n = param_count(cmd);
    if (n <= 1) {
        geo.gathered = 0;
        ++gpu3d_stats.commands;
        run_command(cmd, &param);
        return;
    }
    if (geo.gathered && geo.gather_cmd != cmd) geo.gathered = 0;  // a command cut short: dropped
    geo.gather_cmd = cmd;
    geo.params[geo.gathered++] = param;
    if (geo.gathered < n) return;
    geo.gathered = 0;
    ++gpu3d_stats.commands;
    run_command(cmd, geo.params.data());
}

void push_entry(uint8_t cmd, uint32_t param) {
    if (geo.swap_pending) geo.queue.emplace_back(cmd, param);  // the engine waits for VBlank
    else execute(cmd, param);
}

uint32_t fifo_level() { return static_cast<uint32_t>(std::min<size_t>(geo.queue.size(), 256)); }

bool irq_condition() {
    switch (geo.irq_mode) {
        case 1: return fifo_level() < 128;
        case 2: return fifo_level() == 0;
        default: return false;
    }
}

// The registers the renderer reads (DISP3DCNT and 0x330-0x3BF) and the VRAM mapping.
std::array<uint32_t, 64> current_render_key() {
    std::array<uint32_t, 64> k{};
    k[0] = io::reg32(0x060);
    k[1] = io::reg32(0x304);
    k[2] = mem.view_generation;
    for (int i = 0; i < 36; ++i) k[3 + i] = io::reg32(0x330 + 4 * static_cast<uint32_t>(i));
    return k;
}

}  // namespace

void gpu3d_reset() {
    geo = Geometry{};
    for (auto& m : geo.pos_stack) m = kIdentity;
    for (auto& m : geo.vec_stack) m = kIdentity;
    render_list = RenderList{};
    std::fill(frame.begin(), frame.end(), 0u);
    render_key = {};
    render_dirty = true;
    gpu3d_stats = Gpu3dStats{};
    hires.wait();
    hires.scale = 0;
    render_input_valid = false;
    render_input.has_wide = false;
    render_input.has_top = false;
    hires.top_scale = 0;
    native_stale = false;
    native_wanted = 0;
    other_works = true;
    std::lock_guard<std::mutex> lock(hires.mutex);
    hires_stats = HiresStats{};
}

void gpu3d_write_fifo(recomp::Cpu&, uint32_t value) {
    if (geo.packed_left == 0) {  // a command word: up to four commands
        geo.packed = value;
        geo.packed_left = 4;
        geo.param_left = 0;
    } else {
        push_entry(static_cast<uint8_t>(geo.packed), value);
        if (--geo.param_left > 0) return;
        geo.packed >>= 8;
        --geo.packed_left;
    }
    // Commands without parameters run at once; the next one with parameters waits for them.
    while (geo.packed_left > 0) {
        const uint8_t c = static_cast<uint8_t>(geo.packed);
        const int n = param_count(c);
        if (n > 0) {
            geo.param_left = n;
            return;
        }
        if (c) push_entry(c, 0);
        geo.packed >>= 8;
        --geo.packed_left;
    }
}

void gpu3d_write_port(recomp::Cpu&, uint8_t command, uint32_t value) { push_entry(command, value); }

void gpu3d_push_material(bool restore) { push_entry(kInternal, restore ? kRestoreMaterial : kSaveMaterial); }

void gpu3d_set_tint(bool on) { push_entry(kInternal, on ? kTintOn : kTintOff); }

int32_t gpu3d_tint_channel(int channel, int32_t value) { return value * kTint[channel] / 256; }

bool gpu3d_read(uint32_t off, uint32_t& value) {
    if (off == 0x600) {
        const uint32_t level = fifo_level();
        value = (geo.box_result ? 2u : 0u) | (static_cast<uint32_t>(geo.pos_sp & 31) << 8) |
                (static_cast<uint32_t>(geo.proj_sp & 1) << 13) | (geo.stack_error ? 0x8000u : 0u) | (level << 16) |
                (level < 128 ? (1u << 25) : 0u) | (level == 0 ? (1u << 26) : 0u) |
                ((geo.swap_pending || !geo.queue.empty()) ? (1u << 27) : 0u) | (geo.irq_mode << 30);
        return true;
    }
    if (off == 0x604) {
        // As the DS counts (raised limits go past what the register holds).
        value = static_cast<uint32_t>(std::min<size_t>(geo.list.size(), 2048)) | (std::min<uint32_t>(geo.vertex_count, 6144) << 16);
        return true;
    }
    if (off >= 0x620 && off < 0x630) {
        value = static_cast<uint32_t>(geo.pos_test[(off - 0x620) / 4]);
        return true;
    }
    if (off == 0x630) {
        value = static_cast<uint16_t>(geo.vec_test[0]) | (static_cast<uint32_t>(static_cast<uint16_t>(geo.vec_test[1])) << 16);
        return true;
    }
    if (off == 0x634) {
        value = static_cast<uint16_t>(geo.vec_test[2]);
        return true;
    }
    if (off >= 0x640 && off < 0x680) {
        update_clip();
        value = static_cast<uint32_t>(geo.clip[(off - 0x640) / 4]);
        return true;
    }
    if (off >= 0x680 && off < 0x6A4) {
        const uint32_t i = (off - 0x680) / 4;
        value = static_cast<uint32_t>(geo.vec[(i / 3) * 4 + i % 3]);
        return true;
    }
    return false;
}

void gpu3d_write_gxstat(recomp::Cpu& cpu, uint32_t value, uint32_t mask) {
    if ((mask & 0x8000) && (value & 0x8000)) {  // acknowledges the stack error; resets the projection stack
        geo.stack_error = false;
        geo.proj_sp = 0;
    }
    if (mask & 0xC0000000u) geo.irq_mode = (value >> 30) & 3;
    gpu3d_check_irq(cpu);
}

void gpu3d_check_irq(recomp::Cpu& cpu) {
    if (irq_condition()) raise_irq(cpu, kIrqGxFifo);
}

namespace {

// The polygons of `from` into `to` in drawing order: the opaque ones, then the translucent ones, each
// sorted by their bottom, then top line (the translucent ones kept in their order if `keep_translucent`),
// equal ones in the order they came. The keys are worked out once and indices sorted: the polygons
// (420 bytes each) are copied once, to their place.
void sort_for_drawing(const std::vector<Polygon3D>& from, std::vector<Polygon3D>& to, bool keep_translucent) {
    static std::vector<uint64_t> opaque, translucent;  // key << 32 | index
    opaque.clear();
    translucent.clear();
    for (size_t i = 0; i < from.size(); ++i) {
        const Polygon3D& p = from[i];
        int top = 255, bottom = -1;
        for (int k = 0; k < p.count; ++k) {
            top = std::min(top, p.v[static_cast<size_t>(k)].y);
            bottom = std::max(bottom, p.v[static_cast<size_t>(k)].y);
        }
        const auto key = static_cast<uint32_t>(((bottom << 8) | (top & 0xFF)) + 0x100);  // never negative
        (p.translucent ? translucent : opaque).push_back((uint64_t{key} << 32) | i);
    }
    std::sort(opaque.begin(), opaque.end());
    if (!keep_translucent) std::sort(translucent.begin(), translucent.end());
    to.clear();
    to.reserve(from.size());
    for (const uint64_t k : opaque) to.push_back(from[static_cast<size_t>(k & 0xFFFFFFFFu)]);
    for (const uint64_t k : translucent) to.push_back(from[static_cast<size_t>(k & 0xFFFFFFFFu)]);
}

}  // namespace

void gpu3d_vblank(recomp::Cpu& cpu) {
    if (native_wanted > 0) --native_wanted;
    if (geo.swap_pending) {
        // Y-sorting: by bottom, then top line; translucent ones keep their order if the swap said so.
        sort_for_drawing(geo.list, render_list.polygons, geo.swap_flags & 1);
        render_list.wbuffer = geo.swap_flags & 2;
        // The wide list in the same order (only if widescreen was on since the last swap).
        render_list.wide.clear();
        render_list.has_wide = geo.wide_complete && wide_on;
        if (render_list.has_wide) sort_for_drawing(geo.wide_list, render_list.wide, geo.swap_flags & 1);
        if (render_list.has_wide) {
            ++gpu3d_stats.wide_lists;
            if (geo.widened) ++gpu3d_stats.widened_lists;
        }
        geo.widened = false;
        geo.wide_list.clear();
        geo.wide_vertex_count = 0;
        geo.wide_complete = wide_on;
        // The top view's list in the same order.
        render_list.has_top = top_on && !geo.top_list.empty();
        render_list.top.clear();
        if (render_list.has_top) {
            sort_for_drawing(geo.top_list, render_list.top, geo.swap_flags & 1);
            ++gpu3d_stats.top_lists;
            gpu3d_stats.top_polygons += geo.top_list.size();
        }
        geo.top_list.clear();
        geo.top_vertex_count = 0;
        gpu3d_stats.polygons = static_cast<uint32_t>(geo.list.size());
        gpu3d_stats.vertices = geo.vertex_count;
        gpu3d_stats.overflow = gpu3d_stats.overflow || geo.overflow;
        ++gpu3d_stats.swaps;
        geo.list.clear();
        geo.vertex_count = 0;
        geo.overflow = false;
        geo.swap_pending = false;
        render_dirty = true;
    }

    // The rendering engine draws the list for the next frame (again each frame, as the hardware does;
    // skipped here when nothing it depends on changed). The high-resolution frame is started after it.
    auto key = current_render_key();
    key[63] = wide_on;
    key[62] = top_on ? static_cast<uint32_t>(top_scale) : 0;
    const int wanted = hires.wanted.load();
    const bool big = wanted > 1 || wide_on;  // a large frame for the window
    const int top = top_on ? top_scale : 0;
    const bool active = big || top > 0;
    if (render_dirty || key != render_key) {
        render_dirty = false;
        render_key = key;
        hires.wait();  // it reads render_input
        render_input_valid = io::reg32(0x304) & 4;
        native_stale = false;
        if (render_input_valid) {
            render3d_input(render_list, render_input);
            // With the graphics card drawing the large frame, the small one waits until it is read.
            if (big && native_wanted == 0 && hires_renderer.load() && other_works.load()) {
                native_stale = true;
                ++gpu3d_stats.native_skipped;
            } else {
                render3d(render_input, 1, frame.data());
            }
            ++gpu3d_stats.frames_rendered;
        } else {
            std::fill(frame.begin(), frame.end(), 0u);
            render_input.has_wide = wide_on;  // a transparent frame of either width
        }
        if (active) {
            hires.start(big ? wanted : 0, wide_on && render_input.has_wide, !render_input_valid, top);
        } else {  // what it has is of an older frame now
            hires.scale = 0;
            hires.top_scale = 0;
        }
    } else if (active) {
        hires.wait();
        const bool wide = wide_on && render_input.has_wide;
        if ((big && (hires.scale != wanted || hires.wide != wide)) || (!big && hires.scale != 0) || hires.top_scale != top)
            hires.start(big ? wanted : 0, wide, !render_input_valid, top);  // turned on or changed
    }

    while (!geo.swap_pending && !geo.queue.empty()) {
        const auto [cmd, param] = geo.queue.front();
        geo.queue.pop_front();
        execute(cmd, param);
    }
    gpu3d_check_irq(cpu);
}

const uint32_t* gpu3d_line(int y) {
    if (native_stale) {  // drawn now, as it would have been at the VBlank
        native_stale = false;
        hires.idle();  // not at the same time as a large frame (the renderer's buffers, the worker threads)
        render3d(render_input, 1, frame.data());
        ++gpu3d_stats.native_late;
    }
    return &frame[static_cast<size_t>(std::clamp(y, 0, 191)) * 256];
}

const uint32_t* gpu3d_line_for_2d(int y) {
    if (native_stale && native_wanted == 0 && !(io::reg32(0x64) & 0x80000000u)) return nullptr;  // capture reads the picture
    return gpu3d_line(y);
}

void gpu3d_want_native(int frames) { native_wanted = std::max(native_wanted, frames); }
bool gpu3d_native_skipped() { return native_stale; }

const RenderList& gpu3d_render_list() { return render_list; }

void gpu3d_set_hires_scale(int scale) { hires.wanted = std::clamp(scale, 1, kMaxRenderScale); }

void gpu3d_set_hires_renderer(HiresRenderer renderer) {
    hires_renderer = renderer;
    hires.idle();  // a frame started before was perhaps given the old one
}

void gpu3d_on_hires_thread(void (*task)()) { hires.call(task); }
void gpu3d_hires_idle() { hires.idle(); }
int gpu3d_hires_scale() { return hires.wanted.load(); }

HiresStats gpu3d_hires_stats() {
    std::lock_guard<std::mutex> lock(hires.mutex);
    return hires_stats;
}

void gpu3d_set_raised_limits(bool raised) {
    max_polygons = raised ? 2048 * 16 : 2048;
    max_vertices = raised ? 6144 * 16 : 6144;
}

void gpu3d_set_wide(bool on) {
    if (on != wide_on) geo.wide_complete = false;  // the list being made now lacks what came before
    wide_on = on;
}
bool gpu3d_wide() { return wide_on; }
bool gpu3d_hires_active() { return hires.wanted.load() > 1 || wide_on; }

const uint32_t* gpu3d_hires_frame(int& scale, int& width) {
    hires.wait();
    scale = gpu3d_hires_active() ? hires.scale : 0;
    width = hires.wide ? kWideWidth : 256;
    return scale ? hires.pixels.data() : nullptr;
}

void gpu3d_set_top_view(bool on, int scale) {
    top_on = on;
    top_scale = std::clamp(scale, 1, kMaxRenderScale);
    geo.clip_dirty = true;
    if (!on) geo.top_list.clear();
}
bool gpu3d_top_view() { return top_on; }

void gpu3d_set_top_matrix(const double (&view_to_top)[16], bool valid) {
    std::copy(std::begin(view_to_top), std::end(view_to_top), top_matrix.begin());
    top_matrix_ok = valid;
    geo.clip_dirty = true;
}

const uint32_t* gpu3d_top_frame(int& scale) {
    hires.wait();
    scale = top_on ? hires.top_scale : 0;
    return scale ? hires.top_pixels.data() : nullptr;
}

}  // namespace ds
