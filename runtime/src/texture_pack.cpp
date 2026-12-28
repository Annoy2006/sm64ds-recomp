#include "texture_pack.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

#include "png_codec.hpp"
#include "render3d_tex.hpp"

namespace ds::tex3d {

namespace {

namespace fs = std::filesystem;

struct Pack {
    std::mutex lock;
    fs::path folder, seen;
    std::unordered_map<uint64_t, fs::path> files;
    // Decoded per identity and texture size (the same picture may serve textures of another color-0
    // setting only through another identity, so the key is enough with the size).
    std::map<std::pair<uint64_t, uint32_t>, std::shared_ptr<const Replacement>> decoded;
    std::set<uint64_t> written, failed;
    std::atomic<bool> active{false};
    std::atomic<uint32_t> generation{1};
};

Pack& pack() {
    static Pack p;
    return p;
}

std::string text(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool hex_id(const std::string& name, uint64_t& id) {  // "...__0123456789abcdef.png"
    if (name.size() < 22) return false;
    std::string lower = name;
    for (char& c : lower) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (lower.compare(lower.size() - 4, 4, ".png") != 0 || lower.compare(lower.size() - 22, 2, "__") != 0) return false;
    id = 0;
    for (size_t i = lower.size() - 20; i < lower.size() - 4; ++i) {
        const char c = lower[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return false;
        id = (id << 4) | static_cast<uint64_t>(v);
    }
    return true;
}

// Looks through the folder; the lock is held.
int scan(Pack& p) {
    p.files.clear();
    p.decoded.clear();
    p.failed.clear();
    int found = 0, twice = 0;
    std::error_code ec;
    if (!p.folder.empty() && fs::is_directory(p.folder, ec)) {
        std::vector<fs::path> all;
        for (fs::recursive_directory_iterator it(p.folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec))
            if (it->is_regular_file(ec)) all.push_back(it->path());
        std::sort(all.begin(), all.end());
        for (const fs::path& f : all) {
            uint64_t id = 0;
            if (!hex_id(text(f.filename()), id)) continue;
            if (p.files.emplace(id, f).second) ++found;
            else ++twice;
        }
    }
    if (twice) std::fprintf(stderr, "textures: %d pictures share an identity with an earlier one and are left out\n", twice);
    p.active = found > 0 || !p.seen.empty();
    p.generation.fetch_add(1);
    return found;
}

void write_seen(Pack& p, const Texture& t, uint64_t id) {
    if (p.seen.empty() || !p.written.insert(id).second) return;
    char name[64];
    std::snprintf(name, sizeof name, "%dx%d__%016llx.png", t.w, t.h, static_cast<unsigned long long>(id));
    const fs::path file = p.seen / name;
    std::error_code ec;
    if (fs::exists(file, ec)) return;
    fs::create_directories(p.seen, ec);
    std::vector<uint32_t> px(static_cast<size_t>(t.w) * t.h);
    auto e = [](uint32_t v) { return (v << 3) | (v >> 2); };
    for (int y = 0; y < t.h; ++y)
        for (int x = 0; x < t.w; ++x) {
            int a = 31;
            const uint16_t c = t.fetch(x, y, a);
            px[static_cast<size_t>(y) * t.w + x] = (static_cast<uint32_t>((a * 255 + 15) / 31) << 24) | (e(c & 31) << 16) |
                                                   (e((c >> 5) & 31) << 8) | e((c >> 10) & 31);
        }
    const std::vector<uint8_t> png = image::encode_png(px.data(), t.w, t.h);
    std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
}

// One output pixel from the box of the picture it covers (bilinear when the picture is smaller),
// with premultiplied alpha so that transparent texels do not bleed their color.
void resample(const uint32_t* src, int sw, int sh, std::vector<uint32_t>& out, int dw, int dh) {
    out.assign(static_cast<size_t>(dw) * dh, 0);
    const double fx = static_cast<double>(sw) / dw, fy = static_cast<double>(sh) / dh;
    auto at = [&](int x, int y) { return src[static_cast<size_t>(std::clamp(y, 0, sh - 1)) * sw + std::clamp(x, 0, sw - 1)]; };
    for (int y = 0; y < dh; ++y)
        for (int x = 0; x < dw; ++x) {
            double acc[4] = {0, 0, 0, 0}, weight = 0;
            auto add = [&](uint32_t c, double w) {
                const double a = (c >> 24) / 255.0;
                acc[0] += w * a;
                acc[1] += w * a * ((c >> 16) & 255);
                acc[2] += w * a * ((c >> 8) & 255);
                acc[3] += w * a * (c & 255);
                weight += w;
            };
            if (fx > 1 || fy > 1) {  // smaller: average the box
                const int x0 = static_cast<int>(x * fx), x1 = std::max(x0 + 1, static_cast<int>((x + 1) * fx));
                const int y0 = static_cast<int>(y * fy), y1 = std::max(y0 + 1, static_cast<int>((y + 1) * fy));
                for (int yy = y0; yy < y1; ++yy)
                    for (int xx = x0; xx < x1; ++xx) add(at(xx, yy), 1);
            } else {  // larger: between the four nearest
                const double sx = (x + 0.5) * fx - 0.5, sy = (y + 0.5) * fy - 0.5;
                const int ix = static_cast<int>(std::floor(sx)), iy = static_cast<int>(std::floor(sy));
                const double ax = sx - ix, ay = sy - iy;
                add(at(ix, iy), (1 - ax) * (1 - ay));
                add(at(ix + 1, iy), ax * (1 - ay));
                add(at(ix, iy + 1), (1 - ax) * ay);
                add(at(ix + 1, iy + 1), ax * ay);
            }
            const double a = weight > 0 ? acc[0] / weight : 0;
            auto ch = [&](int i) { return a > 0 ? static_cast<uint32_t>(std::clamp(acc[i] / weight / a + 0.5, 0.0, 255.0)) : 0u; };
            out[static_cast<size_t>(y) * dw + x] = (static_cast<uint32_t>(std::clamp(a * 255 + 0.5, 0.0, 255.0)) << 24) | (ch(1) << 16) |
                                                   (ch(2) << 8) | ch(3);
        }
}

}  // namespace

Replacement texture_pack_convert(const uint32_t* pixels, int width, int height, const Texture& t) {
    Replacement r;
    const double ratio = std::max(static_cast<double>(width) / t.w, static_cast<double>(height) / t.h);
    int k = ratio <= 1 ? 0 : static_cast<int>(std::lround(std::log2(ratio)));
    k = std::clamp(k, 0, 4);
    while (k > 0 && ((t.w << k) > 1024 || (t.h << k) > 1024)) --k;
    r.shift = k;
    const int w = t.w << k, h = t.h << k;
    std::vector<uint32_t> scaled;
    const uint32_t* src = pixels;
    if (width != w || height != h) {
        resample(pixels, width, height, scaled, w, h);
        src = scaled.data();
    }
    const bool levels = t.format == 1 || t.format == 6;  // the formats with alpha steps
    r.texels.resize(static_cast<size_t>(w) * h);
    for (size_t i = 0; i < r.texels.size(); ++i) {
        const uint32_t c = src[i], a8 = c >> 24;
        // A value that a 5-bit color gives (as the exporter writes them) as the DS widens that color;
        // others to the nearest of 64 levels.
        auto c6 = [](uint32_t v) {
            const uint32_t c5 = (v * 31 + 127) / 255;
            return ((c5 << 3) | (c5 >> 2)) == v ? expand6(c5) : (v * 63 + 127) / 255;
        };
        const uint32_t a = levels ? (a8 * 31 + 127) / 255 : (a8 >= 128 ? 31 : 0);
        r.texels[i] = c6((c >> 16) & 255) | (c6((c >> 8) & 255) << 8) | (c6(c & 255) << 16) | (a << 24);
    }
    return r;
}

int texture_pack_open(const fs::path& folder, const fs::path& seen) {
    Pack& p = pack();
    std::lock_guard<std::mutex> g(p.lock);
    p.folder = folder;
    p.seen = seen;
    p.written.clear();
    const int n = scan(p);
    if (!folder.empty()) std::fprintf(stderr, "textures: %d replacement pictures in %s\n", n, text(folder).c_str());
    if (!seen.empty()) std::fprintf(stderr, "textures: each texture drawn is written to %s\n", text(seen).c_str());
    return n;
}

int texture_pack_reload() {
    Pack& p = pack();
    std::lock_guard<std::mutex> g(p.lock);
    const int n = scan(p);
    std::fprintf(stderr, "textures: looked again, %d replacement pictures\n", n);
    return n;
}

void texture_pack_close() {
    Pack& p = pack();
    std::lock_guard<std::mutex> g(p.lock);
    p.folder.clear();
    p.seen.clear();
    scan(p);
}

bool texture_pack_active() { return pack().active.load(std::memory_order_relaxed); }

uint32_t texture_pack_generation() { return pack().generation.load(std::memory_order_relaxed); }

namespace {

struct HostTextures {
    std::mutex lock;
    std::vector<std::shared_ptr<const Replacement>> pictures;
    std::atomic<uint32_t> generation{1};
};

HostTextures& host_textures() {
    static HostTextures h;
    return h;
}

}  // namespace

void host_textures_set(std::vector<std::shared_ptr<const Replacement>> pictures) {
    HostTextures& h = host_textures();
    std::lock_guard<std::mutex> g(h.lock);
    h.pictures = std::move(pictures);
    h.generation.fetch_add(1, std::memory_order_relaxed);
}

std::shared_ptr<const Replacement> host_texture(uint32_t number) {
    HostTextures& h = host_textures();
    std::lock_guard<std::mutex> g(h.lock);
    return number < h.pictures.size() ? h.pictures[number] : nullptr;
}

uint32_t host_textures_generation() { return host_textures().generation.load(std::memory_order_relaxed); }

std::shared_ptr<const Replacement> texture_pack_find(const Texture& t, uint64_t id) {
    Pack& p = pack();
    std::lock_guard<std::mutex> g(p.lock);
    write_seen(p, t, id);
    const auto file = p.files.find(id);
    if (file == p.files.end() || p.failed.count(id)) return nullptr;
    const std::pair<uint64_t, uint32_t> key{id, static_cast<uint32_t>(t.w) | (static_cast<uint32_t>(t.h) << 16) |
                                                    (static_cast<uint32_t>(t.format) << 28)};
    if (const auto it = p.decoded.find(key); it != p.decoded.end()) return it->second;
    std::ifstream in(file->second, std::ios::binary);
    const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    image::Image img;
    std::string error;
    if (!image::decode_png(bytes.data(), bytes.size(), img, error)) {
        std::fprintf(stderr, "textures: %s: %s\n", text(file->second).c_str(), error.c_str());
        p.failed.insert(id);
        return nullptr;
    }
    auto r = std::make_shared<Replacement>(texture_pack_convert(img.pixels.data(), img.width, img.height, t));
    p.decoded.emplace(key, r);
    return r;
}

}  // namespace ds::tex3d
