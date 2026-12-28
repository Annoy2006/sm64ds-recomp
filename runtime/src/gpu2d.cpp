#include "gpu2d.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <type_traits>
#include <vector>

#include "workers.hpp"

#include "gpu3d.hpp"
#include "hw.hpp"
#include "io.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "vram_reader.hpp"

namespace ds {

Screens screens;
Screens previous_screens;
CaptureStats capture_stats;
HiresScreen hires_screen;
TopScreen top_screen;

namespace {

constexpr uint16_t kOpaque = 0x8000;  // in line buffers: bits 0-14 color, bit 15 pixel present
constexpr uint32_t kWhite = 0xFFFFFFFFu, kBlack = 0xFF000000u;

enum Layer { kBg0, kBg1, kBg2, kBg3, kObj, kBackdrop };
enum ObjFlag : uint8_t { kSemiTransparent = 1, kBitmapObj = 2 };

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

// One layer onto the per-pixel stacks of the top three (front first, e0): where `there`, the stack moves
// down and the layer's entry goes on top. Branch-free, so that it runs as vector instructions.
void push_layer(uint32_t* __restrict e0, uint32_t* __restrict e1, uint32_t* __restrict e2,
                const uint8_t* __restrict there, const uint32_t* __restrict value) {
    for (int x = 0; x < 256; ++x) {
        const uint32_t a = e0[x], b = e1[x], c = e2[x];
        const bool t = there[x] != 0;
        e2[x] = t ? b : c;
        e1[x] = t ? a : b;
        e0[x] = t ? value[x] : a;
    }
}

// The kinds of BG a mode gives each layer (GBATEK "DS Video BG Modes / Control").
enum BgKind { kNone, kText, kAffine, kExtended, kLarge };
constexpr BgKind kModes[8][4] = {
    {kText, kText, kText, kText},       {kText, kText, kText, kAffine},     {kText, kText, kAffine, kAffine},
    {kText, kText, kText, kExtended},   {kText, kText, kAffine, kExtended}, {kText, kText, kExtended, kExtended},
    {kText, kNone, kLarge, kNone},      {kNone, kNone, kNone, kNone},
};

int32_t sign_extend28(uint32_t v) { return static_cast<int32_t>(v << 4) >> 4; }

uint16_t blend_alpha(uint16_t a, uint16_t b, int eva, int evb) {
    uint16_t out = 0;
    for (int s = 0; s < 15; s += 5) {
        const int c = std::min(31, (((a >> s) & 31) * eva + ((b >> s) & 31) * evb) >> 4);
        out |= static_cast<uint16_t>(c << s);
    }
    return out;
}

// The 3D layer over a 2nd target: blended with the 3D pixel's own alpha (0-30).
uint16_t blend_3d(uint16_t a, uint16_t b, int alpha) {
    uint16_t out = 0;
    for (int s = 0; s < 15; s += 5)
        out |= static_cast<uint16_t>(((((a >> s) & 31) * (alpha + 1) + ((b >> s) & 31) * (31 - alpha)) >> 5) << s);
    return out;
}

// A 3D pixel (6 bits per channel) as a 15-bit color.
uint16_t rgb15_from_3d(uint32_t c) {
    return static_cast<uint16_t>(((c & 63) >> 1) | ((((c >> 8) & 63) >> 1) << 5) | ((((c >> 16) & 63) >> 1) << 10));
}

uint16_t brighten(uint16_t a, int evy) {
    uint16_t out = 0;
    for (int s = 0; s < 15; s += 5) {
        const int c = (a >> s) & 31;
        out |= static_cast<uint16_t>((c + (((31 - c) * evy) >> 4)) << s);
    }
    return out;
}

uint16_t darken(uint16_t a, int evy) {
    uint16_t out = 0;
    for (int s = 0; s < 15; s += 5) {
        const int c = (a >> s) & 31;
        out |= static_cast<uint16_t>((c - ((c * evy) >> 4)) << s);
    }
    return out;
}

// 15-bit color to the screen, through master brightness (on 6-bit channels, as the hardware outputs).
uint32_t to_screen(uint16_t color, int bright_mode, int factor) {
    uint32_t out = 0xFF000000u;
    for (int s = 0; s < 3; ++s) {
        int c = ((color >> (5 * s)) & 31) << 1;
        if (bright_mode == 1) c += ((63 - c) * factor) >> 4;
        else if (bright_mode == 2) c -= (c * factor) >> 4;
        const uint32_t c8 = static_cast<uint32_t>((c << 2) | (c >> 4));
        out |= c8 << (16 - 8 * s);  // red in bits 16-23, blue in 0-7
    }
    return out;
}

// High resolution: how the 3D frame enters engine A's picture at one pixel, so that each of the pixels
// of the large 3D frame that fall on it can be mixed in as the DS would have mixed the small one there.
enum MixMode : uint8_t {
    kMixBase,        // the 3D frame does not show here: always `base`
    kMix3D,          // the 3D pixel on top, as it is
    kMix3DBlend,     // the 3D pixel on top, blended by its alpha with `other` below it
    kMix3DBrighten,  // the 3D pixel on top, brightened by EVY
    kMix3DDarken,    // ... darkened
    kMixOver3D,      // `other` on top, blended with the 3D pixel below it (weights wa, wb)
    kMixConst,       // a 2D layer on top hides it: `other` (but with no 3D pixel the picture is `base`)
};
struct Mix {
    uint32_t base = 0;   // the screen color where the 3D frame has no pixel
    uint16_t other = 0;  // the 15-bit 2D color the 3D pixel mixes with
    uint8_t mode = kMixBase, wa = 0, wb = 0;
};
struct MixLine {
    int hofs = 0;  // BG0HOFS: the 3D frame's scroll
    int bright_mode = 0, factor = 0, evy = 0;
};

// One pixel of the large 3D frame (non-zero) at a pixel with `m`, as a 15-bit color (to the screen through
// the line's brightness table).
uint16_t mix_hires(const Mix& m, const MixLine& l, uint32_t c3) {
    const uint16_t c = rgb15_from_3d(c3);
    switch (m.mode) {
        case kMix3D: return c;
        case kMix3DBlend: return blend_3d(c, m.other, static_cast<int>(std::min<uint32_t>(c3 >> 24, 31)));
        case kMix3DBrighten: return brighten(c, l.evy);
        case kMix3DDarken: return darken(c, l.evy);
        case kMixOver3D: return blend_alpha(m.other, c, m.wa, m.wb);
        default: return m.other;
    }
}

// A 3D pixel to the screen without master brightness: what to_screen(rgb15_from_3d(v), 0, 0) gives (the
// lowest bit of each 6-bit channel dropped, then widened to 8 bits), on all three channels at once.
inline uint32_t screen_from_3d(uint32_t v) {
    const uint32_t t = v & 0x003E3E3Eu;
    const uint32_t c = (t << 2) | ((t >> 4) & 0x00030303u);  // red in bits 0-7, blue in 16-23
    return 0xFF000000u | ((c & 0xFFu) << 16) | (c & 0xFF00u) | ((c >> 16) & 0xFFu);
}

// `n` pixels of the large 3D frame to the screen as they are (no brightness): vector instructions.
void convert_3d(const uint32_t* __restrict c, uint32_t* __restrict d, int n) {
    for (int i = 0; i < n; ++i) d[i] = screen_from_3d(c[i]);
}

// `n` pixels of the large 3D frame `c` (0: no 3D pixel) that fall on one pixel with `m`, to the screen `d`
// through the line's brightness table (`plain`: the line has none): one decision for the run, a short loop
// for each kind.
inline void mix_run(const Mix& m, const MixLine& l, const uint32_t* lut, bool plain, const uint32_t* c, uint32_t* d, int n) {
    switch (m.mode) {
        case kMixBase: std::fill(d, d + n, m.base); return;
        case kMix3D:  // the most common: the 3D pixel as it is
            if (plain) {
                for (int i = 0; i < n; ++i) d[i] = c[i] ? screen_from_3d(c[i]) : m.base;
            } else {
                for (int i = 0; i < n; ++i) d[i] = c[i] ? lut[rgb15_from_3d(c[i])] : m.base;
            }
            return;
        case kMix3DBlend:  // with its alpha over the layer below; an opaque 3D pixel (alpha 31) stays as it is
            for (int i = 0; i < n; ++i) {
                const uint32_t v = c[i];
                d[i] = !v                ? m.base
                       : (v >> 24) < 31  ? lut[blend_3d(rgb15_from_3d(v), m.other, static_cast<int>(v >> 24))]
                       : plain           ? screen_from_3d(v)
                                         : lut[rgb15_from_3d(v)];
            }
            return;
        case kMixConst: {  // a 2D pixel on top: the same color wherever there is 3D below
            const uint32_t o = lut[m.other];
            for (int i = 0; i < n; ++i) d[i] = c[i] ? o : m.base;
            return;
        }
        default:
            for (int i = 0; i < n; ++i) d[i] = c[i] ? lut[mix_hires(m, l, c[i])] : m.base;
            return;
    }
}

class Engine {
public:
    Engine(int id) : id_(id), io_(id ? 0x1000u : 0u), pal_(id ? 0x400u : 0u), oam_(id ? 0x400u : 0u) {}

