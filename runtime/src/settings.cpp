// game_settings.txt changes from the window (frontend.hpp): the resolution chosen with the slider.

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "frontend.hpp"

namespace ds {

int parse_resolution(const std::string& text) {
    std::string t;
    for (char c : text)
        if (!std::isspace(static_cast<unsigned char>(c))) t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (t == "auto") return 0;
    if (!t.empty() && t.back() == 'x') t.pop_back();
    if (t.size() != 1 || t[0] < '1' || t[0] > '8') return -1;
    return t[0] - '0';
}

bool save_setting(const std::filesystem::path& file, const std::string& key, const std::string& value, const std::string& comment) {
    std::vector<std::string> lines;
    bool crlf = false;
    {
        std::ifstream in(file, std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
                crlf = true;
            }
            lines.push_back(line);
        }
    }
    bool found = false;
    for (std::string& line : lines)
        if (!found && line.rfind(key + "=", 0) == 0) {
            line = key + "=" + value;
            found = true;
        }
    if (!found) {
        if (!comment.empty()) lines.push_back("# " + comment);
        lines.push_back(key + "=" + value);
    }
    // Into a new file first, so that a failed write leaves the old one.
    std::filesystem::path tmp = file;
    tmp += ".new";
    {
        std::ofstream out(tmp, std::ios::binary);
        for (const std::string& line : lines) out << line << (crlf ? "\r\n" : "\n");
        if (!out) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, file, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}

}  // namespace ds
