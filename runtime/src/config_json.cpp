#include "config_json.hpp"

#include <fstream>
#include <iterator>
#include <system_error>

namespace ds {

const std::vector<ConfigKey>& config_keys() {
    static const std::vector<ConfigKey> keys = {
        // The launcher's.
        {"rom", ConfigType::Text, "", false},
        {"data", ConfigType::Text, "data", false},
        {"arm7_bios", ConfigType::Text, "", false},
        {"test_run_seconds", ConfigType::Number, "60", false},
        {"start_game", ConfigType::Text, "ask", false},
        // The game's (F10).
        {"language", ConfigType::Text, "en", true},
        {"game_language", ConfigType::Text, "en", true},
        {"fullscreen", ConfigType::Bool, "0", true},
        {"scale", ConfigType::Number, "0", true},
        {"volume", ConfigType::Number, "100", true},
        {"resolution", ConfigType::Text, "auto", true},
        {"renderer", ConfigType::Text, "gpu", true},
        {"layout", ConfigType::Text, "single", true},
        {"aspect", ConfigType::Text, "16:9", true},
        {"map_size", ConfigType::Number, "30", true},
        {"touch_scenes", ConfigType::Text, "", true},
        {"pad", ConfigType::Text, "ds", true},
        {"analog", ConfigType::Bool, "1", true},
        {"stick_run", ConfigType::Bool, "1", true},
        {"camera_invert", ConfigType::Bool, "0", true},
        {"top_view", ConfigType::Bool, "0", true},
        {"top_zoom", ConfigType::Text, "middle", true},
        {"top_turn", ConfigType::Bool, "1", true},
        {"texture_dump", ConfigType::Bool, "0", true},
    };
    return keys;
}

const ConfigKey* config_key(const std::string& name) {
    for (const ConfigKey& k : config_keys())
        if (name == k.name) return &k;
    return nullptr;
}

namespace {

bool valid_utf8(const std::string& s) {
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (n == 0 || i + n > s.size() || (n > 1 && c < 0xC2 && n == 2)) return false;
        for (size_t k = 1; k < n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) >> 6) != 2) return false;
        i += n;
    }
    return true;
}

