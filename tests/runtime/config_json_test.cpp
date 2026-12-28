// config.json (runtime/src/config_json.hpp): reading a file as a player writes it by hand (comments,
// single backslashes in Windows paths, a comma too many, Notepad's encodings), the error with line and
// column, and writing a value without touching the rest of the file.

#include "config_json.hpp"
#include "test.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace ds;

namespace {

#define CHECK_STR(a, b)                                                                                    \
    do {                                                                                                   \
        const std::string va_ = (a), vb_ = (b);                                                            \
        if (va_ != vb_) ::test::fail(__FILE__, __LINE__, std::string(#a) + ": \"" + va_ + "\" != \"" + vb_ + "\""); \
    } while (0)

const ConfigValue* find(const std::vector<ConfigValue>& v, const std::string& key) {
    const ConfigValue* hit = nullptr;
    for (const ConfigValue& m : v)
        if (m.key == key) hit = &m;
    return hit;
}

std::string value_of(const std::string& text, const std::string& key) {
    std::vector<ConfigValue> v;
    ConfigError e;
    if (!parse_config(text, v, e)) return "<parse error: " + e.en + ">";
    const ConfigValue* m = find(v, key);
    return m ? m->text : "<missing>";
}

fs::path temp_file(const char* name) {
    const fs::path p = fs::temp_directory_path() / ("sm64ds_config_" + std::string(name) + ".json");
    fs::remove(p);
    return p;
}

void write(const fs::path& p, const std::string& s) {
    std::ofstream out(p, std::ios::binary);
    out << s;
}

std::string read(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

}  // namespace

TEST(config_json_reads_values_and_types) {
    const std::string text =
        "{\n"
        "  \"rom\": \"C:\\\\Spiele\\\\Mario.nds\",\n"
        "  \"volume\": 80,\n"
        "  \"fullscreen\": true,\n"
        "  \"analog\": false,\n"
        "  \"touch_scenes\": \"\",\n"
        "  \"nothing\": null,\n"
        "  \"list\": [1, {\"a\": \"}\"}, 3],\n"
        "  \"obj\": {\"x\": [\"]\"]}\n"
        "}\n";
    std::vector<ConfigValue> v;
    ConfigError e;
    CHECK(parse_config(text, v, e));
    CHECK_EQ(v.size(), 8u);
    CHECK_STR(find(v, "rom")->text, "C:\\Spiele\\Mario.nds");
    CHECK(find(v, "rom")->type == ConfigType::Text);
    CHECK_EQ(find(v, "rom")->line, 2);
    CHECK_STR(find(v, "volume")->text, "80");
    CHECK(find(v, "volume")->type == ConfigType::Number);
    CHECK_STR(find(v, "fullscreen")->text, "1");
    CHECK(find(v, "fullscreen")->type == ConfigType::Bool);
    CHECK_STR(find(v, "analog")->text, "0");
    CHECK_STR(find(v, "touch_scenes")->text, "");
    CHECK_STR(find(v, "nothing")->text, "");
    CHECK(find(v, "list")->nested);
    CHECK(find(v, "obj")->nested);
    // The value's bytes, for writing.
    const ConfigValue* vol = find(v, "volume");
    CHECK_STR(text.substr(vol->begin, vol->end - vol->begin), "80");
    const ConfigValue* rom = find(v, "rom");
    CHECK_STR(text.substr(rom->begin, rom->end - rom->begin), "\"C:\\\\Spiele\\\\Mario.nds\"");
}

TEST(config_json_is_lenient_with_hand_edits) {
    // Single backslashes: as they look, also \n, \t, \b, \f, \r and \u without four hex digits.
    CHECK_STR(value_of("{\"rom\": \"C:\\Users\\name\\neu\\tests\\b\\f\\r\\users\\Mario.nds\"}", "rom"),
              "C:\\Users\\name\\neu\\tests\\b\\f\\r\\users\\Mario.nds");
    // A folder with a backslash at its end.
    CHECK_STR(value_of("{\"data\": \"D:\\Spiele\\\", \"x\": 1}", "data"), "D:\\Spiele\\");
    CHECK_STR(value_of("{\"data\": \"D:\\Spiele\\\"\n}", "data"), "D:\\Spiele\\");
    // An escaped quote in the middle stays one.
    CHECK_STR(value_of("{\"a\": \"say \\\"hi\\\" now\"}", "a"), "say \"hi\" now");
    // Forward slashes, \/ and \u.
    CHECK_STR(value_of("{\"rom\": \"C:/Spiele/M\\u00e4rio.nds\"}", "rom"), "C:/Spiele/M\xC3\xA4rio.nds");
    CHECK_STR(value_of("{\"a\": \"\\/x\\ud83d\\ude00\"}", "a"), "/x\xF0\x9F\x98\x80");
    // Comments, a comma too many, a byte order mark (via read_config below), CRLF.
    CHECK_STR(value_of("// my settings\r\n{\r\n  \"volume\": 50, // quieter\r\n  /* more\r\n  */ \"pad\": \"xbox\",\r\n}\r\n", "pad"),
              "xbox");
    // A key twice: the later one counts.
    CHECK_STR(value_of("{\"volume\": 50, \"volume\": 70}", "volume"), "70");

    const fs::path p = temp_file("bom");
    write(p, "\xEF\xBB\xBF{\"rom\": \"C:\\M\xC3\xA4rio.nds\"}");
    std::vector<ConfigValue> v;
    ConfigError e;
    CHECK(read_config(p, v, e));
    CHECK_STR(find(v, "rom")->text, "C:\\M\xC3\xA4rio.nds");
    // Latin-1 (Notepad's "ANSI"): ä is 0xE4 there.
    write(p, "{\"rom\": \"C:\\M\xE4rio.nds\"}");
    CHECK(read_config(p, v, e));
    CHECK_STR(find(v, "rom")->text, "C:\\M\xC3\xA4rio.nds");
    fs::remove(p);
}

TEST(config_json_errors_name_line_and_column) {
    std::vector<ConfigValue> v;
    ConfigError e;
    // The comma at the end of line 2 is missing.
    CHECK(!parse_config("{\n  \"volume\": 50\n  \"pad\": \"ds\"\n}\n", v, e));
    CHECK_EQ(e.line, 3);
    CHECK_EQ(e.column, 3);
    CHECK(e.en.find("comma") != std::string::npos);
    CHECK(e.de.find("Komma") != std::string::npos);
    CHECK(!parse_config("{\"rom\": \"C:\\Mario.nds}\n", v, e));
    CHECK_EQ(e.line, 1);
    CHECK(!parse_config("\"rom\": 1", v, e));
    CHECK(!parse_config("{\"rom\": C:\\Mario.nds}", v, e));
    CHECK(e.en.find("value") != std::string::npos);
    CHECK(!parse_config("{\"a\": 1} x", v, e));
    CHECK(!parse_config("{\"a\": 1 /* open", v, e));
    CHECK(!parse_config("", v, e));
    CHECK(parse_config("{}", v, e));
    CHECK(v.empty());

    const fs::path p = temp_file("missing");
    CHECK(!read_config(p, v, e));
    CHECK_EQ(e.line, 0);
    e = {3, 7, "x", "y"};
    const std::string en = config_error_text("config.json", e, false), de = config_error_text("config.json", e, true);
    CHECK_STR(en, "config.json, line 3, column 7: x");
    CHECK_STR(de, "config.json, Zeile 3, Spalte 7: y");
}

TEST(config_json_values_by_type) {
    CHECK_STR(config_json_value("fullscreen", "1"), "true");
    CHECK_STR(config_json_value("fullscreen", "0"), "false");
    CHECK_STR(config_json_value("analog", "true"), "true");
    CHECK_STR(config_json_value("volume", "80"), "80");
    CHECK_STR(config_json_value("volume", "laut"), "\"laut\"");
    CHECK_STR(config_json_value("map_size", "-1"), "-1");
    CHECK_STR(config_json_value("resolution", "4"), "\"4\"");
    CHECK_STR(config_json_value("rom", "C:\\a \"b\"\n"), "\"C:\\\\a \\\"b\\\"\\u000a\"");
    CHECK_STR(config_json_value("unknown", "1"), "\"1\"");
    CHECK(config_key("rom") && !config_key("rom")->game);
    CHECK(config_key("pad") && config_key("pad")->game);
    CHECK(!config_key("nope"));
}

TEST(config_json_save_changes_only_the_value) {
    const fs::path p = temp_file("save");
    const std::string before =
        "{\r\n"
        "  // the ROM\r\n"
        "  \"rom\": \"C:\\Spiele\\Mario.nds\",\r\n"
        "  \"volume\":   100 ,  // loud\r\n"
        "  \"pad\": \"ds\"\r\n"
        "}\r\n";
    write(p, before);
    CHECK(save_config_setting(p, "volume", "40"));
    std::string after = read(p);
    CHECK_STR(after,
              "{\r\n"
              "  // the ROM\r\n"
              "  \"rom\": \"C:\\Spiele\\Mario.nds\",\r\n"
              "  \"volume\":   40 ,  // loud\r\n"
              "  \"pad\": \"ds\"\r\n"
              "}\r\n");
    // A key that is not there: after the last one, with its comma, same indent and line ends.
    CHECK(save_config_settings(p, {{"fullscreen", "1"}, {"pad", "xbox"}}));
    after = read(p);
    CHECK_STR(after,
              "{\r\n"
              "  // the ROM\r\n"
              "  \"rom\": \"C:\\Spiele\\Mario.nds\",\r\n"
              "  \"volume\":   40 ,  // loud\r\n"
              "  \"pad\": \"xbox\",\r\n"
              "  \"fullscreen\": true\r\n"
              "}\r\n");
    // The path written by hand with single backslashes stays as it was.
    std::vector<ConfigValue> v;
    ConfigError e;
    CHECK(read_config(p, v, e));
    CHECK_STR(find(v, "rom")->text, "C:\\Spiele\\Mario.nds");
    // A path set by the program: escaped.
    CHECK(save_config_setting(p, "rom", "D:\\Neu\\M\xC3\xA4rio.nds"));
    CHECK(read(p).find("\"rom\": \"D:\\\\Neu\\\\M\xC3\xA4rio.nds\",") != std::string::npos);
    CHECK(read_config(p, v, e));
    CHECK_STR(find(v, "rom")->text, "D:\\Neu\\M\xC3\xA4rio.nds");

    // After a comment at the end of the last line, a comma too many, an empty object.
    write(p, "{\n  \"volume\": 1 // last\n}\n");
    CHECK(save_config_setting(p, "pad", "ds"));
    CHECK_STR(read(p), "{\n  \"volume\": 1, // last\n  \"pad\": \"ds\"\n}\n");
    write(p, "{\n\t\"volume\": 1,\n}\n");
    CHECK(save_config_setting(p, "pad", "ds"));
    CHECK_STR(read(p), "{\n\t\"volume\": 1,\n\t\"pad\": \"ds\",\n}\n");
    write(p, "{}");
    CHECK(save_config_setting(p, "volume", "5"));
    CHECK_STR(read(p), "{\n  \"volume\": 5\n}");
    write(p, "{\"a\": 1, \"volume\": 2}");
    CHECK(save_config_setting(p, "pad", "ds"));
    CHECK(read_config(p, v, e));
    CHECK_STR(find(v, "pad")->text, "ds");
    CHECK_STR(find(v, "a")->text, "1");

    // A byte order mark stays; a file in Latin-1 comes back as UTF-8.
    write(p, "\xEF\xBB\xBF{\"volume\": 1}");
    CHECK(save_config_setting(p, "volume", "2"));
    CHECK_STR(read(p), "\xEF\xBB\xBF{\"volume\": 2}");
    write(p, "{\"rom\": \"C:\\M\xE4rio.nds\", \"volume\": 1}");
    CHECK(save_config_setting(p, "volume", "2"));
    CHECK_STR(read(p), "{\"rom\": \"C:\\M\xC3\xA4rio.nds\", \"volume\": 2}");

    // A file that does not parse stays as it is.
    const std::string broken = "{\n  \"volume\": 1\n  \"pad\": \"ds\"\n}\n";
    write(p, broken);
    ConfigError err;
    CHECK(!save_config_setting(p, "volume", "2", &err));
    CHECK_EQ(err.line, 3);
    CHECK_STR(read(p), broken);
    CHECK(!fs::exists(fs::path(p.string() + ".new")));

    // A missing file is made.
    fs::remove(p);
    CHECK(save_config_setting(p, "volume", "3"));
    CHECK(read_config(p, v, e));
    CHECK_STR(find(v, "volume")->text, "3");
    fs::remove(p);
}

TEST(config_json_new_file_has_every_key) {
    const std::string text = new_config_text({{"rom", "C:\\Spiele\\Mario.nds"}, {"language", "de"}, {"fullscreen", "1"}},
                                             "See README.txt", "\r\n");
    std::vector<ConfigValue> v;
    ConfigError e;
    CHECK(parse_config(text, v, e));
    CHECK_EQ(v.size(), config_keys().size() + 1);
    CHECK_STR(v[0].key, "_info");
    CHECK_STR(v[0].text, "See README.txt");
    for (const ConfigKey& k : config_keys()) {
        const ConfigValue* m = find(v, k.name);
        CHECK(m != nullptr);
        if (!m) continue;
        CHECK(m->type == k.type);
    }
    CHECK_STR(find(v, "rom")->text, "C:\\Spiele\\Mario.nds");
    CHECK_STR(find(v, "language")->text, "de");
    CHECK_STR(find(v, "fullscreen")->text, "1");
    CHECK_STR(find(v, "volume")->text, "100");
    CHECK_STR(find(v, "test_run_seconds")->text, "60");
    CHECK_STR(find(v, "top_zoom")->text, "middle");
    CHECK(text.find("\r\n") != std::string::npos);
    CHECK(text.find("\"rom\": \"C:\\\\Spiele\\\\Mario.nds\",\r\n") != std::string::npos);
}
