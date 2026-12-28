#include "png_codec.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdlib>

namespace ds::image {

namespace {

// ---- Checksums --------------------------------------------------------------------------------------

uint32_t crc(const uint8_t* data, size_t size, uint32_t c = 0) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t n = 0; n < 256; ++n) {
            uint32_t v = n;
            for (int k = 0; k < 8; ++k) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            t[n] = v;
        }
        return t;
    }();
    c ^= 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t adler(const uint8_t* data, size_t size) {
    uint32_t a = 1, b = 0;
    while (size) {
        const size_t n = std::min<size_t>(size, 5552);  // no overflow before the modulo
        for (size_t i = 0; i < n; ++i) {
            a += data[i];
            b += a;
        }
        a %= 65521;
        b %= 65521;
        data += n;
        size -= n;
    }
    return (b << 16) | a;
}

// ---- Deflate tables (RFC 1951, 3.2.5) ---------------------------------------------------------------

constexpr uint16_t kLenBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                   31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr uint16_t kDistBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                    193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

// ---- Deflate: LZ77 matches with the fixed Huffman codes ---------------------------------------------

struct BitWriter {
    std::vector<uint8_t>& out;
    uint32_t acc = 0;
    int n = 0;
    void put(uint32_t bits, int count) {  // the stream's order: lowest bit first
        acc |= bits << n;
        n += count;
        while (n >= 8) {
            out.push_back(static_cast<uint8_t>(acc));
            acc >>= 8;
            n -= 8;
        }
    }
    void code(uint32_t c, int len) {  // a Huffman code: its highest bit first
        uint32_t r = 0;
        for (int i = 0; i < len; ++i) r |= ((c >> i) & 1u) << (len - 1 - i);
        put(r, len);
    }
    void flush() {
        if (n > 0) out.push_back(static_cast<uint8_t>(acc));
        acc = 0;
        n = 0;
    }
};

void fixed_literal(BitWriter& w, int s) {
    if (s < 144) w.code(0x30u + static_cast<uint32_t>(s), 8);
    else if (s < 256) w.code(0x190u + static_cast<uint32_t>(s - 144), 9);
    else if (s < 280) w.code(static_cast<uint32_t>(s - 256), 7);
    else w.code(0xC0u + static_cast<uint32_t>(s - 280), 8);
}

void fixed_match(BitWriter& w, int len, int dist) {
    int i = 28;
    while (kLenBase[i] > len) --i;
    fixed_literal(w, 257 + i);
    if (kLenExtra[i]) w.put(static_cast<uint32_t>(len - kLenBase[i]), kLenExtra[i]);
    int j = 29;
    while (kDistBase[j] > dist) --j;
    w.code(static_cast<uint32_t>(j), 5);
    if (kDistExtra[j]) w.put(static_cast<uint32_t>(dist - kDistBase[j]), kDistExtra[j]);
}

// ---- Inflate (after RFC 1951 and zlib's puff.c) ------------------------------------------------------

struct BitReader {
    const uint8_t* d;
    size_t size, pos = 0;
    uint32_t buf = 0;
    int cnt = 0;
    bool error = false;
    uint32_t bits(int need) {
        uint32_t v = buf;
        while (cnt < need) {
            if (pos >= size) {
                error = true;
                return 0;
            }
            v |= static_cast<uint32_t>(d[pos++]) << cnt;
            cnt += 8;
        }
        buf = need >= 32 ? 0 : v >> need;
        cnt -= need;
        return need ? v & ((1u << need) - 1) : 0;
    }
};

struct Huffman {
    int16_t count[16]{};
    int16_t symbol[288]{};
    // From the code lengths of n symbols; false if the lengths ask for more codes than there are.
    bool build(const int16_t* length, int n) {
        std::fill(std::begin(count), std::end(count), int16_t{0});
        for (int s = 0; s < n; ++s) ++count[length[s]];
        if (count[0] == n) return true;  // no codes: fine until one is read
        int left = 1;
        for (int len = 1; len < 16; ++len) {
            left = (left << 1) - count[len];
            if (left < 0) return false;
        }
        int16_t offs[16]{};
        for (int len = 1; len < 15; ++len) offs[len + 1] = static_cast<int16_t>(offs[len] + count[len]);
        for (int s = 0; s < n; ++s)
            if (length[s]) symbol[offs[length[s]]++] = static_cast<int16_t>(s);
        return true;
    }
    int decode(BitReader& r) const {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len < 16; ++len) {
            code |= static_cast<int>(r.bits(1));
            if (r.error) return -1;
            const int c = count[len];
            if (code - c < first) return symbol[index + (code - first)];
            index += c;
            first = (first + c) << 1;
            code <<= 1;
        }
        return -1;
    }
};