// Notepad's "ANSI" on a German or English Windows is Windows-1252; for the letters a path has (umlauts,
// accents) that is Latin-1.
std::string latin1_to_utf8(const std::string& s) {
    std::string out;
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (c < 0x80) {
            out += ch;
        } else {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

void append_utf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

struct Parser {
    const std::string& s;
    ConfigError& error;
    size_t i = 0;

    bool fail(const char* en, const char* de) {
        error.line = 1;
        size_t line_start = 0;
        for (size_t k = 0; k < i && k < s.size(); ++k)
            if (s[k] == '\n') {
                ++error.line;
                line_start = k + 1;
            }
        error.column = static_cast<int>(i - line_start) + 1;
        error.en = en;
        error.de = de;
        return false;
    }

    int line_at(size_t at) const {
        int line = 1;
        for (size_t k = 0; k < at; ++k) line += s[k] == '\n';
        return line;
    }

    // Spaces, line ends and comments.
    bool skip() {
        while (i < s.size()) {
            const char c = s[i];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++i;
            } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') {
                while (i < s.size() && s[i] != '\n') ++i;
            } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '*') {
                const size_t end = s.find("*/", i + 2);
                if (end == std::string::npos) return fail("a /* comment does not end (*/ is missing)", "ein /*-Kommentar endet nicht (*/ fehlt)");
                i = end + 2;
            } else {
                break;
            }
        }
        return true;
    }

    // After a backslash and a quote: does the string end here? ("D:\Spiele\" with a single backslash.)
    bool ends_after(size_t quote) const {
        size_t k = quote + 1;
        while (k < s.size() && (s[k] == ' ' || s[k] == '\t')) ++k;
        return k >= s.size() || s[k] == ',' || s[k] == '}' || s[k] == ']' || s[k] == ':' || s[k] == '\r' || s[k] == '\n' ||
               s[k] == '/';
    }

    bool string(std::string& out) {
        ++i;  // the opening quote
        while (i < s.size()) {
            const char c = s[i];
            if (c == '"') {
                ++i;
                return true;
            }
            if (c == '\n' || c == '\r') return fail("a text does not end on its line (a \" is missing)", "ein Text endet nicht in seiner Zeile (ein \" fehlt)");
            if (c == '\\' && i + 1 < s.size()) {
                const char n = s[i + 1];
                if (n == '"' && ends_after(i + 1)) {  // a path's last backslash, then the end
                    out += '\\';
                    i += 2;
                    return true;
                }
                if (n == '"' || n == '\\' || n == '/') {
                    out += n;
                    i += 2;
                    continue;
                }
                if (n == 'u' && i + 6 <= s.size()) {
                    uint32_t cp = 0;
                    bool ok = true;
                    for (size_t k = i + 2; k < i + 6; ++k) {
                        const char h = s[k];
                        cp = cp * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : (ok = false, 0));
                    }
                    if (ok) {
                        i += 6;
                        if (cp >= 0xD800 && cp < 0xDC00 && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                            uint32_t lo = 0;
                            bool ok2 = true;
                            for (size_t k = i + 2; k < i + 6; ++k) {
                                const char h = s[k];
                                lo = lo * 16 + (h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : (ok2 = false, 0));
                            }
                            if (ok2 && lo >= 0xDC00 && lo < 0xE000) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                i += 6;
                            }
                        }
                        append_utf8(out, cp);
                        continue;
                    }
                }
                // Anything else (\n, \t, \S ...): a backslash of a Windows path, kept as it is.
                out += '\\';
                ++i;
                continue;
            }
            out += c;
            ++i;
        }
        return fail("a text does not end (a \" is missing)", "ein Text endet nicht (ein \" fehlt)");
    }

    bool nested() {
        const char open = s[i];
        int depth = 0;
        std::string scratch;
        while (i < s.size()) {
            if (!skip()) return false;
            if (i >= s.size()) break;
            const char c = s[i];
            if (c == '"') {
                scratch.clear();
                if (!string(scratch)) return false;
                continue;
            }
            if (c == '{' || c == '[') ++depth;
            if (c == '}' || c == ']') --depth;
            ++i;
            if (depth == 0) return true;
        }
        return fail(open == '{' ? "a { does not end (} is missing)" : "a [ does not end (] is missing)",
                    open == '{' ? "eine { endet nicht (} fehlt)" : "eine [ endet nicht (] fehlt)");
    }

    bool value(ConfigValue& v) {
        v.begin = i;
        v.line = line_at(i);
        const char c = i < s.size() ? s[i] : '\0';
        if (c == '"') {
            v.type = ConfigType::Text;
            if (!string(v.text)) return false;
        } else if (c == '-' || (c >= '0' && c <= '9')) {
            v.type = ConfigType::Number;
            size_t k = i + 1;
            while (k < s.size() && ((s[k] >= '0' && s[k] <= '9') || s[k] == '.' || s[k] == 'e' || s[k] == 'E' || s[k] == '+' || s[k] == '-')) ++k;
            v.text = s.substr(i, k - i);
            i = k;
        } else if (s.compare(i, 4, "true") == 0 || s.compare(i, 5, "false") == 0) {
            v.type = ConfigType::Bool;
            v.text = s[i] == 't' ? "1" : "0";
            i += s[i] == 't' ? 4 : 5;
        } else if (s.compare(i, 4, "null") == 0) {
            v.type = ConfigType::Text;
            i += 4;
        } else if (c == '{' || c == '[') {
            v.nested = true;
            if (!nested()) return false;
        } else {
            return fail("a value is expected here: a text in quotes, a number, true or false",
                        "hier fehlt ein Wert: ein Text in Anführungszeichen, eine Zahl, true oder false");
        }
        v.end = i;
        return true;
    }

    bool object(std::vector<ConfigValue>& out) {
        if (!skip()) return false;
        if (i >= s.size() || s[i] != '{') return fail("the file must start with {", "die Datei muss mit { beginnen");
        ++i;
        while (true) {
            if (!skip()) return false;
            if (i < s.size() && s[i] == '}') {
                ++i;
                break;
            }
            if (i >= s.size()) return fail("the closing } is missing", "die schließende } fehlt");
            if (s[i] != '"') return fail("a name in quotes is expected here, e.g. \"rom\"", "hier fehlt ein Name in Anführungszeichen, z. B. \"rom\"");
            ConfigValue v;
            v.key_begin = i;
            if (!string(v.key)) return false;
            if (!skip()) return false;
            if (i >= s.size() || s[i] != ':') return fail("a : is expected after the name", "nach dem Namen fehlt ein :");
            ++i;
            if (!skip()) return false;
            if (!value(v)) return false;
            out.push_back(std::move(v));
            if (!skip()) return false;
            if (i < s.size() && s[i] == ',') {
                ++i;
                continue;
            }
            if (i < s.size() && s[i] == '}') {
                ++i;
                break;
            }
            return fail("a comma or } is expected here (is the comma at the end of the line before missing?)",
                        "hier fehlt ein Komma oder } (fehlt das Komma am Ende der Zeile davor?)");
        }
        if (!skip()) return false;
        if (i < s.size()) return fail("there is more after the closing }", "nach der schließenden } steht noch etwas");
        return true;
    }
};

