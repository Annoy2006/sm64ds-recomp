// The rendering engine of the DS (GBATEK "DS 3D Rendering", "DS 3D Texture Formats", "DS 3D Texture
// Attributes", "DS 3D Polygon Attributes", "DS 3D Toon, Edge, Fog, Alpha-Blending, Anti-Aliasing",
// "DS 3D Rear-Plane"): draws the polygon list of the last SWAP_BUFFERS into a 256x192 frame.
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
#include "vram_reader.hpp"

namespace ds {

namespace {

constexpr int kW = 256, kH = 192;
constexpr uint8_t kNoId = 0xFF;
enum PixelFlag : uint8_t { kFog = 1, kEdge = 2, kStencil = 4 };

struct Buffers {
    std::array<uint32_t, kW * kH> color;  // bits 0-5 red, 8-13 green, 16-21 blue, 24-28 alpha
    std::array<uint32_t, kW * kH> depth;
    std::array<uint8_t, kW * kH> opaque_id;  // polygon ID of the opaque pixel (or of the rear plane)
    std::array<uint8_t, kW * kH> trans_id;   // polygon ID of the translucent pixel on top, kNoId if none
    std::array<uint8_t, kW * kH> flags;
};
Buffers buf;

ViewReader tex_reader, pal_reader;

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

struct Context {
    uint32_t disp3dcnt = 0;
    bool wbuffer = false;
    uint32_t alpha_ref = 0;
    bool stencil_dirty = false;  // a shadow polygon was drawn since the stencil was last cleared
};

void plot(Context& ctx, const Polygon3D& poly, const Shader& sh, int idx, uint32_t color, uint32_t z, bool edge) {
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

void draw_polygon(Context& ctx, const Polygon3D& poly, const Shader& sh) {
    const int n = poly.count;
    if (n < 2) return;
    std::array<Attrs, 10> va;
    int ytop = 1 << 30, ybot = -(1 << 30);
    for (int i = 0; i < n; ++i) {
        va[i] = vertex_attrs(poly.v[i]);
        ytop = std::min(ytop, poly.v[i].y);
        ybot = std::max(ybot, poly.v[i].y);
    }
    const bool mask = sh.mode == 3 && sh.id == 0;
    if (mask && ctx.stencil_dirty) {  // a new shadow volume: clear the stencil
        for (uint8_t& f : buf.flags) f = static_cast<uint8_t>(f & ~kStencil);
        ctx.stencil_dirty = false;
    }
    if (sh.mode == 3 && !mask) ctx.stencil_dirty = true;
    const bool equal = poly.attr & 0x4000;

    const bool flat = ytop == ybot;
    const int y0 = std::max(0, ytop), y1 = std::min(kH - 1, flat ? ytop : ybot - 1);
    for (int y = y0; y <= y1; ++y) {
        // The polygon's left and right edge on this row (at the row's center; a flat polygon at its vertices).
        Attrs left, right;
        if (flat) {
            int li = 0, ri = 0;
            for (int i = 1; i < n; ++i) {
                if (poly.v[i].x < poly.v[li].x) li = i;
                if (poly.v[i].x > poly.v[ri].x) ri = i;
            }
            left = va[li];
            right = va[ri];
        } else {
            const double yc = y + 0.5;
            int found = 0;
            Attrs pts[2];
            for (int i = 0; i < n && found < 2; ++i) {
                const Vertex3D& a = poly.v[i];
                const Vertex3D& b = poly.v[(i + 1) % n];
                if (a.y == b.y) continue;
                const bool down = a.y < b.y;
                const double ya = down ? a.y : b.y, yb = down ? b.y : a.y;
                if (yc < ya || yc >= yb) continue;
                const Attrs& top = down ? va[i] : va[(i + 1) % n];
                const Attrs& bottom = down ? va[(i + 1) % n] : va[i];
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
        xe = std::min(xe, kW - 1);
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
            const int idx = y * kW + x;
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
            plot(ctx, poly, sh, idx, sh.shade(r, g, b, s, t), z, edge);
        }
    }
}

void clear(uint32_t disp3dcnt) {
    const uint32_t clear_color = io::reg32(0x350);
    const uint32_t alpha = (clear_color >> 16) & 31;
    const uint8_t id = static_cast<uint8_t>((clear_color >> 24) & 63);
    if (disp3dcnt & 0x4000) {  // rear-plane bitmap: color in texture slot 2, depth in slot 3
        const uint16_t ofs = io::reg16(0x356);
        for (int y = 0; y < kH; ++y)
            for (int x = 0; x < kW; ++x) {
                const uint32_t i = ((static_cast<uint32_t>(y) + (ofs >> 8)) & 255) * 256 + ((static_cast<uint32_t>(x) + ofs) & 255);
                const uint16_t c = tex_reader.read16(0x40000 + i * 2), d = tex_reader.read16(0x60000 + i * 2);
                const int idx = y * kW + x;
                buf.color[idx] = rgb6(c) | ((c & 0x8000) ? 31u << 24 : 0u);
                buf.depth[idx] = expand_depth(d & 0x7FFF);
                buf.flags[idx] = (d & 0x8000) ? kFog : 0;
            }
    } else {
        const uint32_t color = rgb6(static_cast<uint16_t>(clear_color)) | (alpha << 24);
        buf.color.fill(color);
        buf.depth.fill(expand_depth(io::reg16(0x354) & 0x7FFF));
        buf.flags.fill((clear_color & 0x8000) ? kFog : 0);
    }
    buf.opaque_id.fill(id);
    buf.trans_id.fill(kNoId);
}

void edge_marking() {
    const uint32_t clear_color = io::reg32(0x350);
    const uint8_t clear_id = static_cast<uint8_t>((clear_color >> 24) & 63);
    const uint32_t clear_depth = expand_depth(io::reg16(0x354) & 0x7FFF);
    std::array<uint32_t, 8> colors;
    for (uint32_t i = 0; i < 8; ++i) colors[i] = rgb6(io::reg16(0x330 + 2 * i));
    static std::array<uint32_t, kW * kH> out;
    out = buf.color;
    for (int y = 0; y < kH; ++y)
        for (int x = 0; x < kW; ++x) {
            const int idx = y * kW + x;
            if (!(buf.flags[idx] & kEdge)) continue;
            const uint8_t id = buf.opaque_id[idx];
            const uint32_t z = buf.depth[idx];
            bool mark = false;
            const int nx[4] = {x - 1, x + 1, x, x}, ny[4] = {y, y, y - 1, y + 1};
            for (int k = 0; k < 4 && !mark; ++k) {
                const bool inside = nx[k] >= 0 && nx[k] < kW && ny[k] >= 0 && ny[k] < kH;
                const int j = ny[k] * kW + nx[k];
                const uint8_t nid = inside ? buf.opaque_id[j] : clear_id;
                const uint32_t nz = inside ? buf.depth[j] : clear_depth;
                mark = nid != id && z < nz;
            }
            if (mark) out[idx] = colors[id >> 3] | (buf.color[idx] & 0xFF000000u);
        }
    buf.color = out;
}

void fog(uint32_t disp3dcnt) {
    const uint32_t fog_color = io::reg32(0x358);
    const uint32_t fc = rgb6(static_cast<uint16_t>(fog_color)), fa = (fog_color >> 16) & 31;
    const uint32_t offset = (io::reg16(0x35C) & 0x7FFF) * 0x200u;
    const int shift = static_cast<int>((disp3dcnt >> 8) & 15);
    std::array<uint32_t, 34> table{};
    for (uint32_t i = 0; i < 32; ++i) table[i + 1] = (io::reg32(0x360 + (i & ~3u)) >> ((i & 3) * 8)) & 0x7F;
    table[0] = table[1];
    table[33] = table[32];
    const bool alpha_only = disp3dcnt & 0x40;
    for (int idx = 0; idx < kW * kH; ++idx) {
        if (!(buf.flags[idx] & kFog)) continue;
        // The table's entry n is reached at offset + (n + 1) steps; linear in between (GBATEK "DS 3D Fog").
        const uint32_t z = buf.depth[idx];
        uint32_t density = table[0];
        if (z >= offset) {
            const uint64_t d = static_cast<uint64_t>((z - offset) >> 2) << shift;
            uint32_t id = static_cast<uint32_t>(d >> 17), frac = static_cast<uint32_t>(d & 0x1FFFF);
            if (id >= 32) id = 32, frac = 0;
            density = (table[id] * (0x20000 - frac) + table[id + 1] * frac) >> 17;
        }
        if (density >= 127) density = 128;
        const uint32_t c = buf.color[idx];
        uint32_t out = 0;
        for (int s = 0; s < 24; s += 8) {
            const uint32_t src = (c >> s) & 63;
            out |= (alpha_only ? src : ((((fc >> s) & 63) * density + src * (128 - density)) >> 7)) << s;
        }
        const uint32_t a = ((fa * density) + ((c >> 24) & 31) * (128 - density)) >> 7;
        buf.color[idx] = out | (a << 24);
    }
}

}  // namespace

void render3d(const RenderList& list, uint32_t* out) {
    tex_reader.load(View::Texture);
    pal_reader.load(View::TexPalette);
    Context ctx;
    ctx.disp3dcnt = io::reg32(0x060);
    ctx.wbuffer = list.wbuffer;
    ctx.alpha_ref = io::reg16(0x340) & 31;
    if (ctx.disp3dcnt & 0x10) log_once("3D anti-aliasing is not emulated", ctx.disp3dcnt);

    clear(ctx.disp3dcnt);
    Shader sh;
    sh.disp3dcnt = ctx.disp3dcnt;
    for (uint32_t i = 0; i < 32; ++i) sh.toon[i] = io::reg16(0x380 + 2 * i) & 0x7FFF;
    for (const Polygon3D& p : list.polygons) {
        sh.mode = static_cast<int>((p.attr >> 4) & 3);
        sh.alpha = static_cast<int>((p.attr >> 16) & 31);
        sh.wireframe = sh.alpha == 0;
        sh.id = static_cast<uint8_t>((p.attr >> 24) & 63);
        const uint32_t tp = p.texparam;
        sh.tex.format = (tp >> 26) & 7;
        sh.textured = (ctx.disp3dcnt & 1) && sh.tex.format != 0;
        sh.tex.addr = (tp & 0xFFFF) << 3;
        sh.tex.w = 8 << ((tp >> 20) & 7);
        sh.tex.h = 8 << ((tp >> 23) & 7);
        sh.tex.rep_s = tp & (1u << 16);
        sh.tex.rep_t = tp & (1u << 17);
        sh.tex.flip_s = tp & (1u << 18);
        sh.tex.flip_t = tp & (1u << 19);
        sh.tex.color0 = tp & (1u << 29);
        sh.tex.pal = p.pltt;
        draw_polygon(ctx, p, sh);
    }
    if (ctx.disp3dcnt & 0x20) edge_marking();
    if (ctx.disp3dcnt & 0x80) fog(ctx.disp3dcnt);
    for (int i = 0; i < kW * kH; ++i) out[i] = (buf.color[i] >> 24) ? buf.color[i] : 0;
}

}  // namespace ds