bool inflate_codes(BitReader& r, std::vector<uint8_t>& out, size_t limit, const Huffman& lens, const Huffman& dists) {
    for (;;) {
        int sym = lens.decode(r);
        if (sym < 0) return false;
        if (sym < 256) {
            if (out.size() >= limit) return false;
            out.push_back(static_cast<uint8_t>(sym));
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            const size_t len = kLenBase[sym] + r.bits(kLenExtra[sym]);
            const int ds = dists.decode(r);
            if (ds < 0 || ds >= 30) return false;
            const size_t dist = kDistBase[ds] + r.bits(kDistExtra[ds]);
            if (r.error || dist > out.size() || out.size() + len > limit) return false;
            const size_t from = out.size() - dist;
            for (size_t i = 0; i < len; ++i) out.push_back(out[from + i]);
        }
    }
}

bool inflate_raw(BitReader& r, std::vector<uint8_t>& out, size_t limit) {
    int last;
    do {
        last = static_cast<int>(r.bits(1));
        const uint32_t type = r.bits(2);
        if (r.error) return false;
        if (type == 0) {  // stored
            r.buf = 0;
            r.cnt = 0;
            if (r.pos + 4 > r.size) return false;
            const uint32_t len = r.d[r.pos] | (r.d[r.pos + 1] << 8), nlen = r.d[r.pos + 2] | (r.d[r.pos + 3] << 8);
            r.pos += 4;
            if (len != (~nlen & 0xFFFFu) || r.pos + len > r.size || out.size() + len > limit) return false;
            out.insert(out.end(), r.d + r.pos, r.d + r.pos + len);
            r.pos += len;
        } else if (type == 1) {  // fixed codes
            static const std::pair<Huffman, Huffman> fixed = [] {
                std::pair<Huffman, Huffman> f;
                int16_t l[288];
                for (int s = 0; s < 288; ++s) l[s] = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
                f.first.build(l, 288);
                for (int s = 0; s < 30; ++s) l[s] = 5;
                f.second.build(l, 30);
                return f;
            }();
            if (!inflate_codes(r, out, limit, fixed.first, fixed.second)) return false;
        } else if (type == 2) {  // dynamic codes
            static constexpr uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = static_cast<int>(r.bits(5)) + 257, ndist = static_cast<int>(r.bits(5)) + 1,
                      ncode = static_cast<int>(r.bits(4)) + 4;
            if (r.error || nlen > 286 || ndist > 30) return false;
            int16_t lengths[320]{};
            for (int i = 0; i < ncode; ++i) lengths[order[i]] = static_cast<int16_t>(r.bits(3));
            Huffman lencode, distcode;
            if (r.error || !lencode.build(lengths, 19)) return false;
            int index = 0;
            while (index < nlen + ndist) {
                int sym = lencode.decode(r);
                if (sym < 0) return false;
                if (sym < 16) {
                    lengths[index++] = static_cast<int16_t>(sym);
                } else {
                    int16_t len = 0;
                    int n;
                    if (sym == 16) {
                        if (index == 0) return false;
                        len = lengths[index - 1];
                        n = 3 + static_cast<int>(r.bits(2));
                    } else if (sym == 17) {
                        n = 3 + static_cast<int>(r.bits(3));
                    } else {
                        n = 11 + static_cast<int>(r.bits(7));
                    }
                    if (r.error || index + n > nlen + ndist) return false;
                    while (n--) lengths[index++] = len;
                }
            }
            if (lengths[256] == 0) return false;
            if (!lencode.build(lengths, nlen) || !distcode.build(lengths + nlen, ndist)) return false;
            if (!inflate_codes(r, out, limit, lencode, distcode)) return false;
        } else {
            return false;
        }
    } while (!last);
    return !r.error;
}

// ---- PNG ----------------------------------------------------------------------------------------------

void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
}

void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    put32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc(&out[start], out.size() - start));
}

uint32_t be32(const uint8_t* p) { return (uint32_t{p[0]} << 24) | (uint32_t{p[1]} << 16) | (uint32_t{p[2]} << 8) | p[3]; }

uint8_t paeth(int a, int b, int c) {
    const int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c);
    return static_cast<uint8_t>(pa <= pb && pa <= pc ? a : pb <= pc ? b : c);
}