bool read_bytes(const std::filesystem::path& file, std::string& out) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// The text without a byte order mark, in UTF-8.
std::string normalized(const std::string& raw, bool& bom) {
    bom = raw.size() >= 3 && raw.compare(0, 3, "\xEF\xBB\xBF") == 0;
    std::string text = bom ? raw.substr(3) : raw;
    if (!valid_utf8(text)) text = latin1_to_utf8(text);
    return text;
}

bool write_atomically(const std::filesystem::path& file, const std::string& bytes) {
    std::filesystem::path tmp = file;
    tmp += ".new";
    {
        std::ofstream out(tmp, std::ios::binary);
        out << bytes;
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

// Sets one key in `text` (which parses).
void set_in_text(std::string& text, const std::vector<ConfigValue>& members, const std::string& key, const std::string& json,
                 const std::string& nl) {
    bool found = false;
    for (size_t m = members.size(); m-- > 0;) {  // from the back: earlier offsets stay right
        if (members[m].key != key) continue;
        text.replace(members[m].begin, members[m].end - members[m].begin, json);
        found = true;
    }
    if (found) return;
    const std::string member = json_quote(key) + ": " + json;
    if (members.empty()) {
        const size_t open = text.find('{'), close = text.rfind('}');
        text.replace(open, close - open + 1, "{" + nl + "  " + member + nl + "}");
        return;
    }
    const ConfigValue& last = members.back();
    const size_t line_start = text.rfind('\n', last.key_begin) == std::string::npos ? 0 : text.rfind('\n', last.key_begin) + 1;
    std::string indent = text.substr(line_start, last.key_begin - line_start);
    if (indent.find_first_not_of(" \t") != std::string::npos) indent = "  ";
    // A comma after the last value already (a trailing comma): the new member goes after it, with one too.
    size_t k = last.end;
    while (k < text.size() && (text[k] == ' ' || text[k] == '\t' || text[k] == '\r' || text[k] == '\n')) ++k;
    if (k < text.size() && text[k] == ',') {
        text.insert(k + 1, nl + indent + member + ",");
        return;
    }
    // Otherwise a comma after the value, the member after a comment that ends its line.
    size_t eol = text.find('\n', last.end);
    if (eol == std::string::npos) eol = text.size();
    if (eol > last.end && text[eol - 1] == '\r') --eol;
    const std::string rest = text.substr(last.end, eol - last.end);
    const size_t first = rest.find_first_not_of(" \t");
    const bool comment_only = first == std::string::npos || rest.compare(first, 2, "//") == 0;
    text.insert(last.end, ",");
    if (comment_only && first != std::string::npos) text.insert(eol + 1, nl + indent + member);
    else text.insert(last.end + 1, nl + indent + member);
}

}  // namespace

bool parse_config(const std::string& text, std::vector<ConfigValue>& out, ConfigError& error) {
    out.clear();
    Parser p{text, error};
    return p.object(out);
}

bool read_config(const std::filesystem::path& file, std::vector<ConfigValue>& out, ConfigError& error) {
    std::string raw;
    out.clear();
    if (!read_bytes(file, raw)) {
        error = {0, 0, "the file is missing or cannot be read", "die Datei fehlt oder lässt sich nicht lesen"};
        return false;
    }
    bool bom = false;
    return parse_config(normalized(raw, bom), out, error);
}

std::string config_error_text(const std::filesystem::path& file, const ConfigError& e, bool german) {
    const std::u8string u = file.u8string();
    std::string where(u.begin(), u.end());
    if (e.line > 0)
        where += (german ? ", Zeile " : ", line ") + std::to_string(e.line) + (german ? ", Spalte " : ", column ") +
                 std::to_string(e.column);
    return where + ": " + (german ? e.de : e.en);
}

std::string json_quote(const std::string& s) {
    std::string out = "\"";
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        if (ch == '"' || ch == '\\') {
            out += '\\';
            out += ch;
        } else if (c < 0x20) {
            static const char* const hex = "0123456789abcdef";
            out += "\\u00";
            out += hex[c >> 4];
            out += hex[c & 15];
        } else {
            out += ch;
        }
    }
    return out + "\"";
}

