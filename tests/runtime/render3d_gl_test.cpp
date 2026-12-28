// The graphics card's 3D renderer (render3d_gl.cpp) against the processor's (render3d.cpp): the same
// scenes drawn by both, compared pixel by pixel. Needs an OpenGL 3.3 context without a window (EGL; on
// a machine without a graphics card Mesa's llvmpipe). Both renderers differ where render3d_gl.hpp says
// (edges of polygons, quads as two triangles), so each scene allows a small part of differing pixels.
//
//   render3d_gl_test [png_dir]   with png_dir: each scene as PNG (processor | graphics card | difference)

#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <string>
#include <vector>

#include <filesystem>
#include <fstream>

#include "gpu3d.hpp"
#include "model_pack.hpp"
#include "png.hpp"
#include "png_codec.hpp"
#include "render3d_gl.hpp"
#include "render3d_tex.hpp"
#include "texture_pack.hpp"

using namespace ds;

namespace {

void* load(const char* name) { return reinterpret_cast<void*>(eglGetProcAddress(name)); }

bool make_context() {
    auto get_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(eglGetProcAddress("eglGetPlatformDisplayEXT"));
    EGLDisplay d = get_display ? get_display(EGL_PLATFORM_SURFACELESS_MESA, EGL_DEFAULT_DISPLAY, nullptr)
                               : eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major = 0, minor = 0;
    if (d == EGL_NO_DISPLAY || !eglInitialize(d, &major, &minor)) return false;
    eglBindAPI(EGL_OPENGL_API);
    const EGLint attrs[] = {EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 3, EGL_CONTEXT_OPENGL_PROFILE_MASK,
                            EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE};
    EGLContext c = eglCreateContext(d, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, attrs);
    return c != EGL_NO_CONTEXT && eglMakeCurrent(d, EGL_NO_SURFACE, EGL_NO_SURFACE, c);
}

struct Scene {
    std::string name;
    RenderInput in;
    double allowed = 0.02;  // part of pixels that may differ
};

RenderInput base_input(unsigned seed) {
    std::mt19937 rng(seed);
    RenderInput in;
    in.texture.resize(512 * 1024);
    in.palette.resize(96 * 1024);
    for (auto& b : in.texture) b = static_cast<uint8_t>(rng());
    for (auto& b : in.palette) b = static_cast<uint8_t>(rng());
    in.disp3dcnt = 1 | 8;  // textures, blending
    in.clear_color = 0;     // transparent black, ID 0
    in.clear_depth = 0x7FFF;
    in.alpha_ref = 0;
    for (size_t i = 0; i < 32; ++i) in.toon[i] = static_cast<uint16_t>((i * 0x421u) & 0x7FFF);
    for (size_t i = 0; i < 8; ++i) in.edge_colors[i] = static_cast<uint16_t>(0x7C00 >> i);
    for (size_t i = 0; i < 32; ++i) in.fog_table[i] = static_cast<uint8_t>(i * 4);
    return in;
}

Vertex3D vtx(double x, double y, int z, int w, int r, int g, int b, int s, int t) {
    Vertex3D v;
    v.xf = static_cast<int32_t>(std::lround(x * 256));
    v.yf = static_cast<int32_t>(std::lround(y * 256));
    v.x = v.xf >> 8;
    v.y = v.yf >> 8;
    v.z = z;
    v.w = w;
    v.r = r;
    v.g = g;
    v.b = b;
    v.s = s;
    v.t = t;
    return v;
}

uint32_t attr_of(int alpha, int id, int mode = 0, bool fog = false, bool depth_write = false, bool equal = false) {
    return (static_cast<uint32_t>(mode) << 4) | (static_cast<uint32_t>(alpha) << 16) | (static_cast<uint32_t>(id) << 24) |
           (fog ? 0x8000u : 0u) | (depth_write ? 0x800u : 0u) | (equal ? 0x4000u : 0u) | 0xC0u;  // both sides
}

uint32_t texparam_of(int format, int addr8, int wlog, int hlog, bool rep = true, bool flip = false, bool color0 = false) {
    return (static_cast<uint32_t>(addr8) & 0xFFFF) | (rep ? 0x30000u : 0u) | (flip ? 0xC0000u : 0u) |
           (static_cast<uint32_t>(wlog) << 20) | (static_cast<uint32_t>(hlog) << 23) | (static_cast<uint32_t>(format) << 26) |
           (color0 ? (1u << 29) : 0u);
}

// A rectangle (x0, y0)-(x1, y1) with a color per corner and texture coordinates over `texels` texels.
Polygon3D rect(double x0, double y0, double x1, double y1, int z, uint32_t attr, uint32_t tp = 0, int texels = 64,
               int w = 0x1000, std::array<int, 3> c0 = {511, 511, 511}, std::array<int, 3> c1 = {511, 511, 511}) {
    Polygon3D p;
    p.count = 4;
    const int st = texels * 16;
    p.v[0] = vtx(x0, y0, z, w, c0[0], c0[1], c0[2], 0, 0);
    p.v[1] = vtx(x1, y0, z, w, c1[0], c1[1], c1[2], st, 0);
    p.v[2] = vtx(x1, y1, z, w, c1[0], c1[1], c1[2], st, st);
    p.v[3] = vtx(x0, y1, z, w, c0[0], c0[1], c0[2], 0, st);
    p.attr = attr;
    p.texparam = tp;
    p.pltt = 0x10;
    p.translucent = ((attr >> 16) & 31) != 31;
    return p;
}

Polygon3D tri(std::array<Vertex3D, 3> v, uint32_t attr, uint32_t tp = 0) {
    Polygon3D p;
    p.count = 3;
    for (size_t i = 0; i < 3; ++i) p.v[i] = v[i];
    p.attr = attr;
    p.texparam = tp;
    p.pltt = 0x20;
    p.translucent = ((attr >> 16) & 31) != 31;
    return p;
}

void finish_scene(RenderInput& in) {
    // The wide list: the same polygons shifted into the middle, as render3d_input does.
    in.has_wide = true;
    in.wide = in.polygons;
    for (Polygon3D& p : in.wide)
        for (int i = 0; i < p.count; ++i) {
            p.v[static_cast<size_t>(i)].x += kWideMargin;
            p.v[static_cast<size_t>(i)].xf += kWideMargin * 256;
        }
}

std::vector<Scene> scenes() {
    std::vector<Scene> out;
    auto add = [&](const std::string& name, RenderInput in, double allowed = 0.02) {
        finish_scene(in);
        out.push_back({name, std::move(in), allowed});
    };
    {  // opaque rectangles with gradients, overlapping in depth
        RenderInput in = base_input(1);
        in.clear_color = 0x001F0000u | 0x4210;  // gray, alpha 31
        in.polygons.push_back(rect(10, 10, 200, 150, 0x800000, attr_of(31, 1), 0, 64, 0x1000, {511, 0, 0}, {0, 0, 511}));
        in.polygons.push_back(rect(60, 40, 250, 180, 0x400000, attr_of(31, 2), 0, 64, 0x1000, {0, 511, 0}, {511, 511, 0}));
        in.polygons.push_back(rect(0, 100, 120, 191, 0x200000, attr_of(31, 3)));
        add("opaque", in);
    }
    for (int format = 1; format <= 7; ++format) {  // each texture format, modulation and decal, repeat and flip
        RenderInput in = base_input(10 + static_cast<unsigned>(format));
        in.polygons.push_back(rect(5, 5, 125, 90, 0x300000, attr_of(31, 1, 0), texparam_of(format, 0x100, 3, 3, true, false, true), 100));
        in.polygons.push_back(rect(130, 5, 250, 90, 0x300000, attr_of(31, 2, 1), texparam_of(format, 0x900, 2, 4, true, true), 70, 0x1000,
                                   {300, 100, 511}, {511, 300, 0}));
        in.polygons.push_back(rect(5, 100, 125, 185, 0x300000, attr_of(31, 3, 0), texparam_of(format, 0x2000, 4, 2, false), 40));
        in.polygons.push_back(rect(130, 100, 250, 185, 0x300000, attr_of(20, 4, 0), texparam_of(format, 0x3000, 3, 3), 30));
        add("texture format " + std::to_string(format), in);
    }
    {  // translucency: the same ID is not blended twice, different IDs are; over empty pixels not blended
        RenderInput in = base_input(30);
        in.polygons.push_back(rect(0, 0, 256, 120, 0x700000, attr_of(31, 1), 0, 64, 0x1000, {0, 200, 400}, {400, 200, 0}));
        in.polygons.push_back(rect(20, 20, 160, 170, 0x500000, attr_of(16, 5), 0, 64, 0x1000, {511, 0, 0}, {511, 0, 0}));
        in.polygons.push_back(rect(90, 50, 230, 190, 0x400000, attr_of(16, 5), 0, 64, 0x1000, {0, 511, 0}, {0, 511, 0}));
        in.polygons.push_back(rect(60, 80, 200, 140, 0x300000, attr_of(10, 7, 0, false, true), 0, 64, 0x1000, {0, 0, 511}, {0, 0, 511}));
        in.polygons.push_back(rect(100, 0, 140, 191, 0x600000, attr_of(25, 8), 0, 64, 0x1000, {511, 511, 511}, {511, 511, 511}));
        add("translucent", in);
    }
    {  // translucency without blending (DISP3DCNT bit 3 off)
        RenderInput in = base_input(31);
        in.disp3dcnt = 1;
        in.polygons.push_back(rect(0, 0, 256, 120, 0x700000, attr_of(31, 1)));
        in.polygons.push_back(rect(20, 20, 160, 170, 0x500000, attr_of(16, 5), 0, 64, 0x1000, {511, 0, 0}, {511, 0, 0}));
        in.polygons.push_back(rect(90, 50, 230, 190, 0x400000, attr_of(16, 6), 0, 64, 0x1000, {0, 511, 0}, {0, 511, 0}));
        add("translucent, no blending", in);
    }
    {  // shadow volume: mask (back faces), then the shadow polygon, on the ground but not on its own object
        RenderInput in = base_input(40);
        in.clear_color = 0x001F0000u;
        in.polygons.push_back(rect(0, 60, 256, 192, 0x500000, attr_of(31, 1), 0, 64, 0x1000, {400, 400, 300}, {300, 400, 400}));
        in.polygons.push_back(rect(100, 30, 160, 150, 0x300000, attr_of(31, 9), 0, 64, 0x1000, {511, 0, 0}, {511, 100, 0}));
        in.polygons.push_back(rect(70, 90, 190, 170, 0x600000, attr_of(20, 0, 3)));  // mask: behind the ground there
        in.polygons.push_back(rect(70, 90, 190, 170, 0x200000, attr_of(20, 9, 3), 0, 64, 0x1000, {0, 0, 0}, {0, 0, 0}));
        in.polygons.push_back(rect(150, 20, 240, 80, 0x600000, attr_of(20, 0, 3)));  // a second volume
        in.polygons.push_back(rect(150, 20, 240, 80, 0x100000, attr_of(14, 10, 3), 0, 64, 0x1000, {0, 0, 300}, {0, 0, 300}));
        add("shadows", in);
    }
    {  // fog and edge marking
        RenderInput in = base_input(50);
        in.disp3dcnt = 1 | 8 | 0x20 | 0x80 | (5u << 8);
        in.clear_color = 0x3F1F0000u | 0x1084;
        in.fog_color = 0x001F0000u | 0x7FFF;
        in.fog_offset = 0x2000;
        for (int i = 0; i < 6; ++i)
            in.polygons.push_back(rect(10 + i * 35, 10 + i * 25, 90 + i * 35, 100 + i * 15, 0x500000 + i * 0x200000,
                                       attr_of(31, 8 * i + 1, 0, i % 2 == 0), 0, 64, 0x1000, {511, 200, 100}, {100, 200, 511}));
        in.polygons.push_back(rect(40, 120, 200, 180, 0x300000, attr_of(18, 30, 0, true), 0, 64, 0x1000, {0, 511, 0}, {0, 511, 0}));
        add("fog and edges", in);
    }
    {  // fog alpha only, another shift
        RenderInput in = base_input(51);
        in.disp3dcnt = 1 | 8 | 0x80 | 0x40 | (2u << 8);
        in.clear_color = 0x001F8000u;
        in.fog_color = 0x00100000u;
        in.fog_offset = 0x6000;
        for (int i = 0; i < 4; ++i)
            in.polygons.push_back(rect(i * 60, 20, i * 60 + 70, 170, 0x300000 + i * 0x300000, attr_of(31, i + 1, 0, true)));
        add("fog alpha only", in);
    }
    {  // rear-plane bitmap with offsets
        RenderInput in = base_input(60);
        in.disp3dcnt = 1 | 8 | 0x4000;
        in.clear_color = 0x021F0000u;
        in.clear_offset = 0x1234;
        in.polygons.push_back(rect(60, 40, 200, 150, 0x400000, attr_of(31, 4), 0, 64, 0x1000, {511, 511, 0}, {0, 511, 511}));
        in.polygons.push_back(rect(30, 60, 140, 180, 0x400000, attr_of(12, 6), 0, 64, 0x1000, {511, 0, 511}, {511, 0, 511}));
        add("rear bitmap", in);
    }
    {  // W-buffer and perspective: a floor going into the distance
        RenderInput in = base_input(70);
        in.wbuffer = true;
        // A plane seen in perspective: three times as far at the top (W 3x, width and height to the horizon 1/3).
        Polygon3D floor;
        floor.count = 4;
        floor.v[0] = vtx(0.5, 191, 0x100000, 0x1000, 511, 511, 511, 0, 16 * 128);
        floor.v[1] = vtx(255.5, 191, 0x100000, 0x1000, 511, 511, 511, 16 * 128, 16 * 128);
        floor.v[2] = vtx(170.5, 60, 0xF00000, 0x3000, 100, 100, 100, 16 * 128, 0);
        floor.v[3] = vtx(85.5, 60, 0xF00000, 0x3000, 100, 100, 100, 0, 0);
        floor.attr = attr_of(31, 1);
        floor.texparam = texparam_of(3, 0x400, 4, 4);
        floor.pltt = 0x30;
        in.polygons.push_back(floor);
        in.polygons.push_back(tri({vtx(100, 20, 0, 0x1000, 511, 0, 0, 0, 0), vtx(160, 150, 0, 0x6000, 0, 511, 0, 0, 0),
                                   vtx(60, 170, 0, 0x2000, 0, 0, 511, 0, 0)},
                                  attr_of(31, 2)));
        add("w-buffer perspective", in, 0.03);
    }
    {  // toon and highlight
        for (int highlight = 0; highlight < 2; ++highlight) {
            RenderInput in = base_input(80);
            in.disp3dcnt = 1 | 8 | (highlight ? 2u : 0u);
            in.polygons.push_back(rect(10, 10, 246, 90, 0x300000, attr_of(31, 1, 2), 0, 64, 0x1000, {0, 0, 0}, {511, 300, 100}));
            in.polygons.push_back(rect(10, 100, 246, 180, 0x300000, attr_of(31, 2, 2), texparam_of(4, 0x800, 3, 3), 50, 0x1000, {511, 511, 511},
                                       {200, 100, 0}));
            add(highlight ? "highlight" : "toon", in);
        }
    }
    {  // alpha test, depth "equal" (a decal only where the surface below is)
        RenderInput in = base_input(90);
        in.disp3dcnt = 1 | 8 | 4;
        in.alpha_ref = 12;
        in.polygons.push_back(rect(0, 0, 256, 192, 0x600000, attr_of(31, 1), texparam_of(6, 0x1800, 3, 3), 32));
        in.polygons.push_back(rect(20, 120, 120, 180, 0x500000, attr_of(31, 5)));
        in.polygons.push_back(rect(140, 30, 230, 120, 0x600000, attr_of(31, 3, 1, false, false, true), texparam_of(7, 0x4000, 3, 3), 16));
        in.polygons.push_back(rect(10, 110, 100, 170, 0x500100, attr_of(31, 6, 0, false, false, true), 0, 64, 0x1000, {511, 0, 0}, {511, 0, 0}));
        add("alpha test, depth equal", in);
    }
    {  // wireframe and lines: the processor draws one pixel per row of a line, the graphics card a connected
       // line (the hardware too), so only their place is compared loosely
        RenderInput in = base_input(91);
        in.clear_color = 0x001F0000u;
        in.polygons.push_back(rect(30, 30, 120, 120, 0x300000, attr_of(0, 2), 0, 64, 0x1000, {511, 511, 0}, {511, 511, 0}));
        in.polygons.push_back(tri({vtx(150, 20, 0x300000, 0x1000, 0, 511, 511, 0, 0), vtx(240, 60, 0x300000, 0x1000, 0, 511, 511, 0, 0),
                                   vtx(170, 120, 0x300000, 0x1000, 0, 511, 511, 0, 0)},
                                  attr_of(0, 3)));
        Polygon3D line;
        line.count = 3;
        line.v[0] = vtx(10, 180, 0x100000, 0x1000, 511, 0, 0, 0, 0);
        line.v[1] = vtx(240, 140, 0x100000, 0x1000, 0, 511, 0, 0, 0);
        line.v[2] = line.v[1];
        line.attr = attr_of(31, 4);
        in.polygons.push_back(line);
        add("wireframe and lines", in, 0.03);
    }
    for (unsigned k = 0; k < 6; ++k) {  // random scenes with everything
        std::mt19937 rng(1000 + k);
        auto U = [&](double a, double b) { return std::uniform_real_distribution<double>(a, b)(rng); };
        auto I = [&](int a, int b) { return std::uniform_int_distribution<int>(a, b)(rng); };
        RenderInput in = base_input(2000 + k);
        in.disp3dcnt = static_cast<uint32_t>(I(0, 0xFFFF)) & ~0x4010u;
        in.disp3dcnt |= 1;
        in.wbuffer = I(0, 1);
        in.alpha_ref = static_cast<uint16_t>(I(0, 31));
        in.clear_color = static_cast<uint32_t>(I(0, 0x7FFFFFFF));
        in.clear_depth = static_cast<uint16_t>(I(0, 0x7FFF));
        in.fog_color = static_cast<uint32_t>(I(0, 0x7FFFFFFF));
        in.fog_offset = static_cast<uint16_t>(I(0, 0x7FFF));
        for (auto& f : in.fog_table) f = static_cast<uint8_t>(I(0, 127));
        std::sort(in.fog_table.begin(), in.fog_table.end());
        const int n = I(100, 600);
        for (int i = 0; i < n; ++i) {
            Polygon3D p;
            p.count = I(0, 9) == 0 ? I(5, 8) : I(3, 4);
            const double cx = U(-20, 280), cy = U(-20, 210), rad = I(0, 4) == 0 ? U(30, 100) : U(4, 25), a0 = U(0, 6.283);
            // A plane in space: Z and 1/W linear on the screen, the other attributes linear once divided by W.
            const double iw0 = U(1.0 / 0x8000, 1.0 / 0x400), z0 = U(0x100000, 0xE00000);
            const double iwx = U(-0.3, 0.3) * iw0 / 100, iwy = U(-0.3, 0.3) * iw0 / 100, zx = U(-3000, 3000), zy = U(-3000, 3000);
            double c0[5], cdx[5], cdy[5];
            for (int k2 = 0; k2 < 5; ++k2) {  // colors stay within 0-511 (clamped they would not be linear)
                c0[k2] = (k2 < 3 ? U(170, 340) : U(-2000, 2000)) * iw0;
                cdx[k2] = (k2 < 3 ? U(-0.6, 0.6) : U(-6, 6)) * iw0;
                cdy[k2] = (k2 < 3 ? U(-0.6, 0.6) : U(-6, 6)) * iw0;
            }
            for (int j = 0; j < p.count; ++j) {
                const double a = a0 + j * 6.283 / p.count;
                const double x = cx + rad * std::cos(a), y = cy + rad * std::sin(a), dx = x - cx, dy = y - cy;
                const double iw = iw0 + iwx * dx + iwy * dy;
                double at[5];
                for (int k2 = 0; k2 < 5; ++k2) at[k2] = (c0[k2] + cdx[k2] * dx + cdy[k2] * dy) / iw;
                p.v[static_cast<size_t>(j)] = vtx(x, y, static_cast<int>(std::clamp(z0 + zx * dx + zy * dy, 0.0, 16777215.0)),
                                                  static_cast<int>(std::clamp(1.0 / iw, 1.0, 16777215.0)),
                                                  static_cast<int>(std::clamp(at[0], 0.0, 511.0)), static_cast<int>(std::clamp(at[1], 0.0, 511.0)),
                                                  static_cast<int>(std::clamp(at[2], 0.0, 511.0)), static_cast<int>(at[3]), static_cast<int>(at[4]));
            }
            uint32_t attr = static_cast<uint32_t>(I(0, 0x3FFFFFFF)) & ~0x3Fu;
            if (I(0, 3) != 0) attr = (attr & ~(31u << 16)) | (31u << 16);
            if (I(0, 6) != 0) attr &= ~0x30u;
            if (((attr >> 16) & 31) == 0) attr |= 1u << 16;  // wireframe in the scenes above
            p.attr = attr;
            p.texparam = static_cast<uint32_t>(I(0, 0x3FFFFFFF)) & ~(0x3Fu << 20);
            p.texparam |= static_cast<uint32_t>(I(0, 4)) << 20 | static_cast<uint32_t>(I(0, 4)) << 23;  // up to 128 texels
            p.pltt = static_cast<uint32_t>(I(0, 0x17FF));
            p.translucent = ((attr >> 16) & 31) != 31;
            in.polygons.push_back(p);
        }
        // Opaque ones first, as the geometry engine hands them over.
        std::stable_partition(in.polygons.begin(), in.polygons.end(), [](const Polygon3D& p) {
            const uint32_t a = (p.attr >> 16) & 31, f = (p.texparam >> 26) & 7;
            return a == 31 && f != 1 && f != 6;
        });
        add("random " + std::to_string(k), in, 0.08);
    }
    return out;
}

struct Diff {
    long pixels = 0, differ = 0;
};

Diff compare(const std::vector<uint32_t>& a, const std::vector<uint32_t>& b) {
    Diff d;
    d.pixels = static_cast<long>(a.size());
    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i] == b[i]) continue;
        bool off = (a[i] == 0) != (b[i] == 0);
        for (int s = 0; s < 32 && !off; s += 8) {
            const int x = static_cast<int>((a[i] >> s) & 255), y = static_cast<int>((b[i] >> s) & 255);
            off = std::abs(x - y) > 1;  // one step of rounding is the same picture
        }
        d.differ += off;
    }
    return d;
}

