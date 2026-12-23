#include "png.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <map>

namespace ds {

namespace {

std::array<uint32_t, 256> make_crc_table() {
    std::array<uint32_t, 256> t{};
    for (uint32_t n = 0; n < 256; ++n) {
        uint32_t c = n;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        t[n] = c;
    }
    return t;
}

void put32(std::vector<uint8_t>& out, uint32_t v) {
    for (int s = 24; s >= 0; s -= 8) out.push_back(static_cast<uint8_t>(v >> s));
}

void chunk(std::vector<uint8_t>& out, const char* type, const std::vector<uint8_t>& data) {
    put32(out, static_cast<uint32_t>(data.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc32(&out[start], out.size() - start));
}

}  // namespace

uint32_t crc32(const uint8_t* data, size_t size, uint32_t crc) {
    static const std::array<uint32_t, 256> table = make_crc_table();
    uint32_t c = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < size; ++i) c = table[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

uint32_t adler32(const uint8_t* data, size_t size, uint32_t adler) {
    uint32_t a = adler & 0xFFFF, b = adler >> 16;
    for (size_t i = 0; i < size; ++i) {
        a = (a + data[i]) % 65521;
        b = (b + a) % 65521;
    }
    return (b << 16) | a;
}

std::vector<uint8_t> encode_png(const uint32_t* pixels, int width, int height) {
    // The image data: each row starts with filter type 0 (none), then R, G, B per pixel.
    std::vector<uint8_t> raw;
    raw.reserve(static_cast<size_t>(height) * (1 + 3 * static_cast<size_t>(width)));
    for (int y = 0; y < height; ++y) {
        raw.push_back(0);
        for (int x = 0; x < width; ++x) {
            const uint32_t p = pixels[static_cast<size_t>(y) * width + x];
            raw.push_back(static_cast<uint8_t>(p >> 16));
            raw.push_back(static_cast<uint8_t>(p >> 8));
            raw.push_back(static_cast<uint8_t>(p));
        }
    }
    // zlib: header (deflate, 32K window, no dictionary; 0x7801 is a multiple of 31), stored blocks of at
    // most 65535 bytes (BFINAL on the last), Adler-32 of the data.
    std::vector<uint8_t> z = {0x78, 0x01};
    size_t pos = 0;
    do {
        const size_t n = std::min<size_t>(65535, raw.size() - pos);
        z.push_back(pos + n == raw.size() ? 1 : 0);
        z.push_back(static_cast<uint8_t>(n));
        z.push_back(static_cast<uint8_t>(n >> 8));
        z.push_back(static_cast<uint8_t>(~n));
        z.push_back(static_cast<uint8_t>(~n >> 8));
        z.insert(z.end(), raw.begin() + static_cast<std::ptrdiff_t>(pos), raw.begin() + static_cast<std::ptrdiff_t>(pos + n));
        pos += n;
    } while (pos < raw.size());
    put32(z, adler32(raw.data(), raw.size()));

    std::vector<uint8_t> out = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    std::vector<uint8_t> ihdr;
    put32(ihdr, static_cast<uint32_t>(width));
    put32(ihdr, static_cast<uint32_t>(height));
    ihdr.insert(ihdr.end(), {8, 2, 0, 0, 0});  // 8 bits per channel, RGB, deflate, filter 0, no interlace
    chunk(out, "IHDR", ihdr);
    chunk(out, "IDAT", z);
    chunk(out, "IEND", {});
    return out;
}

bool write_png(const std::filesystem::path& path, const uint32_t* pixels, int width, int height) {
    const std::vector<uint8_t> png = encode_png(pixels, width, height);
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(f);
}

bool write_screens_png(const std::filesystem::path& path, const Screens& s) {
    std::vector<uint32_t> both(s.top.begin(), s.top.end());
    both.insert(both.end(), s.bottom.begin(), s.bottom.end());
    const std::vector<uint8_t> png = encode_png(both.data(), kScreenWidth, 2 * kScreenHeight);
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    return static_cast<bool>(f);
}

std::string screens_text(const Screens& s, int cols, int rows) {
    static const char kRamp[] = " .:-=+*#%@";
    std::string out;
    auto one = [&](const char* name, const ScreenBuffer& b) {
        std::map<uint32_t, int> counts;
        for (uint32_t p : b) ++counts[p & 0xFFFFFF];
        std::vector<std::pair<int, uint32_t>> top;
        for (const auto& [c, n] : counts) top.emplace_back(n, c);
        std::sort(top.rbegin(), top.rend());
        char buf[64];
        out += std::string("  ") + name + ": " + std::to_string(counts.size()) + " colors; most common:";
        for (size_t i = 0; i < top.size() && i < 4; ++i) {
            std::snprintf(buf, sizeof buf, " #%06x %d%%", top[i].second, top[i].first * 100 / static_cast<int>(b.size()));
            out += buf;
        }
        out += "\n  +" + std::string(static_cast<size_t>(cols), '-') + "+\n";
        const int bw = kScreenWidth / cols, bh = kScreenHeight / rows;
        for (int r = 0; r < rows; ++r) {
            out += "  |";
            for (int c = 0; c < cols; ++c) {
                uint32_t sum = 0;
                for (int y = r * bh; y < (r + 1) * bh; ++y)
                    for (int x = c * bw; x < (c + 1) * bw; ++x) {
                        const uint32_t p = b[static_cast<size_t>(y) * kScreenWidth + x];
                        sum += (((p >> 16) & 0xFF) * 3 + ((p >> 8) & 0xFF) * 6 + (p & 0xFF)) / 10;  // brightness
                    }
                const uint32_t mean = sum / static_cast<uint32_t>(bw * bh);
                out += kRamp[std::min<uint32_t>(9, mean * 10 / 256)];
            }
            out += "|\n";
        }
        out += "  +" + std::string(static_cast<size_t>(cols), '-') + "+\n";
    };
    one("top screen", s.top);
    one("bottom screen", s.bottom);
    return out;
}

}  // namespace ds