    void reset() {
        out_.fill(kBlack);
        bg_.loaded = obj_.loaded = bg_ext_.loaded = obj_ext_.loaded = false;
        reload_ = {true, true};
        ref_x_ = ref_y_ = {};
    }
    void reload(int bg) { reload_[bg - 2] = true; }
    const ScreenBuffer& output() const { return out_; }
    // Whether every line of the frame now ending was recorded for high resolution.
    bool recorded() const { return record_ && recorded_ == kScreenHeight; }
    void record_always(bool on) { record_always_ = on; }

    // Engine A's picture with a 3D frame `scale` times as large, `width` (256 or kWideWidth) wide at 1x:
    // (width * scale) x (192 * scale) into `out`. A wide frame's sides show the 3D frame over the backdrop.
    void compose(const uint32_t* frame3d, int scale, int width, std::vector<uint32_t>& out) const {
        const int W = width * scale, H = kScreenHeight * scale, off = (width - kScreenWidth) / 2 * scale;
        out.resize(static_cast<size_t>(W) * H);
        std::array<const uint32_t*, kScreenHeight> luts;  // each line's brightness
        for (int y = 0; y < kScreenHeight; ++y) luts[static_cast<size_t>(y)] = screen_lut(mix_line_[static_cast<size_t>(y)].bright_mode, mix_line_[static_cast<size_t>(y)].factor);
        const int bands = std::min(H, std::max(1, worker_threads() * 2));
        const int rows = (H + bands - 1) / bands;
        // The rows of band b, with the scale known to the compiler (short loops unrolled).
        auto band = [&](auto scale_c, int b) {
            constexpr int scale = decltype(scale_c)::value;
            for (int Y = b * rows; Y < std::min(H, (b + 1) * rows); ++Y) {
                const int y = Y / scale;
                const MixLine& l = mix_line_[static_cast<size_t>(y)];
                const uint32_t* lut = luts[static_cast<size_t>(y)];
                const bool plain = !((l.bright_mode == 1 || l.bright_mode == 2) && l.factor);
                const Mix* row = &mix_[static_cast<size_t>(y) * kScreenWidth];
                const uint32_t* line3d = frame3d + static_cast<ptrdiff_t>(Y) * W;
                uint32_t* dst = &out[static_cast<size_t>(Y) * W];
                if (off > 0) {
                    // dst[X0, X1) of a side: the 3D frame at X + hofs, where that is on it.
                    const Mix& side = mix_side_[static_cast<size_t>(y)];
                    const int shift = l.hofs * scale;
                    auto side_run = [&](int X0, int X1) {
                        const int a = std::clamp(-shift, X0, X1), b = std::clamp(W - shift, X0, X1);
                        std::fill(dst + X0, dst + a, side.base);
                        mix_run(side, l, lut, plain, line3d + a + shift, dst + a, b - a);
                        std::fill(dst + b, dst + X1, side.base);
                    };
                    side_run(0, off);
                    side_run(off + kScreenWidth * scale, W);
                }
                // Where the 3D frame shows, x + hofs is on it (kMixBase elsewhere).
                const uint32_t* src = line3d + off + static_cast<ptrdiff_t>(l.hofs) * scale;
                dst += off;
                for (int x = 0; x < kScreenWidth;) {
                    const uint8_t mode = row[x].mode;
                    if (plain && (mode == kMix3D || mode == kMix3DBlend)) {
                        // A stretch of pixels where the 3D frame is on top: all of its pixels converted at
                        // once, then the ones without a 3D pixel (the picture below) and the translucent ones.
                        int x1 = x + 1;
                        while (x1 < kScreenWidth && row[x1].mode == mode) ++x1;
                        convert_3d(src + x * scale, dst + x * scale, (x1 - x) * scale);
                        for (int k = x; k < x1; ++k) {
                            const Mix& m = row[k];
                            const uint32_t* c = src + k * scale;
                            uint32_t* d = dst + k * scale;
                            for (int i = 0; i < scale; ++i) {
                                const uint32_t v = c[i];
                                if (!v) d[i] = m.base;
                                else if (mode == kMix3DBlend && (v >> 24) < 31)
                                    d[i] = lut[blend_3d(rgb15_from_3d(v), m.other, static_cast<int>(v >> 24))];
                            }
                        }
                        x = x1;
                        continue;
                    }
                    mix_run(row[x], l, lut, plain, src + x * scale, dst + x * scale, scale);
                    ++x;
                }
            }
        };
        static_assert(kMaxRenderScale == 8);
        parallel_for(bands, [&](int b) {
            switch (scale) {
                case 1: band(std::integral_constant<int, 1>{}, b); break;
                case 2: band(std::integral_constant<int, 2>{}, b); break;
                case 3: band(std::integral_constant<int, 3>{}, b); break;
                case 4: band(std::integral_constant<int, 4>{}, b); break;
                case 5: band(std::integral_constant<int, 5>{}, b); break;
                case 6: band(std::integral_constant<int, 6>{}, b); break;
                case 7: band(std::integral_constant<int, 7>{}, b); break;
                default: band(std::integral_constant<int, 8>{}, b); break;
            }
        });
    }

