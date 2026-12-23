// The rendering engine of the DS (GBATEK "DS 3D Rendering", "DS 3D Texture Formats", "DS 3D Texture
// Attributes", "DS 3D Polygon Attributes", "DS 3D Toon, Edge, Fog, Alpha-Blending, Anti-Aliasing",
// "DS 3D Rear-Plane"): draws the polygon list of the last SWAP_BUFFERS into a 256x192 frame, or into
// one `scale` times as large for the window (vertex positions have 1/256 pixel; everything else is the
// same, textures are sampled at each pixel's center, so they get sharper rather than blockier).
//
// Bands of lines are drawn at the same time by the worker threads: every pixel still sees the polygons
// in the list's order, so the result does not depend on the number of threads.
//
// Polygons are filled where a pixel's center lies inside (rows and columns half-open), at least one pixel
// per row as the hardware does for thin polygons. Attributes are interpolated perspective-correctly, Z
// linearly in screen space. Depth test, translucency with polygon IDs, shadow volumes, alpha test and
// blending, toon/highlight shading, edge marking, fog and the rear plane (color or bitmap) follow GBATEK.
// Not emulated: anti-aliasing (edges stay hard), the exact edge rules of the hardware rasterizer, and the
// per-line limits of the hardware (polygons per line, 48-line buffer).

#include <algorithm>
#include <array>
#include <cmath>

#include "gpu3d.hpp"
#include "io.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "workers.hpp"

namespace ds {

namespace {

constexpr int kW = 256, kH = 192;
constexpr uint8_t kNoId = 0xFF;
enum PixelFlag : uint8_t { kFog = 1, kEdge = 2, kStencil = 4 };

// The buffers of one frame size.
struct Buffers {
    int w = 0, h = 0, scale = 0, offset = 0;  // offset: where the DS's screen starts (wide frame), in pixels
    std::vector<uint32_t> color;  // bits 0-5 red, 8-13 green, 16-21 blue, 24-28 alpha
    std::vector<uint32_t> depth;
    std::vector<uint8_t> opaque_id;  // polygon ID of the opaque pixel (or of the rear plane)
    std::vector<uint8_t> trans_id;   // polygon ID of the translucent pixel on top, kNoId if none
    std::vector<uint8_t> flags;

    void resize(int s, bool wide) {
        offset = (wide ? kWideMargin : 0) * s;
        if (scale == s && w == (wide ? kWideWidth : kW) * s) return;
        scale = s;
        w = (wide ? kWideWidth : kW) * s;
        h = kH * s;
        const size_t n = static_cast<size_t>(w) * h;
        color.assign(n, 0);
        depth.assign(n, 0);
        opaque_id.assign(n, 0);
        trans_id.assign(n, 0);
        flags.assign(n, 0);
    }
};

// A VRAM view taken by render3d_input, read as the hardware reads it (ViewReader's wrapping).
struct Flat {
    const uint8_t* data = nullptr;
    uint32_t size = 1, mask = 0;

    Flat() = default;
    explicit Flat(const std::vector<uint8_t>& v) : data(v.data()), size(static_cast<uint32_t>(v.size())) {
        mask = (size & (size - 1)) ? 0 : size - 1;
    }
    uint32_t wrap(uint32_t off) const { return mask ? off & mask : off % size; }
    uint8_t read8(uint32_t off) const { return data[wrap(off)]; }
    uint16_t read16(uint32_t off) const {
        off = wrap(off) & ~1u;
        return static_cast<uint16_t>(data[off] | (data[off + 1] << 8));
    }
    uint32_t read32(uint32_t off) const { return read16(off & ~3u) | (static_cast<uint32_t>(read16((off & ~3u) + 2)) << 16); }
};

uint32_t expand6(uint32_t c5) { return c5 ? c5 * 2 + 1 : 0; }

uint32_t rgb6(uint16_t c) { return expand6(c & 31) | (expand6((c >> 5) & 31) << 8) | (expand6((c >> 10) & 31) << 16); }

uint32_t expand_depth(uint32_t d15) { return d15 * 0x200 + ((d15 + 1) / 0x8000) * 0x1FF; }

uint16_t mix5(uint16_t a, uint16_t b, int wa, int wb) {  // per channel (a * wa + b * wb) / (wa + wb)
    uint16_t r = 0;
    for (int s = 0; s < 15; s += 5)
        r |= static_cast<uint16_t>(((((a >> s) & 31) * wa + ((b >> s) & 31) * wb) / (wa + wb)) << s);
    return r;
}

struct Texture {
    Flat tex_reader, pal_reader;
    uint32_t format = 0, addr = 0, pal = 0;
    int w = 8, h = 8;
    bool rep_s = false, rep_t = false, flip_s = false, flip_t = false, color0 = false;

