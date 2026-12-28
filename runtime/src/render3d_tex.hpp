// Texture decoding of the DS's 3D engine, shared by the renderers (render3d.cpp on the processor,
// render3d_gl.cpp on the graphics card): VRAM views as the hardware reads them, the seven texture
// formats (GBATEK "DS 3D Texture Formats", "DS 3D Texture Coordinates") and a cache of decoded textures.
#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <vector>

#include "texture_pack.hpp"

namespace ds::tex3d {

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

inline uint32_t expand6(uint32_t c5) { return c5 ? c5 * 2 + 1 : 0; }

inline uint32_t rgb6(uint16_t c) { return expand6(c & 31) | (expand6((c >> 5) & 31) << 8) | (expand6((c >> 10) & 31) << 16); }

inline uint32_t expand_depth(uint32_t d15) { return d15 * 0x200 + ((d15 + 1) / 0x8000) * 0x1FF; }

inline uint16_t mix5(uint16_t a, uint16_t b, int wa, int wb) {  // per channel (a * wa + b * wb) / (wa + wb)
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
    const uint32_t* texels = nullptr;  // decoded (TexCache), as sample() returns them; null: fetch each time
    int shift = 0;                     // texels holds a replacement (w << shift) x (h << shift) large
    uint32_t host = 0;                 // 1 + the number of a replacement model's picture (host_texture), 0: VRAM's

    // The texture a polygon uses: TEXIMAGE_PARAM and PLTT_BASE, read from the given texture image and
    // palette VRAM.
    static Texture of(const std::vector<uint8_t>& image, const std::vector<uint8_t>& palette, uint32_t tp, uint32_t pltt) {
        Texture t;
        t.tex_reader = Flat(image);
        t.pal_reader = Flat(palette);
        t.format = (tp >> 26) & 7;
        t.addr = (tp & 0xFFFF) << 3;
        t.w = 8 << ((tp >> 20) & 7);
        t.h = 8 << ((tp >> 23) & 7);
        t.rep_s = tp & (1u << 16);
        t.rep_t = tp & (1u << 17);
        t.flip_s = tp & (1u << 18);
        t.flip_t = tp & (1u << 19);
        t.color0 = tp & (1u << 29);
        t.pal = pltt & 0x1FFF;
        if ((pltt & 0xFF000000u) == kHostTextureMark) t.host = ((pltt >> 13) & 0x7FF) + 1;
        return t;
    }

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

    // The texel at (s, t): color as rgb6, alpha (0-31) in bits 24-28.
    uint32_t sample(int s, int t) const {
        if (texels) {  // s and t in texels of the replacement's size with a shift
            const int sw = w << shift, sh = h << shift;
            return texels[wrap(t, sh, rep_t, flip_t) * sw + wrap(s, sw, rep_s, flip_s)];
        }
        int a = 31;
        const uint32_t c = rgb6(fetch(s, t, a));
        return c | (static_cast<uint32_t>(a) << 24);
    }
};

// What a texture is, independent of where it lies in VRAM: a 64-bit FNV-1a hash of its format, size and
// color-0 setting, its texel bytes (with the block indices of the compressed format) and the palette
// entries its texels use (from the first to the last one read). The textures the exporter writes carry
// it in their file names (name__0123456789abcdef.png), and a picture of that name replaces the texture
// in the game; both work it out with this function, from the model file and from VRAM.
inline uint64_t identity(const Texture& t) {
    uint64_t h = 0xCBF29CE484222325ull;
    auto mix = [&h](uint8_t b) { h = (h ^ b) * 0x100000001B3ull; };
    auto mix32 = [&](uint32_t v) {
        for (int i = 0; i < 4; ++i) mix(static_cast<uint8_t>(v >> (8 * i)));
    };
    mix32(t.format | (static_cast<uint32_t>(t.color0) << 3) | (static_cast<uint32_t>(t.w) << 8) |
          (static_cast<uint32_t>(t.h) << 20));
    static constexpr uint32_t kBits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
    const uint32_t n = static_cast<uint32_t>(t.w) * static_cast<uint32_t>(t.h), bytes = n * kBits[t.format & 7] / 8;
    for (uint32_t i = 0; i < bytes; ++i) mix(t.tex_reader.read8(t.addr + i));
    // The palette: from its base, as far as a texel reads.
    const uint32_t base = t.format == 2 ? t.pal * 8 : t.pal * 16;
    uint32_t used = 0;  // bytes
    auto need = [&used](uint32_t entry) { used = std::max(used, entry * 2 + 2); };
    switch (t.format) {
        case 1:
        case 6:
            for (uint32_t i = 0; i < n; ++i) need(t.tex_reader.read8(t.addr + i) & (t.format == 1 ? 31 : 7));
            break;
        case 2:
            for (uint32_t i = 0; i < n; ++i) need((t.tex_reader.read8(t.addr + i / 4) >> ((i & 3) * 2)) & 3);
            break;
        case 3:
            for (uint32_t i = 0; i < n; ++i) need((t.tex_reader.read8(t.addr + i / 2) >> ((i & 1) * 4)) & 15);
            break;
        case 4:
            for (uint32_t i = 0; i < n; ++i) need(t.tex_reader.read8(t.addr + i));
            break;
        case 5:
            for (uint32_t b = 0; b < n / 16; ++b) {
                const uint32_t block = t.addr + b * 4;
                const uint32_t index_addr = 0x20000 + ((block & 0x1FFFF) >> 1) + (block >= 0x40000 ? 0x10000 : 0);
                const uint16_t info = t.tex_reader.read16(index_addr);
                mix(static_cast<uint8_t>(info));
                mix(static_cast<uint8_t>(info >> 8));
                const uint32_t first = (info & 0x3FFFu) * 2, mode = info >> 14, bits = t.tex_reader.read32(block);
                for (int k = 0; k < 16; ++k) {
                    const uint32_t texel = (bits >> (2 * k)) & 3;
                    if (texel <= 1 || mode == 1 || mode == 3) need(first + std::min<uint32_t>(texel, 1));
                    else if (texel == 2) need(first + 2);
                    else if (mode == 2) need(first + 3);
                }
            }
            break;
        default: break;
    }
    for (uint32_t i = 0; i < used; ++i) mix(t.pal_reader.read8(base + i));
    return h;
}

// Textures decoded into texels once, and kept while the bytes of VRAM they came from stay the same: the
// texture's own (with the block indices of the compressed format) and the palette's it used. A cache
// belongs to one caller of render3d (the DS's frame or the window's).
class TexCache {
public:
    // The texels of `t` ((w << shift) * (h << shift), in sample()'s format; shift > 0 for a larger
    // replacement from texture_pack.hpp), valid until the next call. `key` names the texture, `version`
    // changes each time its texels are decoded anew (for copies of them, as the graphics card's).
    const uint32_t* get(const Texture& t, int& shift) {
        uint64_t key;
        uint32_t version;
        return get(t, key, version, shift);
    }
    const uint32_t* get(const Texture& t, uint64_t& key_out, uint32_t& version, int& shift) {
        if (t.host) return get_host(t, key_out, version, shift);
        const uint32_t wlog = static_cast<uint32_t>(std::countr_zero(static_cast<unsigned>(t.w))),
                       hlog = static_cast<uint32_t>(std::countr_zero(static_cast<unsigned>(t.h)));
        const uint64_t key = t.addr | (uint64_t{t.format} << 19) | (uint64_t{t.color0} << 22) | (uint64_t{wlog} << 23) |
                             (uint64_t{hlog} << 27) | (uint64_t{t.pal} << 32);
        Entry& e = map_[key];
        e.used = frame_;
        if (e.checked != frame_) {
            const uint32_t generation = texture_pack_generation();
            if (e.texels.empty() || !e.checkable || e.generation != generation || !same(e.tex, t.tex_reader) ||
                !same(e.idx, t.tex_reader) || !same(e.pal, t.pal_reader)) {
                decode(t, e);
                e.generation = generation;
                e.hd = texture_pack_active() ? texture_pack_find(t, identity(t)) : nullptr;
                e.version = ++versions_;
            }
            e.checked = frame_;
        }
        key_out = key;
        version = e.version;
        shift = e.hd ? e.hd->shift : 0;
        return e.hd ? e.hd->texels.data() : e.texels.data();
    }