// Undoes one row's filter in place; `prev` is the row above (unfiltered) or null.
bool unfilter(uint8_t type, uint8_t* row, const uint8_t* prev, size_t len, size_t bpp) {
    switch (type) {
        case 0: return true;
        case 1:
            for (size_t i = bpp; i < len; ++i) row[i] = static_cast<uint8_t>(row[i] + row[i - bpp]);
            return true;
        case 2:
            if (prev)
                for (size_t i = 0; i < len; ++i) row[i] = static_cast<uint8_t>(row[i] + prev[i]);
            return true;
        case 3:
            for (size_t i = 0; i < len; ++i) {
                const int a = i >= bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0;
                row[i] = static_cast<uint8_t>(row[i] + ((a + b) >> 1));
            }
            return true;
        case 4:
            for (size_t i = 0; i < len; ++i) {
                const int a = i >= bpp ? row[i - bpp] : 0, b = prev ? prev[i] : 0, c = prev && i >= bpp ? prev[i - bpp] : 0;
                row[i] = static_cast<uint8_t>(row[i] + paeth(a, b, c));
            }
            return true;
        default: return false;
    }
}

}  // namespace

std::vector<uint8_t> deflate_zlib(const uint8_t* data, size_t size) {
    std::vector<uint8_t> out = {0x78, 0x01};
    BitWriter w{out};
    w.put(1, 1);  // the last block
    w.put(1, 2);  // fixed codes
    constexpr int kWindow = 32768, kHash = 1 << 15, kChain = 48, kMax = 258;
    std::vector<int32_t> head(kHash, -1), prev(kWindow, -1);
    auto hash = [&](size_t i) { return ((data[i] << 10) ^ (data[i + 1] << 5) ^ data[i + 2]) & (kHash - 1); };
    auto insert = [&](size_t i) {
        if (i + 3 > size) return;
        const int h = hash(i);
        prev[i & (kWindow - 1)] = head[h];
        head[h] = static_cast<int32_t>(i);
    };
    size_t i = 0;
    while (i < size) {
        int best = 0, best_dist = 0;
        if (i + 3 <= size) {
            const int limit = static_cast<int>(std::min<size_t>(kMax, size - i));
            int cand = head[hash(i)], chain = kChain;
            while (cand >= 0 && chain-- > 0 && static_cast<int>(i) - cand < kWindow) {
                const uint8_t* a = data + cand;
                const uint8_t* b = data + i;
                if (a[best] == b[best]) {
                    int len = 0;
                    while (len < limit && a[len] == b[len]) ++len;
                    if (len > best) {
                        best = len;
                        best_dist = static_cast<int>(i) - cand;
                        if (len == limit) break;
                    }
                }
                const int next = prev[cand & (kWindow - 1)];
                if (next >= cand) break;
                cand = next;
            }
        }
        if (best >= 3) {
            fixed_match(w, best, best_dist);
            for (int k = 0; k < best; ++k) insert(i + static_cast<size_t>(k));
            i += static_cast<size_t>(best);
        } else {
            fixed_literal(w, data[i]);
            insert(i);
            ++i;
        }
    }
    fixed_literal(w, 256);
    w.flush();
    put32(out, adler(data, size));
    return out;
}

bool inflate_zlib(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t limit) {
    out.clear();
    if (size < 6) return false;
    const uint8_t cmf = data[0], flg = data[1];
    if ((cmf & 15) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) return false;
    BitReader r{data + 2, size - 2};
    if (!inflate_raw(r, out, limit)) return false;
    // The Adler-32 after the deflate stream, at the next whole byte.
    const size_t end = r.pos;
    if (end + 4 > r.size) return true;  // missing: the data itself was whole
    return be32(r.d + end) == adler(out.data(), out.size());
}

