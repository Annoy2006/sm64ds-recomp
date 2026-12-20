#include "gpu2d.hpp"

#include <algorithm>
#include <vector>

#include "hw.hpp"
#include "io.hpp"
#include "log.hpp"
#include "memory.hpp"

namespace ds {

Screens screens;

namespace {

constexpr uint16_t kOpaque = 0x8000;  // in line buffers: bits 0-14 color, bit 15 pixel present
constexpr uint32_t kWhite = 0xFFFFFFFFu, kBlack = 0xFF000000u;

enum Layer { kBg0, kBg1, kBg2, kBg3, kObj, kBackdrop };
enum ObjFlag : uint8_t { kSemiTransparent = 1, kBitmapObj = 2 };

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

// Reads of a VRAM view. Slots backed by exactly one bank are read through a pointer; the others (none or
// several banks, ORed) take the slow path. The pointers are taken again when the VRAM mapping changed.
struct ViewReader {
    View view = View::ABg;
    uint32_t mask = 0;
    unsigned shift = 14;
    uint32_t generation = 0;
    bool loaded = false;
    std::array<const uint8_t*, 64> slots{};

    void load(View v) {
        if (loaded && view == v && generation == mem.view_generation) return;
        loaded = true;
        generation = mem.view_generation;
        view = v;
        const ViewInfo& info = view_info(v);
        mask = info.size - 1;
        shift = info.slot_shift;
        for (uint32_t i = 0; i < (info.size >> shift) && i < slots.size(); ++i) slots[i] = view_pointer(v, i << shift);
    }
    uint8_t read8(uint32_t off) const {
        off &= mask;
        const uint8_t* p = slots[off >> shift];
        return p ? p[off & ((1u << shift) - 1)] : view_read8(view, off);
    }
    uint16_t read16(uint32_t off) const {
        off &= mask & ~1u;
        const uint8_t* p = slots[off >> shift];
        return p ? le16(p + (off & ((1u << shift) - 1))) : view_read16(view, off);
    }
};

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

class Engine {
public:
    Engine(int id) : id_(id), io_(id ? 0x1000u : 0u), pal_(id ? 0x400u : 0u), oam_(id ? 0x400u : 0u) {}

    void reset() {
        out_.fill(kBlack);
        bg_.loaded = obj_.loaded = bg_ext_.loaded = obj_ext_.loaded = false;
        lut_key_ = -1;
        reload_ = {true, true};
        ref_x_ = ref_y_ = {};
    }
    void reload(int bg) { reload_[bg - 2] = true; }
    const ScreenBuffer& output() const { return out_; }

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
        const int lut_key = (bright_mode == 1 || bright_mode == 2) && factor ? bright_mode * 32 + factor : 0;
        if (lut_key != lut_key_) {  // 15-bit color to the screen with this brightness, for every color
            lut_key_ = lut_key;
            for (uint32_t c = 0; c < 0x8000; ++c) lut_[c] = to_screen(static_cast<uint16_t>(c), bright_mode, factor);
        }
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
            for (int x = 0; x < kScreenWidth; ++x) dst[x] = lut_[final_[x]];
        }
        // The affine reference points move on by PB/PD each line.
        for (int a = 0; a < 2; ++a) {
            ref_x_[a] += static_cast<int16_t>(r16(0x22 + 0x10 * a));
            ref_y_[a] += static_cast<int16_t>(r16(0x26 + 0x10 * a));
        }
    }

private:
    uint16_t r16(uint32_t off) const { return io::reg16(io_ + off); }
    uint32_t r32(uint32_t off) const { return io::reg32(io_ + off); }
    uint16_t bg_color(uint32_t i) const { return le16(&mem.palette[pal_ + 2 * (i & 0xFF)]) & 0x7FFF; }
    uint16_t obj_color(uint32_t i) const { return le16(&mem.palette[pal_ + 0x200 + 2 * (i & 0xFF)]) & 0x7FFF; }
    uint16_t ext_bg_color(int slot, uint32_t i) const { return bg_ext_.read16(slot * 0x2000u + 2 * i) & 0x7FFF; }
    uint16_t ext_obj_color(uint32_t i) const { return obj_ext_.read16(2 * i) & 0x7FFF; }