    // Once per render3d call: forgets textures not used for a while.
    void next_frame() {
        ++frame_;
        if (frame_ % 64 != 0) return;
        size_t texels = 0;
        for (auto it = map_.begin(); it != map_.end();) {
            if (it->second.used + 120 < frame_) {
                it = map_.erase(it);
            } else {
                texels += it->second.texels.size();
                ++it;
            }
        }
        if (texels > (size_t{16} << 20)) map_.clear();  // 64 MB of texels at most
    }

private:
    // A replacement model's picture: from host_texture, the same until it is set anew; mid-gray if it is
    // missing or not of the size the polygon gives.
    const uint32_t* get_host(const Texture& t, uint64_t& key_out, uint32_t& version, int& shift) {
        const uint64_t key = (uint64_t{1} << 63) | (uint64_t{t.host} << 8) |
                             static_cast<uint64_t>(std::countr_zero(static_cast<unsigned>(t.w)) * 8 + std::countr_zero(static_cast<unsigned>(t.h)));
        Entry& e = map_[key];
        e.used = frame_;
        const uint32_t generation = host_textures_generation();
        if (e.generation != generation || (e.texels.empty() && !e.hd)) {
            e.generation = generation;
            e.hd = host_texture(t.host - 1);
            if (e.hd && e.hd->texels.size() != (static_cast<size_t>(t.w) << e.hd->shift) * (static_cast<size_t>(t.h) << e.hd->shift))
                e.hd = nullptr;
            e.texels.clear();
            if (!e.hd) e.texels.assign(static_cast<size_t>(t.w) * t.h, 0x1F202020u);
            e.version = ++versions_;
        }
        key_out = key;
        version = e.version;
        shift = e.hd ? e.hd->shift : 0;
        return e.hd ? e.hd->texels.data() : e.texels.data();
    }

