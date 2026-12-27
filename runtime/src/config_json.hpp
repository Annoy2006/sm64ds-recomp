// config.json: the player's paths and settings in one file next to SM64DS-Recomp.exe. The launcher reads
// it (which ROM, where the data goes, the test run), the game reads it at its start (everything F10 shows)
// and F10 writes its changes back into it.
//
// A flat JSON object. The reader is lenient with a file edited by hand: // and /* */ comments, a comma
// before the closing brace, a byte order mark, a file in Latin-1 (Notepad's "ANSI", turned into UTF-8)
// and single backslashes in Windows paths ("C:\Spiele\sm64ds.nds" reads as it looks; "\\", "\"", "\/"
// and "\uXXXX" are the escapes it knows). Writing changes only the bytes of the value that changes, so
// the player's layout and comments stay.
#pragma once

#include <filesystem>
#include <string>
#include <utility>
#include <vector>

namespace ds {

enum class ConfigType { Text, Number, Bool };

struct ConfigKey {
    const char* name;
    ConfigType type;
    const char* default_value;  // as a setting's text: "1"/"0" for a Bool
    bool game;                  // the game reads it; otherwise only the launcher does
};

// Every key config.json knows, in the order of a new file.
const std::vector<ConfigKey>& config_keys();
const ConfigKey* config_key(const std::string& name);

struct ConfigValue {
    std::string key;
    std::string text;  // a string's content, a number as written, "1"/"0" for true/false, "" for null
    ConfigType type = ConfigType::Text;  // as written; null and nested values count as Text
    bool nested = false;                 // an object or array: skipped, text empty
    size_t key_begin = 0;                // where its name starts
    size_t begin = 0, end = 0;           // the value's bytes in the (UTF-8) text
    int line = 0;
};

struct ConfigError {
    int line = 0, column = 0;
    std::string en, de;  // what is wrong, in English and German
};

// The top-level members of `text`, in file order (a key given twice: the later one counts).
bool parse_config(const std::string& text, std::vector<ConfigValue>& out, ConfigError& error);

// Reads and parses `file`. False if it is missing (error.line 0) or does not parse.
bool read_config(const std::filesystem::path& file, std::vector<ConfigValue>& out, ConfigError& error);

// "config.json, line 3, column 7: ..." in the chosen language.
std::string config_error_text(const std::filesystem::path& file, const ConfigError& error, bool german);

std::string json_quote(const std::string& s);

// A setting's text as JSON of its key's type: "1" -> true for a Bool, a number for a Number, else a string.
std::string config_json_value(const std::string& key, const std::string& text);

// Sets each key in `file` to its text (converted by config_json_value), in one read and one write; a key
// that is not there goes in before the closing brace. A file that does not parse stays as it is (false,
// with `error`); a missing file is made.
bool save_config_settings(const std::filesystem::path& file, const std::vector<std::pair<std::string, std::string>>& values,
                          ConfigError* error = nullptr);
bool save_config_setting(const std::filesystem::path& file, const std::string& key, const std::string& text,
                         ConfigError* error = nullptr);

// A new file: every key of config_keys() at its default, `values` in place of the defaults, `info` first as
// "_info". Lines end with `newline`.
std::string new_config_text(const std::vector<std::pair<std::string, std::string>>& values, const std::string& info,
                            const char* newline = "\n");

}  // namespace ds