    static int wrap(int c, int size, bool rep, bool flip) {
        if (!rep) return std::clamp(c, 0, size - 1);
        if (flip) {
            const int m = c & (2 * size - 1);
            return m >= size ? 2 * size - 1 - m : m;
        }
        return c & (size - 1);
    }

    uint16_t pal16(uint32_t off) const { return pal_reader.read16(off) & 0x7FFF; }

    // The texel at (s, t) in texels: color and alpha (0-31).
    uint16_t fetch(int s, int t, int& alpha) const {
        s = wrap(s, w, rep_s, flip_s);
        t = wrap(t, h, rep_t, flip_t);
        const uint32_t i = static_cast<uint32_t>(t * w + s);
        alpha = 31;
        switch (format) {
            case 1: {  // A3I5
                const uint8_t b = tex_reader.read8(addr + i);
                const int a = b >> 5;
                alpha = (a << 2) + (a >> 1);
                return pal16(pal * 16 + (b & 31) * 2u);
            }
            case 2: {  // 4 colors
                const uint32_t b = (tex_reader.read8(addr + i / 4) >> ((i & 3) * 2)) & 3;
                if (b == 0 && color0) alpha = 0;
                return pal16(pal * 8 + b * 2);
            }
            case 3: {  // 16 colors
                const uint32_t b = (tex_reader.read8(addr + i / 2) >> ((i & 1) * 4)) & 15;
                if (b == 0 && color0) alpha = 0;
                return pal16(pal * 16 + b * 2);
            }
            case 4: {  // 256 colors
                const uint32_t b = tex_reader.read8(addr + i);
                if (b == 0 && color0) alpha = 0;
                return pal16(pal * 16 + b * 2);
            }
            case 5: {  // 4x4 texel blocks with a palette index per block
                const uint32_t block = addr + (static_cast<uint32_t>((t >> 2) * (w >> 2) + (s >> 2)) * 4);
                const uint32_t bits = tex_reader.read32(block);
                const uint32_t texel = (bits >> ((((t & 3) * 4) + (s & 3)) * 2)) & 3;
                const uint32_t index_addr = 0x20000 + ((block & 0x1FFFF) >> 1) + (block >= 0x40000 ? 0x10000 : 0);
                const uint16_t info = tex_reader.read16(index_addr);
                const uint32_t base = pal * 16 + (info & 0x3FFFu) * 4;
                const int mode = info >> 14;
                switch (texel) {
                    case 0: return pal16(base);
                    case 1: return pal16(base + 2);
                    case 2:
                        if (mode == 1) return mix5(pal16(base), pal16(base + 2), 1, 1);
                        if (mode == 3) return mix5(pal16(base), pal16(base + 2), 5, 3);
                        return pal16(base + 4);
                    default:
                        if (mode == 2) return pal16(base + 6);
                        if (mode == 3) return mix5(pal16(base), pal16(base + 2), 3, 5);
                        alpha = 0;
                        return 0;
                }
            }
            case 6: {  // A5I3
                const uint8_t b = tex_reader.read8(addr + i);
                alpha = b >> 3;
                return pal16(pal * 16 + (b & 7) * 2u);
            }
            default: {  // direct color
                const uint16_t c = tex_reader.read16(addr + i * 2);
                alpha = (c & 0x8000) ? 31 : 0;
                return c & 0x7FFF;
            }
        }
    }
};

// What every pixel of a polygon shares.
struct Shader {
    uint32_t disp3dcnt = 0;
    std::array<uint16_t, 32> toon{};
    int mode = 0, alpha = 31;
    uint8_t id = 0;
    bool textured = false, wireframe = false;
    Texture tex;