std::string config_json_value(const std::string& key, const std::string& text) {
    const ConfigKey* k = config_key(key);
    const ConfigType type = k ? k->type : ConfigType::Text;
    if (type == ConfigType::Bool)
        return text == "1" || text == "true" || text == "yes" || text == "on" || text == "ja" || text == "an" ? "true" : "false";
    if (type == ConfigType::Number) {
        bool number = !text.empty() && text.size() < 20;
        for (size_t i = 0; i < text.size() && number; ++i) number = (text[i] >= '0' && text[i] <= '9') || (i == 0 && text[i] == '-');
        if (number && text != "-") return text;
    }
    return json_quote(text);
}

bool save_config_settings(const std::filesystem::path& file, const std::vector<std::pair<std::string, std::string>>& values,
                          ConfigError* error) {
    std::string raw;
    const bool exists = read_bytes(file, raw);
    bool bom = false;
    std::string text = exists ? normalized(raw, bom) : "{\n}\n";
    const std::string nl = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    ConfigError e;
    std::vector<ConfigValue> members;
    for (const auto& [key, value] : values) {
        if (!parse_config(text, members, e)) {
            if (error) *error = e;
            return false;  // the player's file stays as it is
        }
        set_in_text(text, members, key, config_json_value(key, value), nl);
    }
    if (!parse_config(text, members, e)) {  // never written broken
        if (error) *error = e;
        return false;
    }
    return write_atomically(file, (bom ? "\xEF\xBB\xBF" : "") + text);
}

bool save_config_setting(const std::filesystem::path& file, const std::string& key, const std::string& text, ConfigError* error) {
    return save_config_settings(file, {{key, text}}, error);
}

std::string new_config_text(const std::vector<std::pair<std::string, std::string>>& values, const std::string& info,
                            const char* newline) {
    std::string out = std::string("{") + newline;
    if (!info.empty()) out += "  \"_info\": " + json_quote(info) + "," + newline;
    const std::vector<ConfigKey>& keys = config_keys();
    for (size_t i = 0; i < keys.size(); ++i) {
        std::string text = keys[i].default_value;
        for (const auto& [k, v] : values)
            if (k == keys[i].name) text = v;
        if (i > 0 && keys[i].game && !keys[i - 1].game) out += newline;  // the game's settings after a blank line
        out += std::string("  ") + json_quote(keys[i].name) + ": " + config_json_value(keys[i].name, text) +
               (i + 1 < keys.size() ? "," : "") + newline;
    }
    return out + "}" + newline;
}

}  // namespace ds
