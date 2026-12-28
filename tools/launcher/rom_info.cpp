#include "rom_info.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <stdexcept>

#include "tool_lang.hpp"

#include "common.hpp"

namespace launcher {

namespace {

constexpr size_t kHeaderSize = 0x200;

std::string ascii(const uint8_t* p, size_t n) {
    std::string s;
    for (size_t i = 0; i < n && p[i]; ++i) s += (p[i] >= 0x20 && p[i] < 0x7F) ? static_cast<char>(p[i]) : '?';
    return s;
}

constexpr uint64_t kFxSeed = 0x517CC1B727220A95ull;

uint64_t fx_word(uint64_t h, uint64_t w) { return (((h << 5) | (h >> 59)) ^ w) * kFxSeed; }

uint64_t load_le(const uint8_t* p, int n) {
    uint64_t v = 0;
    for (int i = 0; i < n; ++i) v |= uint64_t{p[i]} << (8 * i);
    return v;
}

}  // namespace

std::string RomInfo::region() const {
    using toollang::tr;
    if (game_code.size() != 4) return tr("unknown", "unbekannt");
    switch (game_code[3]) {
        case 'E': return "USA";
        case 'P': return tr("Europe", "Europa");
        case 'J': return "Japan";
        case 'K': return "Korea";
        case 'C': return "China";
        default: return tr("unknown", "unbekannt");
    }
}

uint16_t crc16_modbus(const uint8_t* data, size_t size) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) crc = (crc & 1) ? static_cast<uint16_t>((crc >> 1) ^ 0xA001) : static_cast<uint16_t>(crc >> 1);
    }
    return crc;
}

uint32_t crc32(const uint8_t* data, size_t size, uint32_t crc) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

uint64_t fxhash64(const std::vector<uint8_t>& bytes) {
    uint64_t h = fx_word(0, bytes.size());  // length prefix (Hash for [u8])
    const uint8_t* p = bytes.data();
    size_t n = bytes.size();
    for (; n >= 8; p += 8, n -= 8) h = fx_word(h, load_le(p, 8));
    if (n >= 4) {
        h = fx_word(h, load_le(p, 4));
        p += 4;
        n -= 4;
    }
    for (; n > 0; ++p, --n) h = fx_word(h, *p);
    return h;
}

RomInfo read_rom_info(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error(toollang::tr("The file cannot be opened: ", "Die Datei lässt sich nicht öffnen: ") + rc::path_text(path));
    RomInfo info;
    std::vector<uint8_t> buf(1 << 20);
    std::vector<uint8_t> header;
    uint32_t crc = 0;
    while (in) {
        in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        const size_t got = static_cast<size_t>(in.gcount());
        if (got == 0) break;
        if (header.size() < kHeaderSize)
            header.insert(header.end(), buf.begin(), buf.begin() + std::min(got, kHeaderSize - header.size()));
        crc = crc32(buf.data(), got, crc);
        info.size += got;
    }
    if (header.size() < kHeaderSize) throw std::runtime_error(toollang::tr("The file is too small for a DS ROM.", "Die Datei ist zu klein für ein DS-ROM."));
    info.title = ascii(&header[0x000], 12);
    info.game_code = ascii(&header[0x00C], 4);
    info.maker_code = ascii(&header[0x010], 2);
    info.revision = header[0x01E];
    info.header_crc = static_cast<uint16_t>(header[0x15E] | (header[0x15F] << 8));
    info.header_crc_computed = crc16_modbus(header.data(), 0x15E);
    info.crc32 = crc;
    return info;
}

}  // namespace launcher