std::vector<uint8_t> encode_png(const uint32_t* pixels, int width, int height) {
    bool alpha = false;
    const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
    for (size_t i = 0; i < n && !alpha; ++i) alpha = (pixels[i] >> 24) != 0xFF;
    const size_t bpp = alpha ? 4 : 3, stride = static_cast<size_t>(width) * bpp;
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(height) * (stride + 1));
    std::vector<uint8_t> line(stride), above(stride, 0), trial(stride), best(stride);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint32_t p = pixels[static_cast<size_t>(y) * width + x];
            uint8_t* d = &line[static_cast<size_t>(x) * bpp];
            d[0] = static_cast<uint8_t>(p >> 16);
            d[1] = static_cast<uint8_t>(p >> 8);
            d[2] = static_cast<uint8_t>(p);
            if (alpha) d[3] = static_cast<uint8_t>(p >> 24);
        }
        // The filter with the smallest sum of its bytes taken as signed (the usual guess for what packs best).
        uint8_t best_type = 0;
        long best_sum = -1;
        for (uint8_t type = 0; type < 5; ++type) {
            for (size_t i = 0; i < stride; ++i) {
                const int a = i >= bpp ? line[i - bpp] : 0, b = y ? above[i] : 0, c = y && i >= bpp ? above[i - bpp] : 0;
                int f = line[i];
                if (type == 1) f -= a;
                else if (type == 2) f -= b;
                else if (type == 3) f -= (a + b) >> 1;
                else if (type == 4) f -= paeth(a, b, c);
                trial[i] = static_cast<uint8_t>(f);
            }
            long sum = 0;
            for (size_t i = 0; i < stride; ++i) sum += std::abs(static_cast<int8_t>(trial[i]));
            if (best_sum < 0 || sum < best_sum) {
                best_sum = sum;
                best_type = type;
                best.swap(trial);
            }
        }
        raw.push_back(best_type);
        raw.insert(raw.end(), best.begin(), best.end());
        above.swap(line);
    }
    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    put32(ihdr, static_cast<uint32_t>(width));
    put32(ihdr, static_cast<uint32_t>(height));
    ihdr.insert(ihdr.end(), {8, static_cast<uint8_t>(alpha ? 6 : 2), 0, 0, 0});
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", deflate_zlib(raw.data(), raw.size()));
    chunk(out, "IEND", {});
    return out;
}