uint32_t view(uint32_t c) {  // render3d's format as a picture (alpha shown over a checkerboard elsewhere)
    const uint32_t r = (c & 63) * 255 / 63, g = ((c >> 8) & 63) * 255 / 63, b = ((c >> 16) & 63) * 255 / 63;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

}  // namespace

int main(int argc, char** argv) {
    const std::string png_dir = argc > 1 ? argv[1] : "";
    if (!make_context()) {
        std::printf("render3d_gl_test: no OpenGL 3.3 context (EGL), skipped\n");
        return 0;
    }
    std::string error;
    if (!gl3d_init(load, error)) {
        std::printf("render3d_gl_test: the renderer does not start: %s\n", error.c_str());
        return 1;
    }
    std::printf("graphics card: %s\n", gl3d_description().c_str());
    int failed = 0, run = 0;
    for (const Scene& sc : scenes()) {
        for (int scale : {1, 2, 3}) {
            for (int wide = 0; wide < 2; ++wide) {
                if (wide && scale != 2) continue;
                const int w = (wide ? kWideWidth : 256) * scale, h = 192 * scale;
                std::vector<uint32_t> cpu(static_cast<size_t>(w) * h), gpu(cpu.size(), 0xDEADBEEFu);
                render3d(sc.in, scale, cpu.data(), wide != 0);
                if (!gl3d_render(sc.in, scale, gpu.data(), wide != 0)) {
                    std::printf("FAIL %s x%d: OpenGL error\n", sc.name.c_str(), scale);
                    return 1;
                }
                // Twice: the second with the textures from the atlas.
                std::vector<uint32_t> again(cpu.size());
                gl3d_render(sc.in, scale, again.data(), wide != 0);
                const Diff d = compare(cpu, gpu), d2 = compare(gpu, again);
                const double part = static_cast<double>(d.differ) / static_cast<double>(d.pixels);
                const bool ok = part <= sc.allowed && d2.differ == 0;
                ++run;
                if (!ok) ++failed;
                std::printf("%s %-28s x%d%s: %6.3f%% of pixels differ (allowed %.1f%%)%s\n", ok ? "ok  " : "FAIL", sc.name.c_str(), scale,
                            wide ? " wide" : "     ", part * 100, sc.allowed * 100, d2.differ ? ", second frame differs" : "");
                if (!png_dir.empty() && scale == 2 && !wide) {
                    std::vector<uint32_t> pic(static_cast<size_t>(w) * 3 * h);
                    for (int y = 0; y < h; ++y)
                        for (int x = 0; x < w; ++x) {
                            const size_t i = static_cast<size_t>(y) * w + x;
                            const size_t o = static_cast<size_t>(y) * w * 3 + x;
                            pic[o] = view(cpu[i]);
                            pic[o + w] = view(gpu[i]);
                            Diff one = compare({cpu[i]}, {gpu[i]});
                            pic[o + 2 * w] = one.differ ? 0xFFFF0000u : (cpu[i] ? 0xFF303030u : 0xFF000000u);
                        }
                    std::string file = sc.name;
                    for (char& ch : file)
                        if (!std::isalnum(static_cast<unsigned char>(ch))) ch = '_';
                    write_png(png_dir + "/" + file + ".png", pic.data(), w * 3, h);
                }
            }
        }
    }
    // Replacement textures (texture_pack.hpp), 4 times as large, some textures with them, drawn the same by
    // both and unlike the textures without them.
    {
        namespace fs = std::filesystem;
        const fs::path dir = fs::temp_directory_path() / "sm64ds_gl_texpack";
        fs::remove_all(dir);
        fs::create_directories(dir);
        RenderInput in = base_input(21);
        in.clear_color = 0x001F0000u;
        const uint32_t tps[3] = {texparam_of(3, 0x100, 3, 3, true, false, true), texparam_of(4, 0x900, 2, 4, true, true),
                                 texparam_of(7, 0x2000, 4, 2, false)};
        // Magnified, as replacements mostly are (each texel of the picture a few pixels large): where both
        // renderers sample the same texel; minified, they differ by rounding where texels change.
        in.polygons.push_back(rect(5, 5, 125, 90, 0x300000, attr_of(31, 1, 0), tps[0], 8));
        in.polygons.push_back(rect(130, 5, 250, 90, 0x300000, attr_of(31, 2, 1), tps[1], 24));
        in.polygons.push_back(rect(5, 100, 125, 185, 0x300000, attr_of(31, 3, 1), tps[2], 40));
        finish_scene(in);
        for (int k = 0; k < 2; ++k) {  // the first two get pictures: a pattern with transparent dots
            const tex3d::Texture t = tex3d::Texture::of(in.texture, in.palette, tps[k], 0x10);
            const int w = t.w * 4, h = t.h * 4;
            std::vector<uint32_t> px(static_cast<size_t>(w) * h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    px[static_cast<size_t>(y) * w + x] = (x % 7 == 3 && y % 5 == 2) ? 0u : 0xFF000000u | static_cast<uint32_t>((x * 8) << 16 | (y * 4) << 8 | (k * 120));
            char name[64];
            std::snprintf(name, sizeof name, "bild%d__%016llx.png", k, static_cast<unsigned long long>(tex3d::identity(t)));
            const std::vector<uint8_t> png = image::encode_png(px.data(), w, h);
            std::ofstream(dir / name, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        }
        std::vector<uint32_t> plain(256 * 2 * 192 * 2);
        render3d(in, 2, plain.data());
        tex3d::texture_pack_open(dir, {});
        for (int scale : {1, 2, 3}) {
            const int w = 256 * scale, h = 192 * scale;
            std::vector<uint32_t> cpu(static_cast<size_t>(w) * h), gpu(cpu.size(), 0xDEADBEEFu);
            render3d(in, scale, cpu.data());
            if (!gl3d_render(in, scale, gpu.data(), false)) {
                std::printf("FAIL replacement textures x%d: OpenGL error\n", scale);
                return 1;
            }
            const Diff d = compare(cpu, gpu);
            const double part = static_cast<double>(d.differ) / static_cast<double>(d.pixels);
            // Where they differ, the graphics card has a neighbor's texel (it changes texels up to a pixel
            // later, as with the textures themselves); a wrong texel anywhere else would be a fault.
            long elsewhere = 0;
            for (int y = 1; y + 1 < h; ++y)
                for (int x = 1; x + 1 < w; ++x) {
                    const size_t i = static_cast<size_t>(y) * w + x;
                    if (compare({cpu[i]}, {gpu[i]}).differ == 0) continue;
                    bool near = false;
                    for (const size_t j : {i - 1, i + 1, i - static_cast<size_t>(w), i + static_cast<size_t>(w)})
                        near |= compare({cpu[j]}, {gpu[i]}).differ == 0;
                    elsewhere += !near;
                }
            bool changed = true;
            if (scale == 2) changed = compare(plain, cpu).differ > static_cast<long>(cpu.size() / 10);
            const bool ok = part <= 0.02 && changed && elsewhere * 1000 <= d.pixels;
            ++run;
            if (!ok) ++failed;
            std::printf("%s %-28s x%d     : %6.3f%% of pixels differ (allowed 2.0%%), %ld not by a neighbor's texel%s\n", ok ? "ok  " : "FAIL",
                        "replacement textures", scale, part * 100, elsewhere, changed ? "" : ", but the pictures are not drawn");
        }
        tex3d::texture_pack_close();
        fs::remove_all(dir);
    }
    // Pictures of replacement models (host_texture, marked PLTT_BASE): 32 x 16, left red, right green, with
    // transparent dots; repeated, drawn the same by both, in their colors; and gray once they are gone.
    {
        RenderInput in = base_input(22);
        in.clear_color = 0x001F0000u;
        const uint32_t tp = texparam_of(7, 0, 2, 1, true);
        Polygon3D a = rect(10, 10, 120, 180, 0x300000, attr_of(31, 1, 0), tp, 64), b = rect(130, 40, 250, 150, 0x300000, attr_of(31, 2, 0), tp, 24);
        a.pltt = tex3d::kHostTextureMark;
        b.pltt = tex3d::kHostTextureMark | (1u << 13);
        in.polygons = {a, b};
        finish_scene(in);
        std::vector<std::shared_ptr<const tex3d::Replacement>> pics;
        for (int k = 0; k < 2; ++k) {
            const int w = 32 * (k + 1), h = 16 * (k + 1);  // the second at twice the size
            std::vector<uint32_t> px(static_cast<size_t>(w) * h);
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    px[static_cast<size_t>(y) * w + x] = (x % 6 == 2 && y % 6 == 3) ? 0u : (x < w / 2 ? 0xFFFF0000u : 0xFF00FF00u);
            std::string err;
            pics.push_back(model_pack_picture(ModelPackPicture{32, 16, image::encode_png(px.data(), w, h)}, err));
            if (!pics.back()) std::printf("FAIL host pictures: %s\n", err.c_str());
        }
        tex3d::host_textures_set(pics);
        for (int round = 0; round < 2; ++round) {
            if (round == 1) tex3d::host_textures_set({});
            for (int scale : {1, 2}) {
                const int w = 256 * scale, h = 192 * scale;
                std::vector<uint32_t> cpu(static_cast<size_t>(w) * h), gpu(cpu.size(), 0xDEADBEEFu);
                render3d(in, scale, cpu.data());
                if (!gl3d_render(in, scale, gpu.data(), false)) {
                    std::printf("FAIL host pictures x%d: OpenGL error\n", scale);
                    return 1;
                }
                const Diff d = compare(cpu, gpu);
                const double part = static_cast<double>(d.differ) / static_cast<double>(d.pixels);
                // Red at the left of the first rectangle, green further right; gray without the pictures.
                const uint32_t left = cpu[static_cast<size_t>(100 * scale) * w + 14 * scale], right = cpu[static_cast<size_t>(100 * scale) * w + 50 * scale];
                const auto r6 = [](uint32_t c) { return c & 63; };
                const auto g6 = [](uint32_t c) { return (c >> 8) & 63; };
                const bool colors = round == 0 ? (r6(left) > 50 && g6(left) < 8 && g6(right) > 50 && r6(right) < 8)
                                               : (r6(left) == g6(left) && r6(left) > 5 && r6(left) < 58);
                const bool ok = part <= 0.02 && colors;
                ++run;
                if (!ok) ++failed;
                std::printf("%s %-28s x%d     : %6.3f%% of pixels differ (allowed 2.0%%)%s\n", ok ? "ok  " : "FAIL",
                            round == 0 ? "model pictures" : "model pictures gone", scale, part * 100, colors ? "" : ", wrong colors");
            }
        }
    }

    const Gl3dStats st = gl3d_stats();
    std::printf("render3d_gl tests: %d run, %d failed (%llu frames, %llu draw calls, %llu texture uploads, %llu atlas resets)\n", run, failed,
                static_cast<unsigned long long>(st.frames), static_cast<unsigned long long>(st.draws),
                static_cast<unsigned long long>(st.texture_uploads), static_cast<unsigned long long>(st.atlas_resets));
    return failed ? 1 : 0;
}