    void render_line(int line) {
        uint32_t* dst = &out_[static_cast<size_t>(line) * kScreenWidth];
        const uint32_t dispcnt = r32(0x00);
        const uint32_t powcnt = io::reg32(0x304);
        if (line == 0) reload_ = {true, true};  // the reference points are reloaded each frame
        for (int a = 0; a < 2; ++a) {
            if (!reload_[a]) continue;
            reload_[a] = false;
            ref_x_[a] = sign_extend28(r32(0x28 + 0x10 * a));
            ref_y_[a] = sign_extend28(r32(0x2C + 0x10 * a));
        }

        const bool enabled = (powcnt & 1) && (powcnt & (id_ ? 0x200u : 0x2u));
        const uint32_t display_mode = (dispcnt >> 16) & (id_ ? 1 : 3);
        const uint16_t bright = r16(0x6C);
        const int bright_mode = (bright >> 14) & 3, factor = std::min(16, bright & 0x1F);
        if (!id_ && line == 0) {  // engine A keeps how the 3D frame enters each pixel, for high resolution
            record_ = record_always_ || gpu3d_hires_active();
            recorded_ = 0;
        }
        mixed_ = false;
        side_drawn_ = false;
        lut_ = screen_lut(bright_mode, factor);
        bool drawn = false;
        if (!enabled) {
            std::fill(dst, dst + kScreenWidth, kBlack);
        } else if (display_mode == 0) {
            std::fill(dst, dst + kScreenWidth, kWhite);
        } else if (display_mode == 2) {  // VRAM display: a bank as a 256x192 direct-color bitmap
            const std::vector<uint8_t>& bank = mem.vram[(dispcnt >> 18) & 3];
            for (int x = 0; x < kScreenWidth; ++x)
                dst[x] = lut_[le16(&bank[(static_cast<size_t>(line) * kScreenWidth + x) * 2]) & 0x7FFF];
        } else if (display_mode == 3) {
            log_once("main memory display is not emulated yet", dispcnt);
            std::fill(dst, dst + kScreenWidth, kBlack);
        } else if (dispcnt & 0x80) {  // forced blank
            std::fill(dst, dst + kScreenWidth, kWhite);
        } else {
            draw(line, dispcnt);
            drawn = true;
            for (int x = 0; x < kScreenWidth; ++x) dst[x] = lut_[final_[x]];
        }
        if (record_ && !id_) {
            MixLine& l = mix_line_[static_cast<size_t>(line)];
            l.hofs = static_cast<int>(static_cast<int16_t>(r16(0x10) << 7) >> 7);
            l.bright_mode = bright_mode;
            l.factor = factor;
            l.evy = std::min(16, r16(0x54) & 0x1F);
            if (!mixed_) {  // not drawn from layers (or without the 3D frame): the picture as it is
                Mix* m = &mix_[static_cast<size_t>(line) * kScreenWidth];
                for (int x = 0; x < kScreenWidth; ++x) m[x] = Mix{dst[x], 0, kMixBase, 0, 0};
            }
            // The sides of a wide picture: black beside a line not drawn from layers (display off, VRAM or
            // memory display); the colors of a drawn one, see draw().
            if (!side_drawn_) mix_side_[static_cast<size_t>(line)] = Mix{0xFF000000u, 0, kMixBase, 0, 0};
            if (line == recorded_) ++recorded_;
        }
        if (!id_ && enabled) capture(line, dispcnt, drawn);
        // The affine reference points move on by PB/PD each line.
        for (int a = 0; a < 2; ++a) {
            ref_x_[a] += static_cast<int16_t>(r16(0x22 + 0x10 * a));
            ref_y_[a] += static_cast<int16_t>(r16(0x26 + 0x10 * a));
        }
    }

private:
    // 15-bit color to the screen with this master brightness, for every color (made once for each).
    const uint32_t* screen_lut(int bright_mode, int factor) const {
        const bool on = (bright_mode == 1 || bright_mode == 2) && factor;
        std::vector<uint32_t>& t = luts_[on ? static_cast<size_t>((bright_mode - 1) * 16 + factor) : 0];
        if (t.empty()) {
            t.resize(0x8000);
            for (uint32_t c = 0; c < 0x8000; ++c) t[c] = to_screen(static_cast<uint16_t>(c), bright_mode, factor);
        }
        return t.data();
    }
    // The standard BG palette as line entries (color | kOpaque, 0 for transparent), made at most once a line:
    // in 16 palettes of 16 colors (color 0 of each transparent) or as 256 colors.
    const uint16_t* bg_table16() {
        if (!(tables_ & 1)) {
            tables_ |= 1;
            for (uint32_t i = 0; i < 256; ++i) table16_[i] = (i & 15) ? static_cast<uint16_t>(bg_color(i) | kOpaque) : 0;
        }
        return table16_.data();
    }
    const uint16_t* bg_table256() {
        if (!(tables_ & 2)) {
            tables_ |= 2;
            for (uint32_t i = 0; i < 256; ++i) table256_[i] = i ? static_cast<uint16_t>(bg_color(i) | kOpaque) : 0;
        }
        return table256_.data();
    }
    uint16_t r16(uint32_t off) const { return io::reg16(io_ + off); }
    uint32_t r32(uint32_t off) const { return io::reg32(io_ + off); }
    uint16_t bg_color(uint32_t i) const { return le16(&mem.palette[pal_ + 2 * (i & 0xFF)]) & 0x7FFF; }
    uint16_t obj_color(uint32_t i) const { return le16(&mem.palette[pal_ + 0x200 + 2 * (i & 0xFF)]) & 0x7FFF; }
    uint16_t ext_bg_color(int slot, uint32_t i) const { return bg_ext_.read16(slot * 0x2000u + 2 * i) & 0x7FFF; }
    uint16_t ext_obj_color(uint32_t i) const { return obj_ext_.read16(2 * i) & 0x7FFF; }