    struct Region {  // bytes of a VRAM view as they were
        uint32_t off = 0, len = 0;
        std::vector<uint8_t> bytes;
    };
    struct Entry {
        std::vector<uint32_t> texels;
        std::shared_ptr<const Replacement> hd;  // the user's picture for it, if there is one
        Region tex, idx, pal;
        bool checkable = true;  // the compressed format's indices in one piece
        uint64_t checked = 0, used = 0;
        uint32_t version = 0, generation = 0;
    };

    static void take(Region& r, const Flat& f, uint32_t off, uint32_t len) {
        r.off = off;
        r.len = f.size ? len : 0;
        r.bytes.resize(r.len);
        const uint32_t o = r.len ? f.wrap(off) : 0;
        if (r.len && o + r.len <= f.size) std::memcpy(r.bytes.data(), f.data + o, r.len);
        else
            for (uint32_t i = 0; i < r.len; ++i) r.bytes[i] = f.read8(off + i);
    }
    static bool same(const Region& r, const Flat& f) {
        if (r.len == 0) return true;
        const uint32_t o = f.wrap(r.off);
        if (o + r.len <= f.size) return std::memcmp(r.bytes.data(), f.data + o, r.len) == 0;
        for (uint32_t i = 0; i < r.len; ++i)
            if (r.bytes[i] != f.read8(r.off + i)) return false;
        return true;
    }
    static uint32_t index_addr(uint32_t block) {  // as Texture::fetch finds a compressed block's index
        return 0x20000 + ((block & 0x1FFFF) >> 1) + (block >= 0x40000 ? 0x10000 : 0);
    }

    static void decode(const Texture& t, Entry& e) {
        const uint32_t n = static_cast<uint32_t>(t.w) * static_cast<uint32_t>(t.h);
        e.texels.resize(n);
        for (int y = 0; y < t.h; ++y)
            for (int x = 0; x < t.w; ++x) {
                int a = 31;
                const uint32_t c = rgb6(t.fetch(x, y, a));
                e.texels[static_cast<size_t>(y) * t.w + x] = c | (static_cast<uint32_t>(a) << 24);
            }
        // The bytes it came from.
        static constexpr uint32_t kBits[8] = {0, 8, 2, 4, 8, 2, 8, 16};
        take(e.tex, t.tex_reader, t.addr, n * kBits[t.format & 7] / 8);
        e.checkable = true;
        e.idx = {};
        uint32_t pal_off = t.pal * 16, pal_len = 0;
        switch (t.format) {
            case 1: pal_len = 64; break;
            case 2: pal_off = t.pal * 8, pal_len = 8; break;
            case 3: pal_len = 32; break;
            case 4: pal_len = 512; break;
            case 6: pal_len = 16; break;
            case 5: {
                const uint32_t blocks = n / 16, first = index_addr(t.addr);
                e.checkable = blocks > 0 && index_addr(t.addr + (blocks - 1) * 4) == first + 2 * (blocks - 1);
                if (e.checkable) take(e.idx, t.tex_reader, first, 2 * blocks);
                uint32_t most = 0;
                for (uint32_t b = 0; b < blocks; ++b)
                    most = std::max<uint32_t>(most, t.tex_reader.read16(index_addr(t.addr + b * 4)) & 0x3FFFu);
                pal_len = most * 4 + 8;
                break;
            }
            default: break;
        }
        take(e.pal, t.pal_reader, pal_off, pal_len);
    }

    std::unordered_map<uint64_t, Entry> map_;
    uint64_t frame_ = 1;
    uint32_t versions_ = 0;
};

}  // namespace ds::tex3d
