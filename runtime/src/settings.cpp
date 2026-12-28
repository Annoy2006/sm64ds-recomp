// game_settings.txt and the window's settings (frontend.hpp): what is chosen in its panel (F10).

#include <cctype>
#include <cstdlib>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "frontend.hpp"
#include "lang.hpp"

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

namespace {
std::string lower_trimmed(const std::string& text) {
    std::string t;
    for (char c : text)
        if (!std::isspace(static_cast<unsigned char>(c))) t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return t;
}
}  // namespace

bool parse_layout(const std::string& text, Layout& layout) {
    const std::string t = lower_trimmed(text);
    if (t == "single") layout = Layout::Single;
    else if (t == "dual") layout = Layout::Dual;
    else return false;
    return true;
}

bool parse_aspect(const std::string& text, bool& widescreen) {
    const std::string t = lower_trimmed(text);
    if (t == "16:9") widescreen = true;
    else if (t == "4:3") widescreen = false;
    else return false;
    return true;
}

int parse_map_size(const std::string& text) {
    std::string t = lower_trimmed(text);
    if (!t.empty() && t.back() == '%') t.pop_back();
    if (t.empty() || t.size() > 3 || t.find_first_not_of("0123456789") != std::string::npos) return -1;
    const int v = std::atoi(t.c_str());
    if (v < kMapSizeMin || v > kMapSizeMax) return -1;
    return kMapSizeMin + (v - kMapSizeMin + kMapSizeStep / 2) / kMapSizeStep * kMapSizeStep;
}

bool parse_pad(const std::string& text, PadLayout& pad) {
    const std::string t = lower_trimmed(text);
    if (t == "ds") pad = PadLayout::Ds;
    else if (t == "xbox") pad = PadLayout::Xbox;
    else return false;
    return true;
}

int parse_top_zoom(const std::string& text) {
    const std::string t = lower_trimmed(text);
    if (t == "nah" || t == "near" || t == "0") return 0;
    if (t == "mittel" || t == "middle" || t == "1") return 1;
    if (t == "weit" || t == "far" || t == "2") return 2;
    return -1;
}

bool parse_renderer(const std::string& text, bool& gpu) {
    const std::string t = lower_trimmed(text);
    if (t == "gpu" || t == "grafikkarte" || t == "opengl") gpu = true;
    else if (t == "cpu" || t == "prozessor" || t == "software") gpu = false;
    else return false;
    return true;
}

bool parse_on_off(const std::string& text, bool& on) {
    const std::string t = lower_trimmed(text);
    if (t == "1" || t == "on" || t == "an" || t == "ja" || t == "yes" || t == "true") on = true;
    else if (t == "0" || t == "off" || t == "aus" || t == "nein" || t == "no" || t == "false") on = false;
    else return false;
    return true;
}

namespace {
UiLang current_ui_lang = UiLang::En;
}

UiLang ui_lang() { return current_ui_lang; }
void set_ui_lang(UiLang lang) { current_ui_lang = lang; }

bool parse_ui_lang(const std::string& text, UiLang& lang) {
    const std::string t = lower_trimmed(text);
    if (t == "en" || t == "english" || t == "englisch") lang = UiLang::En;
    else if (t == "de" || t == "deutsch" || t == "german") lang = UiLang::De;
    else return false;
    return true;
}

const char* ui_lang_key(UiLang lang) { return lang == UiLang::De ? "de" : "en"; }

int parse_game_language(const std::string& text) {
    const std::string t = lower_trimmed(text);
    if (t == "en" || t == "english" || t == "englisch" || t == "1") return 1;
    if (t == "fr" || t == "french" || t == "franzoesisch" || t == "französisch" || t == "francais" || t == "français" || t == "2")
        return 2;
    if (t == "de" || t == "german" || t == "deutsch" || t == "3") return 3;
    if (t == "it" || t == "italian" || t == "italienisch" || t == "italiano" || t == "4") return 4;
    if (t == "es" || t == "spanish" || t == "spanisch" || t == "espanol" || t == "español" || t == "5") return 5;
    return -1;
}

int game_language_index(int language) { return language >= 1 && language <= 5 ? language - 1 : 0; }

const char* game_language_key(int language) {
    static const char* const keys[] = {"en", "fr", "de", "it", "es"};
    return keys[game_language_index(language)];
}

const char* game_language_name(int language) {
    static const char* const names[] = {"English", "Francais", "Deutsch", "Italiano", "Espanol"};
    return names[game_language_index(language)];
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
        // A comment of several lines (split at '\n'): each one a "# " line.
        for (size_t at = 0; !comment.empty() && at <= comment.size();) {
            const size_t end = std::min(comment.find('\n', at), comment.size());
            std::string part = comment.substr(at, end - at);
            if (part.rfind("# ", 0) == 0) part.erase(0, 2);
            lines.push_back("# " + part);
            at = end + 1;
        }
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
