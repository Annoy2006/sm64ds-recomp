#include "rom_files.hpp"

#include <algorithm>
#include <cstdio>
#include <vector>

#include "hw.hpp"
#include "log.hpp"
#include "rom.hpp"

namespace ds {

namespace {

struct RomFile {
    uint32_t start = 0, end = 0;
    std::string name;
    uint64_t reads = 0, bytes = 0;
    uint64_t first_frame = 0, last_frame = 0;
};

std::vector<RomFile> files;  // sorted by start, empty ones left out
bool parsed = false;
int lines_logged = 0;
constexpr int kMaxLines = 250;
constexpr uint64_t kAgainFrames = 600;  // a file read again after this many frames is logged again

uint32_t le32(uint64_t off) {
    if (off + 4 > rom.data.size()) return 0;
    return rom.data[off] | (rom.data[off + 1] << 8) | (rom.data[off + 2] << 16) | (uint32_t{rom.data[off + 3]} << 24);
}
uint16_t le16(uint64_t off) {
    if (off + 2 > rom.data.size()) return 0;
    return static_cast<uint16_t>(rom.data[off] | (rom.data[off + 1] << 8));
}

// FNT: a main table of 8-byte directory entries (sub-table offset, first file ID, parent or directory
// count), each sub-table a list of names (length byte, bit 7: directory followed by its ID).
// fnt + fnt_size is within the ROM (parse checks).
// Each directory is walked once (a broken table can name one inside itself).
void walk(uint64_t fnt, uint64_t fnt_size, uint32_t dir, const std::string& path, std::vector<std::string>& names,
          std::vector<bool>& seen, int depth) {
    if (depth > 32 || seen[dir & 0xFFF]) return;
    seen[dir & 0xFFF] = true;
    const uint64_t entry = fnt + (dir & 0xFFF) * 8u, end = fnt + fnt_size;
    if (entry + 8 > end) return;
    uint64_t p = fnt + le32(entry);
    uint32_t id = le16(entry + 4);
    for (int guard = 0; guard < 65536 && p < end; ++guard) {
        const uint8_t len = rom.data[p++];
        if (len == 0 || len == 0x80) break;
        const uint32_t n = len & 0x7F;
        if (p + n > end) break;
        const std::string name(reinterpret_cast<const char*>(&rom.data[p]), n);
        p += n;
        if (len & 0x80) {
            const uint16_t sub = le16(p);
            p += 2;
            walk(fnt, fnt_size, sub, path + name + "/", names, seen, depth + 1);
        } else {
            if (id < names.size()) names[id] = path + name;
            ++id;
        }
    }
}

void parse() {
    parsed = true;
    files.clear();
    if (rom.data.size() < 0x200) return;
    const uint32_t fnt = le32(0x40), fnt_size = le32(0x44), fat = le32(0x48), fat_size = le32(0x4C);
    const bool fat_ok = uint64_t{fat} + fat_size <= rom.data.size() && fat_size / 8 <= 65536;
    const uint32_t count = fat_ok ? fat_size / 8 : 0;
    std::vector<std::string> names(count);
    std::vector<bool> seen(4096);
    if (uint64_t{fnt} + fnt_size <= rom.data.size() && fnt_size >= 8) walk(fnt, fnt_size, 0xF000, "", names, seen, 0);
    for (int arm = 9; arm >= 7; arm -= 2) {  // overlay tables: 32-byte entries, the file ID at +0x18
        const uint32_t ovt = le32(arm == 9 ? 0x50 : 0x58), size = le32(arm == 9 ? 0x54 : 0x5C);
        for (uint64_t e = ovt; ovt && e + 32 <= uint64_t{ovt} + size && e + 32 <= rom.data.size(); e += 32) {
            const uint32_t id = le32(e + 0x18);
            if (id < count) names[id] = "overlay" + std::to_string(arm) + "_" + std::to_string(le32(e));
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        RomFile f;
        f.start = le32(fat + 8 * i);
        f.end = le32(fat + 8 * i + 4);
        if (f.end <= f.start) continue;
        f.name = names[i].empty() ? "file " + std::to_string(i) : names[i];
        files.push_back(std::move(f));
    }
    auto add = [](uint32_t start, uint32_t size, const char* name) {
        if (size && uint64_t{start} + size <= rom.data.size()) files.push_back({start, start + size, name});
    };
    add(0, 0x4000, "header");
    add(le32(0x20), le32(0x2C), "arm9");
    add(le32(0x30), le32(0x3C), "arm7");
    add(fnt, fnt_size, "file name table");
    add(fat, fat_size, "file allocation table");
    add(le32(0x50), le32(0x54), "arm9 overlay table");
    if (le32(0x68)) add(le32(0x68), 0x840, "banner");
    std::sort(files.begin(), files.end(), [](const RomFile& a, const RomFile& b) { return a.start < b.start; });
}

RomFile* find(uint32_t addr) {
    if (!parsed) parse();
    auto it = std::upper_bound(files.begin(), files.end(), addr, [](uint32_t a, const RomFile& f) { return a < f.start; });
    if (it == files.begin()) return nullptr;
    --it;
    return addr < it->end ? &*it : nullptr;
}

}  // namespace

void rom_files_reset() {
    files.clear();
    parsed = false;
    lines_logged = 0;
}

void rom_files_note_read(uint32_t addr, uint32_t len) {
    RomFile* f = find(addr);
    if (!f) return;
    const uint64_t frame = display.frames;
    const bool first = f->reads == 0, again = !first && frame > f->last_frame + kAgainFrames;
    ++f->reads;
    f->bytes += len;
    if (first) f->first_frame = frame;
    f->last_frame = frame;
    if (!first && !again) return;
    if (lines_logged == kMaxLines) log("file: further files not shown");
    if (lines_logged++ >= kMaxLines) return;
    char buf[64];
    std::snprintf(buf, sizeof buf, "file: frame %llu, ", static_cast<unsigned long long>(frame));
    log(buf + f->name + " (" + std::to_string(f->end - f->start) + " bytes)" + (again ? " again" : ""));
}

std::string rom_file_at(uint32_t addr) {
    const RomFile* f = find(addr);
    return f ? f->name : std::string();
}

std::string rom_files_summary() {
    if (!parsed) parse();
    std::vector<const RomFile*> read;
    for (const RomFile& f : files)
        if (f.reads) read.push_back(&f);
    std::sort(read.begin(), read.end(), [](const RomFile* a, const RomFile* b) { return a->last_frame < b->last_frame; });
    std::string s = "files read: " + std::to_string(read.size()) + " of " + std::to_string(files.size());
    if (!read.empty()) {
        s += "; the last ones (frame of the last read):";
        for (size_t i = read.size() > 6 ? read.size() - 6 : 0; i < read.size(); ++i)
            s += " " + read[i]->name + " (" + std::to_string(read[i]->last_frame) + ")";
    }
    return s + "\n";
}

}  // namespace ds
