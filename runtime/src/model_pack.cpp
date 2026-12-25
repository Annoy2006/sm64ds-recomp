#include "model_pack.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <fstream>
#include <unordered_map>

#include "gpu3d.hpp"
#include "log.hpp"

namespace ds {

namespace fs = std::filesystem;

namespace {

struct Entry {
    uint64_t id = 0;
    std::vector<uint32_t> words;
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

bool model_pack_parse(const std::vector<uint8_t>& b, std::vector<ModelPackList>& out, std::string& error) {
    out.clear();
    if (b.size() < 12 || b[0] != 'S' || b[1] != 'M' || b[2] != 'D' || b[3] != 'L') {
        error = "not a replacement model file";
        return false;
    }
    if (u32_at(b, 4) != 1) {
        error = "version " + std::to_string(u32_at(b, 4)) + " (this reads 1)";
        return false;
    }
    const uint32_t count = u32_at(b, 8);
    size_t at = 12;
    for (uint32_t i = 0; i < count; ++i) {
        if (b.size() - at < 16) {
            error = "file too short";
            return false;
        }
        ModelPackList l;
        l.id = u32_at(b, at) | (uint64_t{u32_at(b, at + 4)} << 32);
        l.size = u32_at(b, at + 8);
        const uint32_t words = u32_at(b, at + 12);
        at += 16;
        if (words > (b.size() - at) / 4) {
            error = "file too short";
            return false;
        }
        l.words.resize(words);
        for (uint32_t k = 0; k < words; ++k) l.words[k] = u32_at(b, at + 4 * k);
        at += 4 * size_t{words};
        out.push_back(std::move(l));
    }
    return true;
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
    for (const fs::path& f : files) {
        std::ifstream in(f, std::ios::binary);
        const std::vector<uint8_t> bytes{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
        std::vector<ModelPackList> lists;
        std::string error;
        if (!model_pack_parse(bytes, lists, error)) {
            info.problems.push_back(f.filename().string() + ": " + error);
            continue;
        }
        ++info.files;
        for (ModelPackList& l : lists) {
            if (l.size == 0 || (l.size & 3)) continue;
            std::vector<Entry>& slot = by_size[l.size];
            const auto same = std::find_if(slot.begin(), slot.end(), [&](const Entry& e) { return e.id == l.id; });
            if (same != slot.end()) same->words = std::move(l.words);  // a later file wins
            else slot.push_back({l.id, std::move(l.words)});
            ++info.lists;
        }
    }
    active = info.lists > 0;
    gpu3d_set_raised_limits(active);
    if (active) log("models: " + std::to_string(info.lists) + " display lists replaced from " + std::to_string(info.files) + " files");
    for (const std::string& p : info.problems) log("models: " + p);
    return info;
}

void model_pack_close() {
    by_size.clear();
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
        for (const uint32_t w : e.words) gpu3d_write_fifo(cpu, w);
        hits.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

}  // namespace ds

void hle_gx_send_hook(recomp::Cpu& cpu) {
    if (ds::model_pack_send(cpu, cpu.r[1], cpu.r[2])) cpu.r[2] = 0;
}