    void draw(int line, uint32_t dispcnt) {
        tables_ = 0;  // the palette may have changed since the last line
        bg_.load(id_ ? View::BBg : View::ABg);
        obj_.load(id_ ? View::BObj : View::AObj);
        bg_ext_.load(id_ ? View::BBgExtPal : View::ABgExtPal);
        obj_ext_.load(id_ ? View::BObjExtPal : View::AObjExtPal);

        const uint32_t mode = dispcnt & 7;
        const bool bg0_3d = !id_ && (dispcnt & 8);
        std::array<uint16_t, 4> cnt{};
        std::array<bool, 4> on{};
        for (int n = 0; n < 4; ++n) {
            cnt[n] = r16(0x08 + 2 * n);
            BgKind kind = kModes[(id_ && mode > 5) ? 7 : mode][n];  // engine B has modes 0-5 only
            const bool is_3d = n == 0 && !id_ && (dispcnt & 8);  // BG0 of engine A shows the 3D frame
            on[n] = (dispcnt & (0x100u << n)) && (kind != kNone || is_3d);
            if (!on[n]) continue;
            if (is_3d) {
                layer_3d(line);
                continue;
            }
            switch (kind) {
                case kText: text_bg(n, line, dispcnt, cnt[n]); break;
                case kAffine:
                case kExtended:
                case kLarge: affine_bg(n, dispcnt, cnt[n], kind); break;
                default: break;
            }
        }
        objs(line, dispcnt);

        // Windows: which layers (bits 0-4) and whether effects (bit 5) apply at each pixel.
        std::array<uint8_t, kScreenWidth> win;
        if (dispcnt & 0xE000) {
            const uint16_t winin = r16(0x48), winout = r16(0x4A);
            auto inside = [](uint32_t v, int p) {
                const int lo = (v >> 8) & 0xFF, hi = v & 0xFF;
                return lo <= hi ? (p >= lo && p < hi) : (p >= lo || p < hi);
            };
            const bool w0y = (dispcnt & 0x2000) && inside(r16(0x44), line);
            const bool w1y = (dispcnt & 0x4000) && inside(r16(0x46), line);
            const uint16_t w0h = r16(0x40), w1h = r16(0x42);
            for (int x = 0; x < kScreenWidth; ++x) {
                uint8_t m = winout & 0x3F;
                if ((dispcnt & 0x8000) && obj_win_[x]) m = (winout >> 8) & 0x3F;
                if (w1y && inside(w1h, x)) m = (winin >> 8) & 0x3F;
                if (w0y && inside(w0h, x)) m = winin & 0x3F;
                win[x] = m;
            }
        } else {
            win.fill(0x3F);
        }

        // BGs by priority (lower BG number first among equals).
        std::array<std::array<int, 4>, 4> by_prio{};
        std::array<int, 4> count{};
        for (int n = 0; n < 4; ++n)
            if (on[n]) by_prio[cnt[n] & 3][count[cnt[n] & 3]++] = n;
        const bool obj_on = dispcnt & 0x1000;

        const uint16_t bldcnt = r16(0x50), bldalpha = r16(0x52);
        const int effect = (bldcnt >> 6) & 3;
        const int eva = std::min(16, bldalpha & 0x1F), evb = std::min(16, (bldalpha >> 8) & 0x1F);
        const int evy = std::min(16, r16(0x54) & 0x1F);
        const uint16_t backdrop = bg_color(0);

        // The top three layers at each pixel, front first: color (bits 0-14) and layer (bits 16-18), painted
        // from the back (lowest priority) to the front, so that each layer is one pass over the line. For
        // high resolution BG0 (the 3D frame) counts as there wherever its window shows it: the large frame
        // decides later (the Mix records below); the picture of this engine leaves it out again where the
        // small 3D frame has no pixel.
        const bool force0 = record_ && bg0_3d && on[0];
        const uint32_t back = backdrop | (uint32_t{kBackdrop} << 16);
        stack_[0].fill(back);
        stack_[1].fill(back);
        stack_[2].fill(back);
        uint32_t* e0 = stack_[0].data();
        uint32_t* e1 = stack_[1].data();
        uint32_t* e2 = stack_[2].data();
        std::array<uint8_t, kScreenWidth> there;
        std::array<uint32_t, kScreenWidth> value;
        for (int p = 3; p >= 0; --p) {
            for (int k = count[p] - 1; k >= 0; --k) {
                const int n = by_prio[p][k];
                const uint16_t* src = bg_line_[n].data();
                const uint8_t bit = static_cast<uint8_t>(1u << n);
                const uint32_t tag = static_cast<uint32_t>(n) << 16;
                const uint16_t need = n == 0 && force0 ? 0 : kOpaque;
                for (int x = 0; x < kScreenWidth; ++x) {
                    there[x] = static_cast<uint8_t>(int{(win[x] & bit) != 0} & int{(src[x] & need) == need});
                    value[x] = (src[x] & 0x7FFFu) | tag;
                }
                push_layer(e0, e1, e2, there.data(), value.data());
            }
            if (obj_on && (obj_prios_ & (1u << p))) {
                const uint32_t tag = uint32_t{kObj} << 16;
                for (int x = 0; x < kScreenWidth; ++x) {
                    there[x] = static_cast<uint8_t>(int{(win[x] & 0x10) != 0} & int{(obj_line_[x] & kOpaque) != 0} & int{obj_prio_[x] == p});
                    value[x] = (obj_line_[x] & 0x7FFFu) | tag;
                }
                push_layer(e0, e1, e2, there.data(), value.data());
            }
        }

        // The color effects of the top two layers `l0` over `l1` (colors c0, c1) at x.
        // Without 2nd targets and with no effect (or blending, which needs them) nothing changes a color.
        const bool no_effects = !(bldcnt & 0x3F00) && effect <= 1;
        auto effects = [&](int x, uint16_t c0, int l0, uint16_t c1, int l1) -> uint16_t {
            if (no_effects) return c0;
            const bool second_target = bldcnt & (0x100 << l1);
            if (l0 == kBg0 && bg0_3d && second_target) return blend_3d(c0, c1, alpha_3d_[x]);
            if (l0 == kObj && (obj_flags_[x] & (kSemiTransparent | kBitmapObj)) && second_target) {
                if (obj_flags_[x] & kBitmapObj) {
                    const int a = obj_alpha_[x] + 1;
                    return blend_alpha(c0, c1, a, 16 - a);
                }
                return blend_alpha(c0, c1, eva, evb);
            }
            if ((win[x] & 0x20) && (bldcnt & (1 << l0))) {
                if (effect == 1 && second_target) return blend_alpha(c0, c1, eva, evb);
                if (effect == 2) return brighten(c0, evy);
                if (effect == 3) return darken(c0, evy);
            }
            return c0;
        };
        const uint16_t* bg0 = bg_line_[0].data();
        for (int x = 0; x < kScreenWidth; ++x) {
            uint32_t a = e0[x], b = e1[x];
            if (force0 && !(bg0[x] & kOpaque)) {  // no pixel of the small 3D frame: BG0 is not there
                if ((a >> 16) == kBg0) {
                    a = b;
                    b = e2[x];
                } else if ((b >> 16) == kBg0) {
                    b = e2[x];
                }
            }
            final_[x] = effects(x, static_cast<uint16_t>(a & 0x7FFF), static_cast<int>(a >> 16),
                                static_cast<uint16_t>(b & 0x7FFF), static_cast<int>(b >> 16));
        }
        if (record_) {
            // The sides of a wide picture: no 2D layer reaches there, only the 3D frame (BG0) over the
            // backdrop, with the windows' outside, the color effects and the brightness of this line.
            const uint8_t w = (dispcnt & 0xE000) ? r16(0x4A) & 0x3F : 0x3F;
            uint16_t b = backdrop;
            if ((w & 0x20) && (bldcnt & (1 << kBackdrop))) {
                if (effect == 2) b = brighten(b, evy);
                else if (effect == 3) b = darken(b, evy);
            }
            Mix side{lut_[b], 0, kMixBase, 0, 0};
            if (bg0_3d && on[0] && (w & 1)) {
                if (bldcnt & (0x100 << kBackdrop)) {
                    side.mode = kMix3DBlend;
                    side.other = backdrop;
                } else if ((w & 0x20) && (bldcnt & 1) && (effect == 2 || effect == 3)) {
                    side.mode = effect == 2 ? kMix3DBrighten : kMix3DDarken;
                } else {
                    side.mode = kMix3D;
                }
            }
            mix_side_[static_cast<size_t>(line)] = side;
            side_drawn_ = true;
        }
        if (record_ && bg0_3d && on[0]) {
            mixed_ = true;
            const int hofs = static_cast<int>(static_cast<int16_t>(r16(0x10) << 7) >> 7);
            Mix* mix = &mix_[static_cast<size_t>(line) * kScreenWidth];
            for (int x = 0; x < kScreenWidth; ++x) {
                Mix& m = mix[x];
                m = Mix{lut_[final_[x]], 0, kMixBase, 0, 0};
                if (!(win[x] & 1) || static_cast<unsigned>(x + hofs) >= static_cast<unsigned>(kScreenWidth)) continue;
                // The top three layers with the 3D frame counted as there.
                const uint16_t color[3] = {static_cast<uint16_t>(e0[x] & 0x7FFF), static_cast<uint16_t>(e1[x] & 0x7FFF),
                                           static_cast<uint16_t>(e2[x] & 0x7FFF)};
                const int layer[3] = {static_cast<int>(e0[x] >> 16), static_cast<int>(e1[x] >> 16), static_cast<int>(e2[x] >> 16)};
                const int pos = layer[0] == kBg0 ? 0 : layer[1] == kBg0 ? 1 : 2;
                if (pos == 2) continue;  // two layers above it: never seen, `base` as drawn
                // Without a 3D pixel here: the other two layers (the 3D frame is not on top of them).
                const int al[2] = {layer[pos == 0 ? 1 : 0], layer[2]};
                const uint16_t ac[2] = {color[pos == 0 ? 1 : 0], color[2]};
                m.base = lut_[effects(x, ac[0], al[0], ac[1], al[1])];
                if (pos == 0) {  // the 3D pixel on top
                    if (bldcnt & (0x100 << layer[1])) {
                        m.mode = kMix3DBlend;
                        m.other = color[1];
                    } else if ((win[x] & 0x20) && (bldcnt & 1) && (effect == 2 || effect == 3)) {
                        m.mode = effect == 2 ? kMix3DBrighten : kMix3DDarken;
                    } else {
                        m.mode = kMix3D;
                    }
                } else {  // a layer on top of it
                    const int top = layer[0];
                    const uint16_t c0 = color[0];
                    const bool st = bldcnt & 0x100;
                    m.other = c0;
                    m.mode = kMixConst;
                    if (top == kObj && (obj_flags_[x] & (kSemiTransparent | kBitmapObj)) && st) {
                        m.mode = kMixOver3D;
                        const int a = obj_alpha_[x] + 1;
                        m.wa = static_cast<uint8_t>((obj_flags_[x] & kBitmapObj) ? a : eva);
                        m.wb = static_cast<uint8_t>((obj_flags_[x] & kBitmapObj) ? 16 - a : evb);
                    } else if ((win[x] & 0x20) && (bldcnt & (1 << top))) {
                        if (effect == 1 && st) {
                            m.mode = kMixOver3D;
                            m.wa = static_cast<uint8_t>(eva);
                            m.wb = static_cast<uint8_t>(evb);
                        } else if (effect == 2) {
                            m.other = brighten(c0, evy);
                        } else if (effect == 3) {
                            m.other = darken(c0, evy);
                        }
                    }
                }
            }
        }
    }

