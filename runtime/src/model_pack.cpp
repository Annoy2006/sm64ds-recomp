#include "model_pack.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <unordered_map>

#include "gpu3d.hpp"
#include "log.hpp"
#include "png_codec.hpp"
#include "render3d_tex.hpp"

namespace ds {

namespace fs = std::filesystem;

namespace {

struct Entry {
    uint64_t id = 0;
    std::vector<uint32_t> words;
    bool material = false;
};

// By the list's size: the identity is computed only for sizes that have a replacement.
std::unordered_map<uint32_t, std::vector<Entry>> by_size;
bool active = false;
std::atomic<uint64_t> hits{0};

uint64_t identity(recomp::Cpu& cpu, uint32_t addr, uint32_t size) {
    uint64_t h = 0xcbf29ce484222325ull;
    for (uint32_t i = 0; i < size; ++i) {
        h ^= recomp::read8(cpu, addr + i);
        h *= 0x100000001b3ull;
    }
    return h;
}

uint32_t u32_at(const std::vector<uint8_t>& b, size_t at) {
    return uint32_t{b[at]} | (uint32_t{b[at + 1]} << 8) | (uint32_t{b[at + 2]} << 16) | (uint32_t{b[at + 3]} << 24);
}

}  // namespace

bool model_pack_parse(const std::vector<uint8_t>& b, std::vector<ModelPackList>& out, std::string& error,
                      std::vector<ModelPackPicture>* pictures) {
    out.clear();
    if (pictures) pictures->clear();
    if (b.size() < 12 || b[0] != 'S' || b[1] != 'M' || b[2] != 'D' || b[3] != 'L') {
        error = "not a replacement model file";
        return false;
    }
    const uint32_t version = u32_at(b, 4);
    if (version != 1 && version != 2) {
        error = "version " + std::to_string(version) + " (this reads 1 and 2)";
        return false;
    }
    const char* const short_file = "file too short";
    size_t at = 8;
    auto take = [&](uint32_t& v) {
        if (b.size() - at < 4) return false;
        v = u32_at(b, at);
        at += 4;
        return true;
    };
    uint32_t count = 0, npictures = 0;
    if (version == 2 && !take(npictures)) return error = short_file, false;
    if (!take(count)) return error = short_file, false;
    for (uint32_t i = 0; i < npictures; ++i) {
        ModelPackPicture p;
        uint32_t w = 0, h = 0, size = 0;
        if (!take(w) || !take(h) || !take(size) || size > b.size() - at) return error = short_file, false;
        if (w < 8 || w > 1024 || h < 8 || h > 1024 || (w & (w - 1)) || (h & (h - 1))) {
            error = "picture " + std::to_string(i) + ": size " + std::to_string(w) + " x " + std::to_string(h);
            return false;
        }
        p.width = static_cast<int>(w), p.height = static_cast<int>(h);
        p.png.assign(b.begin() + static_cast<std::ptrdiff_t>(at), b.begin() + static_cast<std::ptrdiff_t>(at + size));
        at += (size_t{size} + 3) & ~size_t{3};
        if (at > b.size()) return error = short_file, false;
        if (pictures) pictures->push_back(std::move(p));
    }
    for (uint32_t i = 0; i < count; ++i) {
        ModelPackList l;
        uint32_t lo = 0, hi = 0, flags = 0, words = 0;
        if (!take(lo) || !take(hi) || !take(l.size)) return error = short_file, false;
        if (version == 2 && !take(flags)) return error = short_file, false;
        if (!take(words) || words > (b.size() - at) / 4) return error = short_file, false;
        l.id = lo | (uint64_t{hi} << 32);
        l.material = flags & 1;
        l.words.resize(words);
        for (uint32_t k = 0; k < words; ++k) l.words[k] = u32_at(b, at + 4 * k);
        at += 4 * size_t{words};
        if (version == 2) {
            uint32_t marks = 0;
            if (!take(marks) || marks > (b.size() - at) / 4) return error = short_file, false;
            for (uint32_t k = 0; k < marks; ++k) {
                const uint32_t w = u32_at(b, at + 4 * k);
                if (w >= words || (l.words[w] & 0xFF000000u) != tex3d::kHostTextureMark || ((l.words[w] >> 13) & 0x7FF) >= npictures) {
                    error = "list " + std::to_string(i) + ": a picture word that is none";
                    return false;
                }
                l.texture_words.push_back(w);
            }
            at += 4 * size_t{marks};
        }
        out.push_back(std::move(l));
    }
    return true;
}

std::shared_ptr<const tex3d::Replacement> model_pack_picture(const ModelPackPicture& p, std::string& error) {
    image::Image pic;
    if (!image::decode_png(p.png.data(), p.png.size(), pic, error)) return nullptr;
    tex3d::Texture t;
    t.format = 7;
    t.w = p.width, t.h = p.height;
    return std::make_shared<const tex3d::Replacement>(tex3d::texture_pack_convert(pic.pixels.data(), pic.width, pic.height, t));
}

ModelPackInfo model_pack_open(const fs::path& folder) {
    model_pack_close();
    ModelPackInfo info;
    std::error_code ec;
    if (folder.empty() || !fs::is_directory(folder, ec)) return info;
    std::vector<fs::path> files;
    for (const auto& e : fs::directory_iterator(folder, ec)) {
        std::string ext = e.path().extension().string();
        for (char& c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (e.is_regular_file(ec) && ext == ".smdl") files.push_back(e.path());
    }
    std::sort(files.begin(), files.end());
    std::vector<std::shared_ptr<const tex3d::Replacement>> pictures;
    for (const fs::path& f : files) {
        std::ifstream in(f, std::ios::binary);
        const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::vector<ModelPackList> lists;
        std::vector<ModelPackPicture> pics;
        std::string error;
        if (!model_pack_parse(bytes, lists, error, &pics)) {
            info.problems.push_back(f.filename().string() + ": " + error);
            continue;
        }
        ++info.files;
        // The file's pictures get numbers after those of the files before it.
        const uint32_t base = static_cast<uint32_t>(pictures.size());
        for (size_t i = 0; i < pics.size(); ++i) {
            std::shared_ptr<const tex3d::Replacement> r;
            if (!pics[i].png.empty()) {
                r = model_pack_picture(pics[i], error);
                if (!r) info.problems.push_back(f.filename().string() + ": picture " + std::to_string(i) + ": " + error);
                else ++info.pictures;
            }
            pictures.push_back(std::move(r));
        }
        for (ModelPackList& l : lists) {
            if (l.size == 0 || (l.size & 3)) continue;
            for (const uint32_t w : l.texture_words) {
                const uint32_t n = base + ((l.words[w] >> 13) & 0x7FF);
                l.words[w] = n <= 0x7FF ? tex3d::kHostTextureMark | (n << 13) : 0;
            }
            std::vector<Entry>& slot = by_size[l.size];
            const auto same = std::find_if(slot.begin(), slot.end(), [&](const Entry& e) { return e.id == l.id; });
            if (same != slot.end()) {  // a later file wins
                same->words = std::move(l.words);
                same->material = l.material;
            } else {
                slot.push_back({l.id, std::move(l.words), l.material});
            }
            ++info.lists;
        }
    }
    tex3d::host_textures_set(std::move(pictures));
    active = info.lists > 0;
    gpu3d_set_raised_limits(active);
    if (active)
        log("models: " + std::to_string(info.lists) + " display lists replaced from " + std::to_string(info.files) + " files, " +
            std::to_string(info.pictures) + " pictures");
    for (const std::string& p : info.problems) log("models: " + p);
    return info;
}

void model_pack_close() {
    by_size.clear();
    tex3d::host_textures_set({});
    active = false;
    gpu3d_set_raised_limits(false);
}

bool model_pack_active() { return active; }

uint64_t model_pack_hits() { return hits.load(); }

bool model_pack_send(recomp::Cpu& cpu, uint32_t addr, uint32_t size) {
    if (!active) return false;
    const auto it = by_size.find(size);
    if (it == by_size.end()) return false;
    const uint64_t id = identity(cpu, addr, size);
    for (const Entry& e : it->second) {
        if (e.id != id) continue;
        if (e.material) gpu3d_push_material(false);
        for (const uint32_t w : e.words) gpu3d_write_fifo(cpu, w);
        if (e.material) gpu3d_push_material(true);
        hits.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

}  // namespace ds

void hle_gx_send_hook(recomp::Cpu& cpu) {
    if (ds::model_pack_send(cpu, cpu.r[1], cpu.r[2])) cpu.r[2] = 0;
}