    void draw(int line, uint32_t dispcnt) {
        bg_.load(id_ ? View::BBg : View::ABg);
        obj_.load(id_ ? View::BObj : View::AObj);
        bg_ext_.load(id_ ? View::BBgExtPal : View::ABgExtPal);
        obj_ext_.load(id_ ? View::BObjExtPal : View::AObjExtPal);

        const uint32_t mode = dispcnt & 7;
        std::array<uint16_t, 4> cnt{};
        std::array<bool, 4> on{};
        for (int n = 0; n < 4; ++n) {
            cnt[n] = r16(0x08 + 2 * n);
            BgKind kind = kModes[(id_ && mode > 5) ? 7 : mode][n];  // engine B has modes 0-5 only
            if (n == 0 && !id_ && (dispcnt & 8)) kind = kNone;  // the 3D layer: not rendered yet
            on[n] = (dispcnt & (0x100u << n)) && kind != kNone;
            if (!on[n]) continue;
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

        for (int x = 0; x < kScreenWidth; ++x) {
            uint16_t color[2] = {backdrop, backdrop};
            int layer[2] = {kBackdrop, kBackdrop};
            int found = 0;
            for (int p = 0; p < 4 && found < 2; ++p) {
                if (obj_on && (win[x] & 0x10) && (obj_line_[x] & kOpaque) && obj_prio_[x] == p) {
                    color[found] = obj_line_[x] & 0x7FFF;
                    layer[found++] = kObj;
                }
                for (int k = 0; k < count[p] && found < 2; ++k) {
                    const int n = by_prio[p][k];
                    if ((win[x] & (1 << n)) && (bg_line_[n][x] & kOpaque)) {
                        color[found] = bg_line_[n][x] & 0x7FFF;
                        layer[found++] = n;
                    }
                }
            }
            uint16_t c = color[0];
            const bool second_target = bldcnt & (0x100 << layer[1]);
            if (layer[0] == kObj && (obj_flags_[x] & (kSemiTransparent | kBitmapObj)) && second_target) {
                if (obj_flags_[x] & kBitmapObj) {
                    const int a = obj_alpha_[x] + 1;
                    c = blend_alpha(color[0], color[1], a, 16 - a);
                } else {
                    c = blend_alpha(color[0], color[1], eva, evb);
                }
            } else if ((win[x] & 0x20) && (bldcnt & (1 << layer[0]))) {
                if (effect == 1 && second_target) c = blend_alpha(color[0], color[1], eva, evb);
                else if (effect == 2) c = brighten(c, evy);
                else if (effect == 3) c = darken(c, evy);
            }
            final_[x] = c;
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
        // One tile at a time: its map entry and its row of pixels (8 bytes or 4) read once.
        for (int x = 0; x < kScreenWidth;) {
            const uint32_t px = (static_cast<uint32_t>(x) + hofs) & wmask;
            const uint32_t tx = px >> 3;
            uint32_t block = tx >> 5;
            if (ty >= 32) block += size == 3 ? 2 : 1;
            const uint16_t e = bg_.read16(screen_base + block * 0x800 + ((ty & 31) * 32 + (tx & 31)) * 2);
            const uint32_t fy = (e & 0x800) ? 7 - (y & 7) : (y & 7);
            const uint32_t tile = e & 0x3FF;
            uint8_t row[8];
            if (c256) {
                const uint32_t base = char_base + tile * 64 + fy * 8;
                for (int i = 0; i < 8; ++i) row[i] = bg_.read8(base + i);
            } else {
                const uint32_t base = char_base + tile * 32 + fy * 4;
                for (int i = 0; i < 4; ++i) {
                    const uint8_t b = bg_.read8(base + i);
                    row[2 * i] = b & 0xF;
                    row[2 * i + 1] = b >> 4;
                }
            }
            const uint32_t pal = c256 ? (e >> 12) * 256u : (e >> 12) * 16u;
            for (uint32_t fx0 = px & 7; fx0 < 8 && x < kScreenWidth; ++fx0, ++x) {
                const uint8_t idx = row[(e & 0x400) ? 7 - fx0 : fx0];
                if (!idx) dst[x] = 0;
                else if (!c256) dst[x] = bg_color(pal + idx) | kOpaque;
                else dst[x] = (ext ? ext_bg_color(slot, pal + idx) : bg_color(idx)) | kOpaque;
            }
        }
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
    std::array<uint8_t, kScreenWidth> obj_prio_{}, obj_flags_{}, obj_alpha_{};
    std::array<bool, kScreenWidth> obj_win_{};
    std::vector<uint32_t> lut_ = std::vector<uint32_t>(0x8000);
    int lut_key_ = -1;
};

Engine engines[2] = {Engine(0), Engine(1)};

}  // namespace

void gpu2d_reset() {
    for (Engine& e : engines) e.reset();
    screens.top.fill(kBlack);
    screens.bottom.fill(kBlack);
    screens.frame = 0;
}

void gpu2d_render_line(int line) {
    if (line < 0 || line >= kScreenHeight) return;
    engines[0].render_line(line);
    engines[1].render_line(line);
}

void gpu2d_vblank() {
    const bool a_on_top = io::reg32(0x304) & 0x8000;
    screens.top = engines[a_on_top ? 0 : 1].output();
    screens.bottom = engines[a_on_top ? 1 : 0].output();
    screens.frame = display.frames;
}

void gpu2d_affine_written(int engine, int bg) { engines[engine & 1].reload(bg); }

const ScreenBuffer& gpu2d_engine_output(int engine) { return engines[engine & 1].output(); }

}  // namespace ds