    // The 3D frame as BG0, scrolled horizontally by BG0HOFS (-256..255).
    void layer_3d(int line) {
        auto& dst = bg_line_[0];
        const uint32_t* src = gpu3d_line_for_2d(line);
        const int hofs = static_cast<int>(static_cast<int16_t>(r16(0x10) << 7) >> 7);
        if (!src) {  // the window shows the large frame: the 3D is mixed in there (compose), not here
            std::fill(dst.begin(), dst.end(), static_cast<uint16_t>(0));
            std::fill(std::begin(alpha_3d_), std::end(alpha_3d_), static_cast<uint8_t>(0));
            return;
        }
        for (int x = 0; x < kScreenWidth; ++x) {
            const int sx = x + hofs;
            const uint32_t c = (sx >= 0 && sx < kScreenWidth) ? src[sx] : 0;
            dst[x] = c ? static_cast<uint16_t>(rgb15_from_3d(c) | kOpaque) : 0;
            alpha_3d_[x] = static_cast<uint8_t>(std::min<uint32_t>(c >> 24, 31));
        }
    }

    // Display capture (DISPCAPCNT): one line of source A (the engine's picture or the 3D frame) and/or
    // source B (a VRAM bank), blended, into a VRAM bank. Runs from line 0 while the enable bit is set and
    // clears it at the end, as the hardware does.
    void capture(int line, uint32_t dispcnt, bool drawn) {
        uint32_t cap = r32(0x64);
        if (line == 0) capturing_ = cap & 0x80000000u;
        if (!capturing_) return;
        const uint32_t size = (cap >> 20) & 3;
        const int width = size == 0 ? 128 : 256;
        const int height = size == 0 ? 128 : size == 1 ? 64 : size == 2 ? 128 : 192;
        if (line >= height) return;
        const uint32_t source = (cap >> 29) & 3;
        std::array<uint16_t, kScreenWidth> a{}, b{};
        if (source != 1) {
            if (cap & (1u << 24)) {
                const uint32_t* src = gpu3d_line(line);
                for (int x = 0; x < width; ++x) a[x] = src[x] ? static_cast<uint16_t>(rgb15_from_3d(src[x]) | 0x8000) : 0;
            } else {
                if (!drawn) draw(line, dispcnt);
                for (int x = 0; x < width; ++x) a[x] = final_[x] | 0x8000;
            }
        }
        if (source != 0) {
            if (cap & (1u << 25)) {
                log_once("display capture from main memory is not emulated", cap);
            } else {
                const std::vector<uint8_t>& bank = mem.vram[(dispcnt >> 18) & 3];
                const uint32_t base = ((cap >> 26) & 3) * 0x8000u + static_cast<uint32_t>(line) * kScreenWidth * 2;
                for (int x = 0; x < width; ++x) b[x] = le16(&bank[(base + static_cast<uint32_t>(x) * 2) & 0x1FFFF]);
            }
        }
        const uint32_t dst_bank = (cap >> 16) & 3;
        // The hardware writes only to a bank mapped to the CPU (LCDC); otherwise nothing is captured.
        const bool writable = (mem.vramcnt[dst_bank] & 0x87) == 0x80;
        std::vector<uint8_t>& dst = mem.vram[dst_bank];
        const uint32_t dst_base = ((cap >> 18) & 3) * 0x8000u + static_cast<uint32_t>(line * width) * 2;
        const int eva = std::min<int>(16, cap & 31), evb = std::min<int>(16, (cap >> 8) & 31);
        for (int x = 0; x < width && writable; ++x) {
            uint16_t c;
            if (source == 0) {
                c = a[x];
            } else if (source == 1) {
                c = b[x];
            } else {
                const int aa = (a[x] >> 15) * eva, ab = (b[x] >> 15) * evb;
                c = 0;
                for (int s = 0; s < 15; s += 5)
                    c |= static_cast<uint16_t>(std::min(31, (((a[x] >> s) & 31) * aa + ((b[x] >> s) & 31) * ab) >> 4) << s);
                if (aa || ab) c |= 0x8000;
            }
            const uint32_t o = (dst_base + static_cast<uint32_t>(x) * 2) & 0x1FFFF;
            dst[o] = static_cast<uint8_t>(c);
            dst[o + 1] = static_cast<uint8_t>(c >> 8);
        }
        if (line == height - 1) {
            capturing_ = false;
            io::set_reg32(0x64, cap & ~0x80000000u);
            ++capture_stats.captures;
            if (!writable) ++capture_stats.not_lcdc;
        }
    }