bool decode_png(const uint8_t* data, size_t size, Image& out, std::string& error) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (size < 8 || std::memcmp(data, sig, 8) != 0) {
        error = "keine PNG-Datei";
        return false;
    }
    uint32_t width = 0, height = 0;
    int depth = 0, color = -1, interlace = 0;
    std::vector<uint8_t> idat, palette, trns;
    bool ended = false;
    for (size_t pos = 8; pos + 12 <= size && !ended;) {
        const uint32_t len = be32(data + pos);
        if (len > size - pos - 12) {
            error = "Datei abgeschnitten";
            return false;
        }
        const char* type = reinterpret_cast<const char*>(data + pos + 4);
        const uint8_t* body = data + pos + 8;
        if (std::memcmp(type, "IHDR", 4) == 0 && len >= 13) {
            width = be32(body);
            height = be32(body + 4);
            depth = body[8];
            color = body[9];
            interlace = body[12];
            if (body[10] != 0 || body[11] != 0) {
                error = "unbekannte Kompression oder Filter";
                return false;
            }
        } else if (std::memcmp(type, "PLTE", 4) == 0) {
            palette.assign(body, body + len);
        } else if (std::memcmp(type, "tRNS", 4) == 0) {
            trns.assign(body, body + len);
        } else if (std::memcmp(type, "IDAT", 4) == 0) {
            idat.insert(idat.end(), body, body + len);
        } else if (std::memcmp(type, "IEND", 4) == 0) {
            ended = true;
        }
        pos += 12 + len;
    }
    if (width == 0 || height == 0 || width > 8192 || height > 8192) {
        error = width == 0 || height == 0 ? "kein Bild" : "größer als 8192 x 8192";
        return false;
    }
    int channels;
    switch (color) {
        case 0: channels = 1; break;
        case 2: channels = 3; break;
        case 3: channels = 1; break;
        case 4: channels = 2; break;
        case 6: channels = 4; break;
        default: error = "unbekannte Farbart"; return false;
    }
    const bool depth_ok = depth == 8 || depth == 16 || ((color == 0 || color == 3) && (depth == 1 || depth == 2 || depth == 4));
    if (!depth_ok || (color == 3 && (depth == 16 || palette.empty())) || interlace > 1) {
        error = "unbekannte Farbtiefe";
        return false;
    }
    const size_t bits = static_cast<size_t>(channels) * static_cast<size_t>(depth), bpp = std::max<size_t>(1, bits / 8);
    // The passes: the whole picture, or Adam7's seven.
    struct Pass {
        uint32_t x0, y0, dx, dy;
    };
    static const Pass adam7[7] = {{0, 0, 8, 8}, {4, 0, 8, 8}, {0, 4, 4, 8}, {2, 0, 4, 4}, {0, 2, 2, 4}, {1, 0, 2, 2}, {0, 1, 1, 2}};
    const Pass whole{0, 0, 1, 1};
    const Pass* passes = interlace ? adam7 : &whole;
    const int npasses = interlace ? 7 : 1;
    size_t expected = 0;
    for (int p = 0; p < npasses; ++p) {
        const uint32_t pw = (width - passes[p].x0 + passes[p].dx - 1) / passes[p].dx;
        const uint32_t ph = (height - passes[p].y0 + passes[p].dy - 1) / passes[p].dy;
        if (passes[p].x0 >= width || passes[p].y0 >= height || !pw || !ph) continue;
        expected += static_cast<size_t>(ph) * (1 + (static_cast<size_t>(pw) * bits + 7) / 8);
    }
    std::vector<uint8_t> raw;
    if (!inflate_zlib(idat.data(), idat.size(), raw, expected) || raw.size() < expected) {
        error = "Bilddaten beschädigt";
        return false;
    }
    out.width = static_cast<int>(width);
    out.height = static_cast<int>(height);
    out.pixels.assign(static_cast<size_t>(width) * height, 0);
    const uint32_t maxv = (1u << depth) - 1;
    auto sample = [&](const uint8_t* row, size_t index) -> uint32_t {  // the index-th sample of a row
        if (depth == 8) return row[index];
        if (depth == 16) return (uint32_t{row[2 * index]} << 8) | row[2 * index + 1];
        const size_t bit = index * static_cast<size_t>(depth);
        return (row[bit / 8] >> (8 - depth - (bit % 8))) & maxv;
    };
    auto to8 = [&](uint32_t v) -> uint32_t { return depth == 16 ? v >> 8 : depth == 8 ? v : v * 255 / maxv; };
    size_t at = 0;
    std::vector<uint8_t> prev;
    for (int p = 0; p < npasses; ++p) {
        const Pass& ps = passes[p];
        if (ps.x0 >= width || ps.y0 >= height) continue;
        const uint32_t pw = (width - ps.x0 + ps.dx - 1) / ps.dx, ph = (height - ps.y0 + ps.dy - 1) / ps.dy;
        const size_t stride = (static_cast<size_t>(pw) * bits + 7) / 8;
        prev.clear();
        for (uint32_t y = 0; y < ph; ++y) {
            uint8_t* row = &raw[at + 1];
            if (!unfilter(raw[at], row, prev.empty() ? nullptr : prev.data(), stride, bpp)) {
                error = "unbekannter Zeilenfilter";
                return false;
            }
            for (uint32_t x = 0; x < pw; ++x) {
                uint32_t r, g, b, a = 255;
                const size_t s = static_cast<size_t>(x) * static_cast<size_t>(channels);
                switch (color) {
                    case 0: {
                        const uint32_t v = sample(row, s);
                        r = g = b = to8(v);
                        if (trns.size() >= 2 && v == ((uint32_t{trns[0]} << 8) | trns[1])) a = 0;
                        break;
                    }
                    case 2: {
                        const uint32_t vr = sample(row, s), vg = sample(row, s + 1), vb = sample(row, s + 2);
                        r = to8(vr);
                        g = to8(vg);
                        b = to8(vb);
                        if (trns.size() >= 6 && vr == ((uint32_t{trns[0]} << 8) | trns[1]) &&
                            vg == ((uint32_t{trns[2]} << 8) | trns[3]) && vb == ((uint32_t{trns[4]} << 8) | trns[5]))
                            a = 0;
                        break;
                    }
                    case 3: {
                        const uint32_t i = sample(row, s);
                        if (3 * i + 2 >= palette.size()) {
                            r = g = b = 0;
                        } else {
                            r = palette[3 * i];
                            g = palette[3 * i + 1];
                            b = palette[3 * i + 2];
                        }
                        if (i < trns.size()) a = trns[i];
                        break;
                    }
                    case 4:
                        r = g = b = to8(sample(row, s));
                        a = to8(sample(row, s + 1));
                        break;
                    default:
                        r = to8(sample(row, s));
                        g = to8(sample(row, s + 1));
                        b = to8(sample(row, s + 2));
                        a = to8(sample(row, s + 3));
                        break;
                }
                const size_t px = static_cast<size_t>(ps.y0 + y * ps.dy) * width + ps.x0 + x * ps.dx;
                out.pixels[px] = (a << 24) | (r << 16) | (g << 8) | b;
            }
            prev.assign(row, row + stride);
            at += 1 + stride;
        }
    }
    return true;
}

}  // namespace ds::image
