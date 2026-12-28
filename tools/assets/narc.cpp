#include "narc.hpp"
#include "tool_lang.hpp"

#include <cstdio>
#include <functional>

namespace assets {

namespace {

uint32_t u32(const std::vector<uint8_t>& b, size_t o) {
    return o + 4 <= b.size() ? uint32_t{b[o]} | (uint32_t{b[o + 1]} << 8) | (uint32_t{b[o + 2]} << 16) | (uint32_t{b[o + 3]} << 24) : 0;
}
uint16_t u16(const std::vector<uint8_t>& b, size_t o) {
    return o + 2 <= b.size() ? static_cast<uint16_t>(b[o] | (b[o + 1] << 8)) : 0;
}

}  // namespace

bool parse_narc(const std::vector<uint8_t>& b, std::vector<NarcFile>& out, std::string& error) {
    out.clear();
    if (b.size() < 0x10 || b[0] != 'N' || b[1] != 'A' || b[2] != 'R' || b[3] != 'C') {
        error = toollang::tr("not a NARC archive", "kein NARC-Archiv");
        return false;
    }
    size_t fat = 0, fnt = 0, img = 0, fnt_size = 0;
    uint32_t count = 0;
    size_t at = u16(b, 0xC) ? u16(b, 0xC) : 0x10;
    for (int i = 0; i < 8 && at + 8 <= b.size(); ++i) {
        const uint32_t size = u32(b, at + 4);
        if (size < 8 || at + size > b.size() + 3) break;  // the last block may lack its padding
        const std::string magic(reinterpret_cast<const char*>(&b[at]), 4);
        if (magic == "BTAF") {
            count = u16(b, at + 8);
            fat = at + 0xC;
        } else if (magic == "BTNF") {
            fnt = at + 8;
            fnt_size = size - 8;
        } else if (magic == "GMIF") {
            img = at + 8;
        }
        at += size;
    }
    if (!fat || !img || fat + size_t{count} * 8 > b.size()) {
        error = toollang::tr("NARC archive without a file table", "NARC-Archiv ohne Dateitabelle");
        return false;
    }
    std::vector<std::string> names(count);
    // The name tables: directory 0xF000 is the root; its entry also says how many directories there are.
    if (fnt && fnt_size >= 8) {
        const size_t dirs = u16(b, fnt + 6);
        std::vector<bool> seen(dirs, false);
        std::function<void(size_t, const std::string&, int)> walk = [&](size_t dir, const std::string& prefix, int depth) {
            if (dir >= dirs || seen[dir] || depth > 32 || fnt + dir * 8 + 8 > b.size()) return;
            seen[dir] = true;
            size_t p = fnt + u32(b, fnt + dir * 8);
            uint32_t id = u16(b, fnt + dir * 8 + 4);
            while (p < b.size() && p < fnt + fnt_size) {
                const uint8_t len = b[p++];
                if (len == 0 || len == 0x80) break;
                const size_t n = len & 0x7F;
                if (p + n > b.size()) return;
                const std::string name(reinterpret_cast<const char*>(&b[p]), n);
                p += n;
                if (len & 0x80) {
                    const uint16_t sub = u16(b, p);
                    p += 2;
                    if (sub >= 0xF000) walk(sub - 0xF000u, prefix + name + "/", depth + 1);
                } else {
                    if (id < count) names[id] = prefix + name;
                    ++id;
                }
            }
        };
        walk(0, "", 0);
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t start = u32(b, fat + i * 8), end = u32(b, fat + i * 8 + 4);
        if (end < start || img + end > b.size()) continue;
        NarcFile f;
        if (names[i].empty()) {
            char buf[16];
            std::snprintf(buf, sizeof buf, "%04u.bin", i);
            f.path = buf;
        } else {
            f.path = names[i];
            f.named = true;
        }
        f.offset = static_cast<uint32_t>(img + start);
        f.size = end - start;
        out.push_back(std::move(f));
    }
    return true;
}

}  // namespace assets