    void text_bg(int n, int line, uint32_t dispcnt, uint16_t cnt) {
        auto& dst = bg_line_[n];
        const uint32_t hofs = r16(0x10 + 4 * n) & 0x1FF, vofs = r16(0x12 + 4 * n) & 0x1FF;
        const unsigned size = cnt >> 14;
        const uint32_t wmask = (size & 1) ? 511 : 255, hmask = (size & 2) ? 511 : 255;
        uint32_t char_base = ((cnt >> 2) & 0xF) * 0x4000u, screen_base = ((cnt >> 8) & 0x1F) * 0x800u;
        if (!id_) {
            char_base += ((dispcnt >> 24) & 7) * 0x10000u;
            screen_base += ((dispcnt >> 27) & 7) * 0x10000u;
        }
        const bool c256 = cnt & 0x80;
        const bool ext = c256 && (dispcnt & (1u << 30));
        const int slot = (n < 2 && (cnt & 0x2000)) ? n + 2 : n;
        const uint32_t y = (static_cast<uint32_t>(line) + vofs) & hmask;
        const uint32_t ty = y >> 3;
        // The colors as line entries (0: transparent): 16 palettes of 16, or 256 colors.
        const uint16_t* tab = c256 ? (ext ? nullptr : bg_table256()) : bg_table16();
        // Whole tiles from the one at x 0 into `tmp`, then the 256 pixels from where x 0 is in that tile:
        // for each tile its map entry and its row of pixels (4 bytes or 8) read once.
        std::array<uint16_t, kScreenWidth + 8> tmp;
        const uint32_t px0 = hofs & wmask, tiles = wmask >> 3;
        uint32_t tx = px0 >> 3;
        for (int t = 0; t < 33; ++t, tx = (tx + 1) & tiles) {
            uint32_t block = tx >> 5;
            if (ty >= 32) block += size == 3 ? 2 : 1;
            const uint16_t e = bg_.read16(screen_base + block * 0x800 + ((ty & 31) * 32 + (tx & 31)) * 2);
            const uint32_t fy = (e & 0x800) ? 7 - (y & 7) : (y & 7);
            const uint32_t tile = e & 0x3FF;
            uint16_t* d = &tmp[static_cast<size_t>(t) * 8];
            if (!c256) {
                const uint32_t base = char_base + tile * 32 + fy * 4;
                uint32_t w;  // 8 pixels of 4 bits, the leftmost lowest
                if (const uint8_t* p = bg_.span(base)) w = p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
                else w = bg_.read8(base) | (bg_.read8(base + 1) << 8) | (bg_.read8(base + 2) << 16) | (static_cast<uint32_t>(bg_.read8(base + 3)) << 24);
                const uint16_t* pt = tab + (e >> 12) * 16;
                if (e & 0x400) {
                    for (int i = 0; i < 8; ++i) d[i] = pt[(w >> (28 - 4 * i)) & 15];
                } else {
                    for (int i = 0; i < 8; ++i) d[i] = pt[(w >> (4 * i)) & 15];
                }
                continue;
            }
            const uint32_t base = char_base + tile * 64 + fy * 8;
            uint8_t row[8];
            if (const uint8_t* p = bg_.span(base)) std::copy(p, p + 8, row);
            else for (int i = 0; i < 8; ++i) row[i] = bg_.read8(base + i);
            if (e & 0x400) std::reverse(row, row + 8);
            if (tab) {
                for (int i = 0; i < 8; ++i) d[i] = tab[row[i]];
                continue;
            }
            // An extended palette: 16 of 256 colors in the slot.
            const uint8_t* pal = bg_ext_.span(slot * 0x2000u + (e >> 12) * 512u);
            for (int i = 0; i < 8; ++i) {
                const uint8_t idx = row[i];
                d[i] = !idx ? 0
                       : pal ? static_cast<uint16_t>((le16(pal + 2 * idx) & 0x7FFF) | kOpaque)
                             : static_cast<uint16_t>(ext_bg_color(slot, (e >> 12) * 256u + idx) | kOpaque);
            }
        }
        std::copy(tmp.begin() + (px0 & 7), tmp.begin() + (px0 & 7) + kScreenWidth, dst.begin());
    }

    void affine_bg(int n, uint32_t dispcnt, uint16_t cnt, BgKind kind) {
        auto& dst = bg_line_[n];
        const int a = n - 2;
        const int32_t pa = static_cast<int16_t>(r16(0x20 + 0x10 * a)), pc = static_cast<int16_t>(r16(0x24 + 0x10 * a));
        const unsigned size = cnt >> 14;
        const bool wrap = cnt & 0x2000;
        uint32_t char_base = ((cnt >> 2) & 0xF) * 0x4000u, screen_base = ((cnt >> 8) & 0x1F) * 0x800u;
        if (!id_) {
            char_base += ((dispcnt >> 24) & 7) * 0x10000u;
            screen_base += ((dispcnt >> 27) & 7) * 0x10000u;
        }
        enum { kMap8, kMap16, kBitmap256, kBitmapDirect } form = kMap8;
        int w = 128 << size, h = 128 << size;
        uint32_t bitmap_base = ((cnt >> 8) & 0x1F) * 0x4000u;
        if (kind == kExtended) {
            if (!(cnt & 0x80)) {
                form = kMap16;
            } else {
                form = (cnt & 4) ? kBitmapDirect : kBitmap256;
                static constexpr int kW[4] = {128, 256, 512, 512}, kH[4] = {128, 256, 256, 512};
                w = kW[size];
                h = kH[size];
            }
        } else if (kind == kLarge) {
            form = kBitmap256;
            w = (size & 1) ? 1024 : 512;
            h = (size & 1) ? 512 : 1024;
            bitmap_base = 0;
        }
        const bool ext = dispcnt & (1u << 30);
        int32_t sx = ref_x_[a], sy = ref_y_[a];
        for (int x = 0; x < kScreenWidth; ++x, sx += pa, sy += pc) {
            int32_t px = sx >> 8, py = sy >> 8;
            if (wrap) {
                px &= w - 1;
                py &= h - 1;
            } else if (px < 0 || py < 0 || px >= w || py >= h) {
                dst[x] = 0;
                continue;
            }
            const uint32_t ux = static_cast<uint32_t>(px), uy = static_cast<uint32_t>(py);
            switch (form) {
                case kMap8: {
                    const uint8_t tile = bg_.read8(screen_base + (uy >> 3) * static_cast<uint32_t>(w >> 3) + (ux >> 3));
                    const uint8_t idx = bg_.read8(char_base + tile * 64u + (uy & 7) * 8 + (ux & 7));
                    dst[x] = idx ? (bg_color(idx) | kOpaque) : 0;
                    break;
                }
                case kMap16: {
                    const uint16_t e = bg_.read16(screen_base + ((uy >> 3) * static_cast<uint32_t>(w >> 3) + (ux >> 3)) * 2);
                    uint32_t fx = ux & 7, fy = uy & 7;
                    if (e & 0x400) fx = 7 - fx;
                    if (e & 0x800) fy = 7 - fy;
                    const uint8_t idx = bg_.read8(char_base + (e & 0x3FFu) * 64 + fy * 8 + fx);
                    dst[x] = idx ? ((ext ? ext_bg_color(n, (e >> 12) * 256u + idx) : bg_color(idx)) | kOpaque) : 0;
                    break;
                }
                case kBitmap256: {
                    const uint8_t idx = bg_.read8(bitmap_base + uy * static_cast<uint32_t>(w) + ux);
                    dst[x] = idx ? (bg_color(idx) | kOpaque) : 0;
                    break;
                }
                case kBitmapDirect: {
                    const uint16_t c = bg_.read16(bitmap_base + (uy * static_cast<uint32_t>(w) + ux) * 2);
                    dst[x] = (c & 0x8000) ? c : 0;
                    break;
                }
            }
        }
    }