    // Vertex color (6 bits per channel) and texel position to the pixel color (format of Buffers::color).
    uint32_t shade(uint32_t vr, uint32_t vg, uint32_t vb, int s, int t) const {
        const bool highlight = disp3dcnt & 2;
        if (mode == 2) {
            if (highlight) {
                vg = vb = vr;
            } else {
                const uint32_t c = rgb6(toon[vr >> 1]);
                vr = c & 63;
                vg = (c >> 8) & 63;
                vb = (c >> 16) & 63;
            }
        }
        uint32_t r = vr, g = vg, b = vb, a = static_cast<uint32_t>(alpha);
        if (textured) {
            int ta = 31;
            const uint32_t tc = rgb6(tex.fetch(s, t, ta));
            const uint32_t tr = tc & 63, tg = (tc >> 8) & 63, tb = (tc >> 16) & 63;
            if (mode & 1) {  // decal (also shadow polygons)
                if (ta == 31) {
                    r = tr, g = tg, b = tb;
                } else if (ta > 0) {
                    const uint32_t k = static_cast<uint32_t>(ta);
                    r = (tr * k + vr * (31 - k)) >> 5;
                    g = (tg * k + vg * (31 - k)) >> 5;
                    b = (tb * k + vb * (31 - k)) >> 5;
                }
            } else {  // modulation
                r = ((tr + 1) * (vr + 1) - 1) >> 6;
                g = ((tg + 1) * (vg + 1) - 1) >> 6;
                b = ((tb + 1) * (vb + 1) - 1) >> 6;
                a = ((static_cast<uint32_t>(ta) + 1) * (a + 1) - 1) >> 5;
            }
        }
        if (mode == 2 && highlight) {
            const uint32_t c = rgb6(toon[vr >> 1]);
            r = std::min(63u, r + (c & 63));
            g = std::min(63u, g + ((c >> 8) & 63));
            b = std::min(63u, b + ((c >> 16) & 63));
        }
        if (wireframe) a = 31;
        return r | (g << 8) | (b << 16) | (a << 24);
    }
};

// Attributes along a polygon's edges and spans: Z linear, the others divided by W (and 1/W) so that
// interpolating them linearly in screen space is perspective-correct.
struct Attrs {
    double x = 0, z = 0, iw = 0, r = 0, g = 0, b = 0, s = 0, t = 0;
};

Attrs lerp(const Attrs& a, const Attrs& b, double u) {
    Attrs o;
    o.x = a.x + (b.x - a.x) * u;
    o.z = a.z + (b.z - a.z) * u;
    o.iw = a.iw + (b.iw - a.iw) * u;
    o.r = a.r + (b.r - a.r) * u;
    o.g = a.g + (b.g - a.g) * u;
    o.b = a.b + (b.b - a.b) * u;
    o.s = a.s + (b.s - a.s) * u;
    o.t = a.t + (b.t - a.t) * u;
    return o;
}

Attrs vertex_attrs(const Vertex3D& v) {
    Attrs a;
    a.x = v.x;
    a.z = v.z;
    a.iw = 1.0 / v.w;
    a.r = v.r * a.iw;
    a.g = v.g * a.iw;
    a.b = v.b * a.iw;
    a.s = v.s * a.iw;
    a.t = v.t * a.iw;
    return a;
}

// A polygon ready to draw at one scale: its vertices on that grid and its attributes, worked out once
// for all bands.
struct Prepared {
    int n = 0;
    std::array<int32_t, 10> x{}, y{};
    std::array<Attrs, 10> va;
    int y0 = 0, y1 = -1;  // the lines it covers (on the screen)
    bool flat = false;    // all vertices on one line
    int li = 0, ri = 0;   // flat: the leftmost and rightmost vertex
    bool mask = false, equal = false;
    uint32_t attr = 0;
    Shader sh;
};

struct Context {
    uint32_t disp3dcnt = 0;
    bool wbuffer = false;
    uint32_t alpha_ref = 0;
    bool stencil_dirty = false;  // a shadow polygon was drawn since the stencil was last cleared
};

Buffers native_buf, hires_buf;  // scale 1 and the window's scale, drawn by separate callers

void plot(Buffers& buf, Context& ctx, const Prepared& poly, const Shader& sh, int idx, uint32_t color, uint32_t z, bool edge) {
    const uint32_t a = color >> 24;
    if (a == 0) return;
    if ((ctx.disp3dcnt & 4) && a <= ctx.alpha_ref) return;  // alpha test
    const uint32_t attr = poly.attr;
    if (sh.mode == 3) {  // shadow polygon: only where the mask marked the stencil, not on its own object
        if (!(buf.flags[idx] & kStencil) || buf.opaque_id[idx] == sh.id) return;
    }
    const uint8_t fog = (attr & 0x8000) ? kFog : 0;
    if (a == 31) {
        buf.color[idx] = color;
        buf.depth[idx] = z;
        buf.opaque_id[idx] = sh.id;
        buf.trans_id[idx] = kNoId;
        buf.flags[idx] = static_cast<uint8_t>((buf.flags[idx] & kStencil) | fog | (edge ? kEdge : 0));
        return;
    }
    if (buf.trans_id[idx] == sh.id) return;  // the same polygon ID is not blended twice
    const uint32_t dst = buf.color[idx];
    const uint32_t da = dst >> 24;
    if ((ctx.disp3dcnt & 8) && da > 0) {
        uint32_t out = 0;
        for (int sh8 = 0; sh8 < 24; sh8 += 8) {
            const uint32_t c = (((color >> sh8) & 63) * (a + 1) + ((dst >> sh8) & 63) * (31 - a)) >> 5;
            out |= std::min(63u, c) << sh8;
        }
        color = out | (std::max(a, da) << 24);
    }
    buf.color[idx] = color;
    if (attr & 0x800) buf.depth[idx] = z;
    buf.trans_id[idx] = sh.id;
    buf.flags[idx] = static_cast<uint8_t>((buf.flags[idx] & ~kFog) | (buf.flags[idx] & fog));
}

bool depth_pass(uint32_t z, uint32_t old, bool equal, bool wbuffer) {
    if (equal) return (z > old ? z - old : old - z) <= (wbuffer ? 0xFFu : 0x200u);
    return z < old;
}

Prepared prepare(const RenderInput& in, const Polygon3D& poly, int scale, Buffers& buf) {
    Prepared p;
    p.n = poly.count;
    p.attr = poly.attr;
    p.equal = poly.attr & 0x4000;
    Shader& sh = p.sh;
    sh.disp3dcnt = in.disp3dcnt;
    sh.toon = in.toon;
    sh.mode = static_cast<int>((poly.attr >> 4) & 3);
    sh.alpha = static_cast<int>((poly.attr >> 16) & 31);
    sh.wireframe = sh.alpha == 0;
    sh.id = static_cast<uint8_t>((poly.attr >> 24) & 63);
    const uint32_t tp = poly.texparam;
    sh.tex.tex_reader = Flat(in.texture);
    sh.tex.pal_reader = Flat(in.palette);
    sh.tex.format = (tp >> 26) & 7;
    sh.textured = (in.disp3dcnt & 1) && sh.tex.format != 0;
    sh.tex.addr = (tp & 0xFFFF) << 3;
    sh.tex.w = 8 << ((tp >> 20) & 7);
    sh.tex.h = 8 << ((tp >> 23) & 7);
    sh.tex.rep_s = tp & (1u << 16);
    sh.tex.rep_t = tp & (1u << 17);
    sh.tex.flip_s = tp & (1u << 18);
    sh.tex.flip_t = tp & (1u << 19);
    sh.tex.color0 = tp & (1u << 29);
    sh.tex.pal = poly.pltt;
    p.mask = sh.mode == 3 && sh.id == 0;
    if (p.n < 2) return p;
    int ytop = 1 << 30, ybot = -(1 << 30);
    for (int i = 0; i < p.n; ++i) {
        const Vertex3D& v = poly.v[i];
        // On the grid of this scale; at scale 1 exactly the vertex's own pixel position.
        p.x[i] = scale == 1 ? v.x : static_cast<int32_t>((int64_t{v.xf} * scale) >> 8);
        p.y[i] = scale == 1 ? v.y : static_cast<int32_t>((int64_t{v.yf} * scale) >> 8);
        p.va[i] = vertex_attrs(v);
        p.va[i].x = p.x[i];
        ytop = std::min(ytop, p.y[i]);
        ybot = std::max(ybot, p.y[i]);
    }
    p.flat = ytop == ybot;
    p.y0 = std::max(0, ytop);
    p.y1 = std::min(buf.h - 1, p.flat ? ytop : ybot - 1);
    if (p.flat) {
        for (int i = 1; i < p.n; ++i) {
            if (p.x[i] < p.x[p.li]) p.li = i;
            if (p.x[i] > p.x[p.ri]) p.ri = i;
        }
    }
    return p;
}

// The rows band_y0..band_y1 of a polygon.
void draw_rows(Buffers& buf, Context& ctx, const Prepared& poly, int band_y0, int band_y1) {
    const int n = poly.n;
    if (n < 2) return;
    const Shader& sh = poly.sh;
    const bool mask = poly.mask;
    if (mask && ctx.stencil_dirty) {  // a new shadow volume: clear the stencil
        const size_t from = static_cast<size_t>(band_y0) * buf.w, to = static_cast<size_t>(band_y1 + 1) * buf.w;
        for (size_t i = from; i < to; ++i) buf.flags[i] = static_cast<uint8_t>(buf.flags[i] & ~kStencil);
        ctx.stencil_dirty = false;
    }
    if (sh.mode == 3 && !mask) ctx.stencil_dirty = true;
    const bool equal = poly.equal;
    const int W = buf.w;

    const int y0 = poly.y0, y1 = poly.y1;
    for (int y = std::max(y0, band_y0); y <= std::min(y1, band_y1); ++y) {
        // The polygon's left and right edge on this row (at the row's center; a flat polygon at its vertices).
        Attrs left, right;
        if (poly.flat) {
            left = poly.va[poly.li];
            right = poly.va[poly.ri];
        } else {
            const double yc = y + 0.5;
            int found = 0;
            Attrs pts[2];
            for (int i = 0; i < n && found < 2; ++i) {
                const int j = (i + 1) % n;
                const int ay = poly.y[i], by = poly.y[j];
                if (ay == by) continue;
                const bool down = ay < by;
                const double ya = down ? ay : by, yb = down ? by : ay;
                if (yc < ya || yc >= yb) continue;
                const Attrs& top = down ? poly.va[i] : poly.va[j];
                const Attrs& bottom = down ? poly.va[j] : poly.va[i];
                pts[found++] = lerp(top, bottom, (yc - ya) / (yb - ya));
            }
            if (found < 2) continue;
            left = pts[0].x <= pts[1].x ? pts[0] : pts[1];
            right = pts[0].x <= pts[1].x ? pts[1] : pts[0];
        }
        int xs = static_cast<int>(std::ceil(left.x - 0.5)), xe = static_cast<int>(std::ceil(right.x - 0.5)) - 1;
        if (xs > xe) xs = xe = static_cast<int>(std::floor(left.x));  // thinner than a pixel: still one
        const int first = xs, last = xe;
        xs = std::max(xs, 0);
        xe = std::min(xe, W - 1);
        const double span = right.x - left.x;
        const bool edge_row = y == y0 || y == y1;
        for (int x = xs; x <= xe; ++x) {
            const bool edge = edge_row || x == first || x == last;
            if (sh.wireframe && !edge) continue;
            const double u = span > 0 ? std::clamp((x + 0.5 - left.x) / span, 0.0, 1.0) : 0.0;
            const Attrs p = lerp(left, right, u);
            const double w = 1.0 / p.iw;
            const uint32_t z = ctx.wbuffer ? static_cast<uint32_t>(std::clamp(w, 0.0, 16777215.0))
                                           : static_cast<uint32_t>(std::clamp(p.z, 0.0, 16777215.0));
            const int idx = y * W + x;
            const bool pass = depth_pass(z, buf.depth[idx], equal, ctx.wbuffer);
            if (mask) {  // shadow mask: marks the stencil where it is hidden
                if (!pass) buf.flags[idx] |= kStencil;
                continue;
            }
            if (!pass) continue;
            const uint32_t r = static_cast<uint32_t>(std::clamp(p.r * w, 0.0, 511.0)) >> 3;
            const uint32_t g = static_cast<uint32_t>(std::clamp(p.g * w, 0.0, 511.0)) >> 3;
            const uint32_t b = static_cast<uint32_t>(std::clamp(p.b * w, 0.0, 511.0)) >> 3;
            const int s = static_cast<int>(std::floor(p.s * w)) >> 4, t = static_cast<int>(std::floor(p.t * w)) >> 4;
            plot(buf, ctx, poly, sh, idx, sh.shade(r, g, b, s, t), z, edge);
        }
    }
}

// The rear plane on the rows y0..y1.
void clear(Buffers& buf, const RenderInput& in, int y0, int y1) {
    const uint32_t clear_color = in.clear_color;
    const uint32_t alpha = (clear_color >> 16) & 31;
    const uint8_t id = static_cast<uint8_t>((clear_color >> 24) & 63);
    const size_t from = static_cast<size_t>(y0) * buf.w, to = static_cast<size_t>(y1 + 1) * buf.w;
    if (in.disp3dcnt & 0x4000) {  // rear-plane bitmap: color in texture slot 2, depth in slot 3
        const Flat tex(in.texture);
        const uint16_t ofs = in.clear_offset;
        for (int y = y0; y <= y1; ++y)
            for (int x = 0; x < buf.w; ++x) {
                // On the sides of a wide frame the bitmap goes on (it wraps like the screen's 256 pixels).
                const uint32_t ny = static_cast<uint32_t>(y / buf.scale);
                const uint32_t nx = static_cast<uint32_t>((x - buf.offset + 256 * buf.scale) / buf.scale);
                const uint32_t i = ((ny + (ofs >> 8)) & 255) * 256 + ((nx + ofs) & 255);
                const uint16_t c = tex.read16(0x40000 + i * 2), d = tex.read16(0x60000 + i * 2);
                const size_t idx = static_cast<size_t>(y) * buf.w + x;
                buf.color[idx] = rgb6(c) | ((c & 0x8000) ? 31u << 24 : 0u);
                buf.depth[idx] = expand_depth(d & 0x7FFF);
                buf.flags[idx] = (d & 0x8000) ? kFog : 0;
            }
    } else {
        const uint32_t color = rgb6(static_cast<uint16_t>(clear_color)) | (alpha << 24);
        std::fill(buf.color.begin() + from, buf.color.begin() + to, color);
        std::fill(buf.depth.begin() + from, buf.depth.begin() + to, expand_depth(in.clear_depth & 0x7FFF));
        std::fill(buf.flags.begin() + from, buf.flags.begin() + to, static_cast<uint8_t>((clear_color & 0x8000) ? kFog : 0));
    }
    std::fill(buf.opaque_id.begin() + from, buf.opaque_id.begin() + to, id);
    std::fill(buf.trans_id.begin() + from, buf.trans_id.begin() + to, kNoId);
}

// Edge marking and fog, which work on the finished frame, for the rows y0..y1 into `out`.
struct Finish {
    bool edges = false, fog = false, alpha_only = false;
    uint8_t clear_id = 0;
    uint32_t clear_depth = 0;
    std::array<uint32_t, 8> edge_colors{};
    uint32_t fog_color = 0, fog_alpha = 0, fog_offset = 0;
    int fog_shift = 0;
    std::array<uint32_t, 34> fog_table{};

