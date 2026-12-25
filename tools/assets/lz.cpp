#include "lz.hpp"

#include <algorithm>
#include <cstring>

namespace assets {

bool lz_unpack(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t* used) {
    out.clear();
    if (size < 4) return false;
    const uint8_t type = data[0];
    const size_t total = data[1] | (size_t{data[2]} << 8) | (size_t{data[3]} << 16);
    if ((type != 0x10 && type != 0x11) || total > (size_t{64} << 20)) return false;
    out.reserve(total);
    size_t pos = 4;
    while (out.size() < total) {
        if (pos >= size) return false;
        const uint8_t flags = data[pos++];
        for (int bit = 7; bit >= 0 && out.size() < total; --bit) {
            if (!(flags & (1 << bit))) {
                if (pos >= size) return false;
                out.push_back(data[pos++]);
                continue;
            }
            size_t len, disp;
            if (type == 0x10) {
                if (pos + 2 > size) return false;
                len = (data[pos] >> 4) + 3u;
                disp = (((data[pos] & 15u) << 8) | data[pos + 1]) + 1;
                pos += 2;
            } else {  // 0x11: three lengths of runs
                if (pos + 2 > size) return false;
                const uint8_t b0 = data[pos];
                if ((b0 >> 4) == 0) {
                    if (pos + 3 > size) return false;
                    len = (((b0 & 15u) << 4) | (data[pos + 1] >> 4)) + 0x11;
                    disp = (((data[pos + 1] & 15u) << 8) | data[pos + 2]) + 1;
                    pos += 3;
                } else if ((b0 >> 4) == 1) {
                    if (pos + 4 > size) return false;
                    len = (((b0 & 15u) << 12) | (size_t{data[pos + 1]} << 4) | (data[pos + 2] >> 4)) + 0x111;
                    disp = (((data[pos + 2] & 15u) << 8) | data[pos + 3]) + 1;
                    pos += 4;
                } else {
                    len = (b0 >> 4) + 1u;
                    disp = (((b0 & 15u) << 8) | data[pos + 1]) + 1;
                    pos += 2;
                }
            }
            if (disp > out.size()) return false;
            const size_t from = out.size() - disp;
            for (size_t i = 0; i < len && out.size() < total; ++i) out.push_back(out[from + i]);
        }
    }
    if (used) *used = pos;
    return true;
}

std::vector<uint8_t> unpack_file(const std::vector<uint8_t>& file, bool bare, bool* packed) {
    if (packed) *packed = false;
    std::vector<uint8_t> out;
    if (file.size() > 8 && std::memcmp(file.data(), "LZ77", 4) == 0) {
        if (lz_unpack(file.data() + 4, file.size() - 4, out)) {
            if (packed) *packed = true;
            return out;
        }
        return file;
    }
    if (bare && file.size() >= 8 && (file[0] == 0x10 || file[0] == 0x11)) {
        size_t used = 0;
        const size_t total = file[1] | (size_t{file[2]} << 8) | (size_t{file[3]} << 16);
        // A stream ends within 3 bytes of padding (files are padded to 4); the size it gives is at least
        // as much as it took (plain data is never smaller) and not absurd.
        if (total >= file.size() / 2 && total <= file.size() * 64 && lz_unpack(file.data(), file.size(), out, &used) &&
            used + 3 >= file.size()) {
            bool zero_tail = true;
            for (size_t i = used; i < file.size(); ++i) zero_tail &= file[i] == 0;
            if (zero_tail) {
                if (packed) *packed = true;
                return out;
            }
        }
    }
    return file;
}

std::vector<uint8_t> lz_pack(const uint8_t* data, size_t size) {
    std::vector<uint8_t> out = {0x10, static_cast<uint8_t>(size), static_cast<uint8_t>(size >> 8), static_cast<uint8_t>(size >> 16)};
    size_t pos = 0;
    while (pos < size) {
        const size_t flag_at = out.size();
        out.push_back(0);
        for (int bit = 7; bit >= 0 && pos < size; --bit) {
            size_t best = 0, best_disp = 0;
            const size_t window = std::min<size_t>(pos, 0x1000);
            for (size_t disp = 1; disp <= window; ++disp) {
                size_t len = 0;
                while (len < 18 && pos + len < size && data[pos + len] == data[pos - disp + len]) ++len;
                if (len > best) {
                    best = len;
                    best_disp = disp;
                }
            }
            if (best >= 3) {
                out[flag_at] |= static_cast<uint8_t>(1 << bit);
                out.push_back(static_cast<uint8_t>(((best - 3) << 4) | ((best_disp - 1) >> 8)));
                out.push_back(static_cast<uint8_t>(best_disp - 1));
                pos += best;
            } else {
                out.push_back(data[pos++]);
            }
        }
    }
    while (out.size() % 4) out.push_back(0);
    return out;
}

}  // namespace assets