    void objs(int line, uint32_t dispcnt) {
        obj_line_.fill(0);
        obj_win_.fill(false);
        obj_flags_.fill(0);
        obj_prios_ = 0;
        if (!(dispcnt & 0x9000)) return;  // neither OBJs nor the OBJ window
        static constexpr int kW[3][4] = {{8, 16, 32, 64}, {16, 32, 32, 64}, {8, 8, 16, 32}};
        static constexpr int kH[3][4] = {{8, 16, 32, 64}, {8, 8, 16, 32}, {16, 32, 32, 64}};
        const bool one_d = dispcnt & 0x10;
        const uint32_t tile_step = 32u << ((dispcnt >> 20) & 3);
        const bool ext = dispcnt & (1u << 31);
        for (int i = 0; i < 128; ++i) {
            const uint8_t* o = &mem.oam[oam_ + 8 * i];
            const uint16_t a0 = le16(o), a1 = le16(o + 2), a2 = le16(o + 4);
            const bool affine = a0 & 0x100;
            if (!affine && (a0 & 0x200)) continue;  // disabled
            const int shape = a0 >> 14, sz = a1 >> 14;
            if (shape == 3) continue;
            const int mode = (a0 >> 10) & 3;
            const int w = kW[shape][sz], h = kH[shape][sz];
            const bool dbl = affine && (a0 & 0x200);
            const int bw = dbl ? 2 * w : w, bh = dbl ? 2 * h : h;
            const int dy = (line - (a0 & 0xFF)) & 0xFF;
            if (dy >= bh) continue;
            int x0 = a1 & 0x1FF;
            if (x0 >= 256) x0 -= 512;
            const uint8_t prio = static_cast<uint8_t>((a2 >> 10) & 3);
            const uint32_t tile = a2 & 0x3FF;
            int32_t pa = 0x100, pb = 0, pc = 0, pd = 0x100;
            if (affine) {
                const uint32_t p = oam_ + ((a1 >> 9) & 31) * 32u;
                pa = static_cast<int16_t>(le16(&mem.oam[p + 6]));
                pb = static_cast<int16_t>(le16(&mem.oam[p + 14]));
                pc = static_cast<int16_t>(le16(&mem.oam[p + 22]));
                pd = static_cast<int16_t>(le16(&mem.oam[p + 30]));
            }
            const bool c256 = a0 & 0x2000;
            const uint8_t base_flags = mode == 1 ? kSemiTransparent : 0;
            // A pixel of this OBJ at screen x `sx` (lower OAM index wins among equal priorities).
            auto put = [&](int sx, uint16_t color, uint8_t flags) {
                if (mode == 2) {
                    obj_win_[sx] = true;
                    return;
                }
                if ((obj_line_[sx] & kOpaque) && obj_prio_[sx] <= prio) return;
                obj_line_[sx] = color | kOpaque;
                obj_prio_[sx] = prio;
                obj_prios_ |= static_cast<uint8_t>(1u << prio);
                obj_flags_[sx] = flags;
                obj_alpha_[sx] = static_cast<uint8_t>(a2 >> 12);
            };
            if (!affine && mode != 3) {  // the common case: one tile row at a time
                if (x0 + w <= 0) continue;
                const uint32_t ty = static_cast<uint32_t>((a1 & 0x2000) ? h - 1 - dy : dy);
                const uint32_t row = ty & 7, tile_y = ty >> 3;
                const bool flip_h = a1 & 0x1000;
                for (int tcol = 0; tcol < w / 8; ++tcol) {
                    const int left = x0 + tcol * 8;
                    if (left >= kScreenWidth) break;
                    if (left + 8 <= 0) continue;
                    const uint32_t tile_x = static_cast<uint32_t>(flip_h ? w / 8 - 1 - tcol : tcol);
                    uint8_t px[8];
                    if (c256) {
                        const uint32_t addr = (one_d ? tile * tile_step + (tile_y * (w >> 3) + tile_x) * 64
                                                     : (tile & ~1u) * 32 + tile_y * 1024 + tile_x * 64) + row * 8;
                        for (int i = 0; i < 8; ++i) px[i] = obj_.read8(addr + i);
                    } else {
                        const uint32_t addr = (one_d ? tile * tile_step + (tile_y * (w >> 3) + tile_x) * 32
                                                     : tile * 32 + tile_y * 1024 + tile_x * 32) + row * 4;
                        for (int i = 0; i < 4; ++i) {
                            const uint8_t v = obj_.read8(addr + i);
                            px[2 * i] = v & 0xF;
                            px[2 * i + 1] = v >> 4;
                        }
                    }
                    for (int i = 0; i < 8; ++i) {
                        const int sx = left + i;
                        if (sx < 0 || sx >= kScreenWidth) continue;
                        const uint8_t idx = px[flip_h ? 7 - i : i];
                        if (!idx) continue;
                        const uint16_t color = !c256 ? obj_color((a2 >> 12) * 16u + idx)
                                               : ext ? ext_obj_color((a2 >> 12) * 256u + idx)
                                                     : obj_color(idx);
                        put(sx, color, base_flags);
                    }
                }
                continue;
            }
            for (int bx = 0; bx < bw; ++bx) {
                const int sx = x0 + bx;
                if (sx < 0 || sx >= kScreenWidth) continue;
                int tx, ty;
                if (affine) {
                    const int cx = bx - bw / 2, cy = dy - bh / 2;
                    tx = ((pa * cx + pb * cy) >> 8) + w / 2;
                    ty = ((pc * cx + pd * cy) >> 8) + h / 2;
                    if (tx < 0 || ty < 0 || tx >= w || ty >= h) continue;
                } else {
                    tx = (a1 & 0x1000) ? w - 1 - bx : bx;
                    ty = (a1 & 0x2000) ? h - 1 - dy : dy;
                }
                uint16_t color;
                uint8_t flags = base_flags;
                if (mode == 3) {  // bitmap OBJ: direct color, alpha in attribute 2
                    if (!(a2 >> 12)) continue;
                    uint32_t addr;
                    if (dispcnt & 0x40) {
                        addr = tile * (128u << ((dispcnt >> 22) & 1)) + static_cast<uint32_t>(ty * w + tx) * 2;
                    } else {
                        const uint32_t m = (dispcnt & 0x20) ? 0x1F : 0x0F, width = (dispcnt & 0x20) ? 256 : 128;
                        addr = (tile & m) * 0x10 + (tile & ~m) * 0x80 + (static_cast<uint32_t>(ty) * width + tx) * 2;
                    }
                    const uint16_t c = obj_.read16(addr);
                    if (!(c & 0x8000)) continue;
                    color = c & 0x7FFF;
                    flags = kBitmapObj;
                } else {
                    const uint32_t row = static_cast<uint32_t>(ty) & 7, col = static_cast<uint32_t>(tx) & 7;
                    const uint32_t tile_x = static_cast<uint32_t>(tx) >> 3, tile_y = static_cast<uint32_t>(ty) >> 3;
                    uint8_t idx;
                    if (c256) {
                        const uint32_t addr = one_d ? tile * tile_step + (tile_y * (w >> 3) + tile_x) * 64
                                                    : (tile & ~1u) * 32 + tile_y * 1024 + tile_x * 64;
                        idx = obj_.read8(addr + row * 8 + col);
                        if (!idx) continue;
                        color = ext ? ext_obj_color((a2 >> 12) * 256u + idx) : obj_color(idx);
                    } else {
                        const uint32_t addr = one_d ? tile * tile_step + (tile_y * (w >> 3) + tile_x) * 32
                                                    : tile * 32 + tile_y * 1024 + tile_x * 32;
                        const uint8_t b = obj_.read8(addr + row * 4 + col / 2);
                        idx = (col & 1) ? (b >> 4) : (b & 0xF);
                        if (!idx) continue;
                        color = obj_color((a2 >> 12) * 16u + idx);
                    }
                }
                put(sx, color, flags);
            }
        }
    }