    explicit Finish(const RenderInput& in) {
        edges = in.disp3dcnt & 0x20;
        fog = in.disp3dcnt & 0x80;
        alpha_only = in.disp3dcnt & 0x40;
        clear_id = static_cast<uint8_t>((in.clear_color >> 24) & 63);
        clear_depth = expand_depth(in.clear_depth & 0x7FFF);
        for (uint32_t i = 0; i < 8; ++i) edge_colors[i] = rgb6(in.edge_colors[i]);
        fog_color = rgb6(static_cast<uint16_t>(in.fog_color));
        fog_alpha = (in.fog_color >> 16) & 31;
        fog_offset = (in.fog_offset & 0x7FFF) * 0x200u;
        fog_shift = static_cast<int>((in.disp3dcnt >> 8) & 15);
        for (uint32_t i = 0; i < 32; ++i) fog_table[i + 1] = in.fog_table[i] & 0x7F;
        fog_table[0] = fog_table[1];
        fog_table[33] = fog_table[32];
    }

    void rows(const Buffers& buf, int y0, int y1, uint32_t* out) const {
        const int W = buf.w, H = buf.h;
        for (int y = y0; y <= y1; ++y)
            for (int x = 0; x < W; ++x) {
                const int idx = y * W + x;
                uint32_t c = buf.color[idx];
                const uint8_t flags = buf.flags[idx];
                if (edges && (flags & kEdge)) {
                    const uint8_t id = buf.opaque_id[idx];
                    const uint32_t z = buf.depth[idx];
                    bool mark = false;
                    const int nx[4] = {x - 1, x + 1, x, x}, ny[4] = {y, y, y - 1, y + 1};
                    for (int k = 0; k < 4 && !mark; ++k) {
                        const bool inside = nx[k] >= 0 && nx[k] < W && ny[k] >= 0 && ny[k] < H;
                        const int j = ny[k] * W + nx[k];
                        const uint8_t nid = inside ? buf.opaque_id[j] : clear_id;
                        const uint32_t nz = inside ? buf.depth[j] : clear_depth;
                        mark = nid != id && z < nz;
                    }
                    if (mark) c = edge_colors[id >> 3] | (c & 0xFF000000u);
                }
                if (fog && (flags & kFog)) {
                    // The table's entry n is reached at offset + (n + 1) steps; linear in between (GBATEK "DS 3D Fog").
                    const uint32_t z = buf.depth[idx];
                    uint32_t density = fog_table[0];
                    if (z >= fog_offset) {
                        const uint64_t d = static_cast<uint64_t>((z - fog_offset) >> 2) << fog_shift;
                        uint32_t id = static_cast<uint32_t>(d >> 17), frac = static_cast<uint32_t>(d & 0x1FFFF);
                        if (id >= 32) id = 32, frac = 0;
                        density = (fog_table[id] * (0x20000 - frac) + fog_table[id + 1] * frac) >> 17;
                    }
                    if (density >= 127) density = 128;
                    uint32_t f = 0;
                    for (int s = 0; s < 24; s += 8) {
                        const uint32_t src = (c >> s) & 63;
                        f |= (alpha_only ? src : ((((fog_color >> s) & 63) * density + src * (128 - density)) >> 7)) << s;
                    }
                    const uint32_t a = ((fog_alpha * density) + ((c >> 24) & 31) * (128 - density)) >> 7;
                    c = f | (a << 24);
                }
                out[idx] = (c >> 24) ? c : 0;
            }
    }
};

}  // namespace

void render3d_input(const RenderList& list, RenderInput& in) {
    in.polygons = list.polygons;
    in.has_wide = list.has_wide || gpu3d_wide();
    if (list.has_wide) {
        in.wide = list.wide;
    } else if (in.has_wide) {
        // Widescreen on, but the list was made before (a game that keeps its last 3D frame, or the frame
        // widescreen came on): the DS's picture in the middle, nothing at the sides.
        in.wide = list.polygons;
        for (Polygon3D& p : in.wide)
            for (int i = 0; i < p.count; ++i) {
                p.v[static_cast<size_t>(i)].x += kWideMargin;
                p.v[static_cast<size_t>(i)].xf += kWideMargin * 256;
            }
    } else {
        in.wide.clear();
    }
    in.wbuffer = list.wbuffer;
    in.disp3dcnt = io::reg32(0x060);
    in.alpha_ref = io::reg16(0x340) & 31;
    in.clear_color = io::reg32(0x350);
    in.clear_depth = io::reg16(0x354);
    in.clear_offset = io::reg16(0x356);
    in.fog_color = io::reg32(0x358);
    in.fog_offset = io::reg16(0x35C);
    for (uint32_t i = 0; i < 8; ++i) in.edge_colors[i] = io::reg16(0x330 + 2 * i);
    for (uint32_t i = 0; i < 32; ++i) in.fog_table[i] = static_cast<uint8_t>(io::reg32(0x360 + (i & ~3u)) >> ((i & 3) * 8));
    for (uint32_t i = 0; i < 32; ++i) in.toon[i] = io::reg16(0x380 + 2 * i) & 0x7FFF;
    in.texture.resize(view_info(View::Texture).size);
    in.palette.resize(view_info(View::TexPalette).size);
    view_copy(View::Texture, in.texture.data());
    view_copy(View::TexPalette, in.palette.data());
    if (in.disp3dcnt & 0x10) log_once("3D anti-aliasing is not emulated", in.disp3dcnt);
}

void render3d(const RenderInput& in, int scale, uint32_t* out, bool wide) {
    scale = std::clamp(scale, 1, kMaxRenderScale);
    wide = wide && in.has_wide;
    Buffers& buf = scale == 1 && !wide ? native_buf : hires_buf;
    buf.resize(scale, wide);
    Context base;
    base.disp3dcnt = in.disp3dcnt;
    base.wbuffer = in.wbuffer;
    base.alpha_ref = in.alpha_ref & 31;

    std::vector<Prepared> polys;
    const std::vector<Polygon3D>& list = wide ? in.wide : in.polygons;
    polys.reserve(list.size());
    for (const Polygon3D& p : list) polys.push_back(prepare(in, p, scale, buf));

    // Bands of lines, a few per thread (polygons are not spread evenly over the screen).
    const int bands = std::min(buf.h, std::max(1, worker_threads() * 3));
    const int rows = (buf.h + bands - 1) / bands;
    parallel_for(bands, [&](int b) {
        const int y0 = b * rows, y1 = std::min(buf.h - 1, y0 + rows - 1);
        if (y0 > y1) return;
        clear(buf, in, y0, y1);
        Context ctx = base;
        for (const Prepared& p : polys)
            if (p.n >= 2 && ((p.y1 >= y0 && p.y0 <= y1) || p.mask || p.sh.mode == 3)) draw_rows(buf, ctx, p, y0, y1);
    });
    const Finish finish(in);
    parallel_for(bands, [&](int b) {
        const int y0 = b * rows, y1 = std::min(buf.h - 1, y0 + rows - 1);
        if (y0 <= y1) finish.rows(buf, y0, y1, out);
    });
}

void render3d(const RenderList& list, uint32_t* out) {
    static RenderInput in;
    render3d_input(list, in);
    render3d(in, 1, out);
}

}  // namespace ds
