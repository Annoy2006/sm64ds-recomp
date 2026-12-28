#include "files.hpp"

#include <fstream>
#include <iterator>
#include <stdexcept>
#include <system_error>

#include "tool_lang.hpp"

namespace fs = std::filesystem;

namespace launcher {

namespace {

std::string u8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

bool read_all(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return !f.bad();
}

}  // namespace

Placed place_copy(const fs::path& from, const fs::path& to) {
    std::string bytes;
    if (!read_all(from, bytes)) throw std::runtime_error(u8(from) + toollang::tr(" could not be read", " ließ sich nicht lesen"));
    std::error_code ec;
    std::string old;
    if (fs::is_regular_file(to, ec) && read_all(to, old) && old == bytes) return Placed::Same;

    fs::path part = to;
    part += ".new";
    fs::remove(part, ec);
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        f.close();
        if (!f) {
            fs::remove(part, ec);
            throw std::runtime_error(u8(part) + toollang::tr(" could not be written", " ließ sich nicht schreiben"));
        }
    }
    fs::rename(part, to, ec);
    if (!ec) return Placed::Written;
    const std::string why = ec.message();
    fs::remove(part, ec);
    if (fs::is_regular_file(to, ec)) return Placed::KeptOld;
    throw std::runtime_error(u8(to) + toollang::tr(" could not be made: ", " ließ sich nicht anlegen: ") + why);
}

}  // namespace launcher