    int id_;
    uint32_t io_, pal_, oam_;
    ScreenBuffer out_{};
    std::array<bool, 2> reload_{true, true};
    std::array<int32_t, 2> ref_x_{}, ref_y_{};
    ViewReader bg_, obj_, bg_ext_, obj_ext_;
    std::array<std::array<uint16_t, kScreenWidth>, 4> bg_line_{};
    std::array<uint16_t, kScreenWidth> obj_line_{}, final_{};
    std::array<std::array<uint32_t, kScreenWidth>, 3> stack_{};  // draw(): the top three layers per pixel
    uint8_t obj_prios_ = 0;  // the priorities of this line's OBJ pixels (bits 0-3)
    std::array<uint16_t, 256> table16_{}, table256_{};
    uint8_t tables_ = 0;     // which of them are made for this line (bg_table16, bg_table256)
    std::array<uint8_t, kScreenWidth> obj_prio_{}, obj_flags_{}, obj_alpha_{};
    std::array<bool, kScreenWidth> obj_win_{};
    std::array<uint8_t, kScreenWidth> alpha_3d_{};
    bool capturing_ = false;
    mutable std::array<std::vector<uint32_t>, 33> luts_;  // screen_lut: none, brighter 1-16, darker 1-16
    const uint32_t* lut_ = nullptr;                      // this line's
    // High resolution (engine A): per pixel and line how the 3D frame enters the picture.
    bool record_ = false, record_always_ = false, mixed_ = false, side_drawn_ = false;
    int recorded_ = 0;
    std::vector<Mix> mix_ = std::vector<Mix>(kScreenWidth * kScreenHeight);
    std::array<MixLine, kScreenHeight> mix_line_{};
    std::array<Mix, kScreenHeight> mix_side_{};  // the sides of a wide picture, per line
};

Engine engines[2] = {Engine(0), Engine(1)};
double compose_ms = 0;  // spent in compose at the VBlanks, in all

}  // namespace

void gpu2d_reset() {
    for (Engine& e : engines) e.reset();
    screens.top.fill(kBlack);
    screens.bottom.fill(kBlack);
    screens.frame = 0;
    previous_screens = screens;
    capture_stats = {};
}

void gpu2d_render_line(int line) {
    if (line < 0 || line >= kScreenHeight) return;
    engines[0].render_line(line);
    engines[1].render_line(line);
}

void gpu2d_vblank() {
    previous_screens = screens;
    const bool a_on_top = io::reg32(0x304) & 0x8000;
    screens.top = engines[a_on_top ? 0 : 1].output();
    screens.bottom = engines[a_on_top ? 1 : 0].output();
    screens.frame = display.frames;
    screens.a_top = a_on_top;
    // Engine A's picture with the large 3D frame that was shown in it (drawn at the VBlank before).
    hires_screen.scale = 0;
    if (engines[0].recorded() && gpu3d_hires_active()) {
        int scale = 0, width = 256;
        if (const uint32_t* frame3d = gpu3d_hires_frame(scale, width)) {
            const auto t0 = std::chrono::steady_clock::now();
            engines[0].compose(frame3d, scale, width, hires_screen.pixels);
            compose_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            hires_screen.scale = scale;
            hires_screen.width = width;
            hires_screen.top = a_on_top;
            hires_screen.frame = display.frames;
        }
    }
    // The top view's frame, from the 3D engine's 6-bit colors with their alpha over the background.
    top_screen.scale = 0;
    int top_scale = 0;
    if (const uint32_t* top = gpu3d_top_view() ? gpu3d_top_frame(top_scale) : nullptr) {
        const size_t n = static_cast<size_t>(256 * top_scale) * 192 * top_scale;
        top_screen.pixels.resize(n);
        constexpr uint32_t br = (kTopBackground >> 16) & 255, bg = (kTopBackground >> 8) & 255, bb = kTopBackground & 255;
        for (size_t i = 0; i < n; ++i) {
            const uint32_t p = top[i];
            if (p == 0) {
                top_screen.pixels[i] = kTopBackground;
                continue;
            }
            const uint32_t a = (p >> 24) & 31;
            auto ch = [&](uint32_t c6, uint32_t back) {
                const uint32_t c = (c6 << 2) | (c6 >> 4);
                return (c * a + back * (31 - a) + 15) / 31;
            };
            top_screen.pixels[i] = 0xFF000000u | (ch(p & 63, br) << 16) | (ch((p >> 8) & 63, bg) << 8) | ch((p >> 16) & 63, bb);
        }
        top_screen.scale = top_scale;
        top_screen.frame = display.frames;
    }
}

double gpu2d_hires_compose_ms() { return compose_ms; }

void gpu2d_compose_hires(const uint32_t* frame3d, int scale, int width, std::vector<uint32_t>& out) {
    engines[0].compose(frame3d, scale, width, out);
}

void gpu2d_record_hires(bool always) { engines[0].record_always(always); }

void gpu2d_affine_written(int engine, int bg) { engines[engine & 1].reload(bg); }

const ScreenBuffer& gpu2d_engine_output(int engine) { return engines[engine & 1].output(); }

}  // namespace ds
