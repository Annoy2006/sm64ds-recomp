// The game program: the runtime, the generated code (modules.cpp and the module files) and this main.
// The launcher builds it on the user's machine and starts it.
//
//   game --rom FILE [--extract DIR] [--save FILE] [--seconds N] [--frames N] [--game-language en|fr|de|it|es]
//        [--virtual] [--status N] [--dump ADDR COUNT] [--screenshots DIR] [--shot-every FRAMES]
//        [--window] [--scale N] [--fullscreen] [--volume PERCENT] [--wav FILE] [--resolution N|auto]
//        [--layout single|dual] [--aspect 16:9|4:3] [--map-size PERCENT] [--touch-scenes LIST] [--wide]
//        [--pad ds|xbox] [--analog 1|0] [--stick-run 1|0] [--camera-invert 0|1] [--renderer gpu|cpu]
//        [--top-view 0|1] [--top-zoom near|middle|far] [--top-turn 1|0] [--ui-language en|de]
//
// Without arguments it reads them from game_settings.txt next to it (one "name=value" per line, UTF-8:
// rom, extract, save, screenshots, scale, fullscreen, volume, resolution, layout, aspect, map_size, touch_scenes, pad, analog,
// stick_run, camera_invert, renderer, top_view, top_zoom, top_turn, language (the program's: --ui-language),
// game_language, seconds, log), shows the window and writes the log to `log`. What is chosen in the window
// (F10) is saved back into the file. Another game language chosen there starts the game again (kGameRestart).
// The launcher writes that file, so the game can be started by itself.

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>

// Laptops with two graphics chips: the strong one for the 3D frames (NVIDIA Optimus, AMD PowerXpress
// read these from the program; elsewhere they mean nothing).
extern "C" {
__declspec(dllexport) unsigned long NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;
}
#endif

#include "config_json.hpp"
#include "crash.hpp"
#include "game.hpp"
#include "lang.hpp"
#include "log.hpp"
#include "scene.hpp"

extern const recomp::ModuleInfo* const recomp_modules[];
extern const size_t recomp_module_count;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: game --rom FILE [--extract DIR] [--save FILE] [--seconds N] [--frames N] [--game-language LANG]\n"
                 "            [--virtual] [--status N] [--dump ADDR COUNT] [--screenshots DIR] [--shot-every FRAMES] [--shot-pairs]\n"
                 "            [--window] [--scale N] [--fullscreen] [--volume PERCENT] [--wav FILE] [--resolution N|auto]\n"
                 "            [--resolution-at SECONDS] [--input FRAME+FRAMES=WHAT,...]\n"
                 "            [--layout single|dual] [--aspect 16:9|4:3] [--map-size PERCENT] [--touch-scenes LIST] [--wide]\n"
                 "            [--pad ds|xbox] [--analog 1|0] [--stick-run 1|0] [--camera-invert 0|1] [--renderer gpu|cpu]\n"
                 "            [--top-view 0|1] [--top-zoom near|middle|far] [--top-turn 1|0] [--ui-language en|de]\n"
                 "            [--textures DIR] [--texture-dump 0|1] [--models DIR]\n"
                 "  --textures: replacement textures in DIR/ersetzen (name__IDENTITY.png); F5 in the window looks again\n"
                 "  --models: replacement models, the *.smdl files the launcher made in DIR\n"
                 "  --texture-dump: 1: each texture drawn is written to DIR/gesehen once, named for DIR/ersetzen\n"
                 "  --layout: single (one big picture, the other small at the bottom right; default) or dual (both screens)\n"
                 "  --aspect: the big picture 16:9 (the 3D wider; default) or 4:3; --map-size: the small one, 15-50%% of the height\n"
                 "  --touch-scenes: the scenes (class names, NAME* for a prefix) in which the touchscreen is big\n"
                 "  --pad: the gamepad's buttons by their place as on the DS (ds; default) or by their letters (xbox)\n"
                 "  --analog: 1 (default): the left stick stepless in the courses (the game's touch stick); 0: 8 directions\n"
                 "  --stick-run: with --analog 0, 1 (default): the left stick all the way out also holds Y (run); 0: not\n"
                 "  --camera-invert: 0 (default): the right stick pushed right turns the view right; 1: left\n"
                 "  --top-view: 1: the small picture shows the 3D world from above instead of the touchscreen (V)\n"
                 "  --top-zoom: how far it reaches, near, middle (default) or far (also nah, mittel, weit); --top-turn:\n"
                 "              1 (default) its up turns with the camera, 0 fixed\n"
                 "  --game-language: the game's, en (default), fr, de, it or es (also --language, or the firmware's 1-5)\n"
                 "  --ui-language: the window's texts and this program's messages, en (default) or de\n"
                 "  --renderer: the window's large 3D frames on the graphics card (gpu; default, OpenGL 3.3) or the processor (cpu)\n"
                 "  --wide: without a window, draw the 3D frame 16:9 as well from --resolution-at on (last-hires.png)\n"
                 "  --volume: sound in the window, 0 for none (default 100); --wav: record the sound into FILE\n"
                 "  --resolution: the 3D frame at 1-8 times the DS's resolution, auto: as large as the window shows it\n"
                 "    (default auto with a window, 1 without; without a window, last-hires.png shows it)\n"
                 "  --resolution-at: without a window, start drawing it large after SECONDS (default 0)\n"
                 "  --input: without a window, hold buttons or touch at fixed frames: WHAT is A B X Y L R START SELECT\n"
                 "           UP DOWN LEFT RIGHT or touch:X:Y, several joined by '&' (\"300+10=touch:128:96,600+5=A\")\n");
    return ds::kGameSetup;
}

// The arguments as paths: on Windows from the wide command line, so file names outside the ANSI code page work.
std::vector<std::filesystem::path> arguments(int argc, char** argv) {
    std::vector<std::filesystem::path> out;
#ifdef _WIN32
    (void)argc;
    (void)argv;
    int n = 0;
    if (wchar_t** w = CommandLineToArgvW(GetCommandLineW(), &n)) {
        for (int i = 1; i < n; ++i) out.emplace_back(w[i]);
        LocalFree(w);
    }
#else
    for (int i = 1; i < argc; ++i) out.emplace_back(argv[i]);
#endif
    return out;
}

std::filesystem::path executable_dir() {
#ifdef _WIN32
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
    buf.resize(n);
    return std::filesystem::path(buf).parent_path();
#else
    std::error_code ec;
    return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
#endif
}

std::filesystem::path utf8_path(const std::string& s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }

// The arguments of one setting (config.json's key or game_settings.txt's), in `out`. False if the game
// does not know the key.
bool setting_arguments(const std::string& key, const std::string& value, std::vector<std::filesystem::path>& out) {
    if (key == "extract" || key == "save" || key == "screenshots" || key == "textures" || key == "models") {
        out.emplace_back("--" + key);
        out.push_back(utf8_path(value));
    } else if (key == "scale" || key == "seconds" || key == "volume" || key == "resolution" || key == "layout" ||
               key == "aspect" || key == "map_size" || key == "touch_scenes" || key == "pad" || key == "analog" ||
               key == "stick_run" || key == "camera_invert" || key == "renderer" || key == "texture_dump" ||
               key == "top_view" || key == "top_zoom" || key == "top_turn" || key == "game_language") {
        std::string option = "--" + key;
        for (char& c : option)
            if (c == '_') c = '-';
        out.emplace_back(option);
        out.push_back(utf8_path(value));
    } else if (key == "language") {
        out.emplace_back("--ui-language");
        out.push_back(utf8_path(value));
    } else if (key == "fullscreen") {
        bool on = false;
        if (ds::parse_on_off(value, on) && on) out.emplace_back("--fullscreen");
    } else {
        return false;
    }
    return true;
}

struct SettingsFile {
    std::vector<std::filesystem::path> args;  // empty if game_settings.txt is missing
    std::filesystem::path log;                // where stderr goes
    std::filesystem::path config;             // config.json, if game_settings.txt names one
    bool config_read = false;
    ds::ConfigError config_error;
    std::vector<std::string> notes;           // for the log: keys left out
};

// game_settings.txt (the paths the launcher wrote) and the config.json it names (the player's settings)
// as arguments; config.json's come later, so they count.
SettingsFile settings_arguments(const std::filesystem::path& file) {
    SettingsFile s;
    std::ifstream in(file, std::ios::binary);
    if (!in) return s;
    s.args.emplace_back("--window");
    std::filesystem::path rom;
    for (std::string line; std::getline(in, line);) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (line.empty() || line[0] == '#' || eq == std::string::npos) continue;
        const std::string key = line.substr(0, eq), value = line.substr(eq + 1);
        if (key == "rom") rom = utf8_path(value);
        else if (key == "log") s.log = utf8_path(value);
        else if (key == "config") s.config = utf8_path(value);
        else setting_arguments(key, value, s.args);
    }
    if (!s.config.empty()) {
        std::vector<ds::ConfigValue> members;
        s.config_read = ds::read_config(s.config, members, s.config_error);
        for (const ds::ConfigValue& m : s.config_read ? members : std::vector<ds::ConfigValue>{}) {
            if (m.key.empty() || m.key[0] == '_') continue;
            const ds::ConfigKey* k = ds::config_key(m.key);
            if (m.nested) {
                s.notes.push_back("config.json: " + m.key + " has a list or object, left out");
            } else if (k && k->game) {
                setting_arguments(m.key, m.text, s.args);
            } else if (m.key == "rom") {
                // The ROM the game was built from, unless it is no longer there (moved, and the path in
                // config.json changed with it).
                std::error_code ec;
                const std::filesystem::path p = utf8_path(m.text);
                const std::filesystem::path from_config = p.is_absolute() ? p : s.config.parent_path() / p;
                if (!m.text.empty() && !std::filesystem::is_regular_file(rom, ec) && std::filesystem::is_regular_file(from_config, ec))
                    rom = from_config;
            } else if (!k) {
                s.notes.push_back("config.json: unknown key \"" + m.key + "\", left out");
            }
        }
    }
    if (!rom.empty()) {
        s.args.insert(s.args.begin(), rom);
        s.args.insert(s.args.begin(), "--rom");
    }
    return s;
}

}  // namespace

int main(int argc, char** argv) {
    ds::GameOptions options;
    uint32_t dump_addr = 0, dump_count = 0;
    bool resolution_given = false, texture_dump = false;
    std::filesystem::path textures;
    std::vector<std::filesystem::path> args = arguments(argc, argv);
    // Started by itself (double click, Spielen.bat): the settings the launcher wrote.
    const bool from_settings = args.empty();
    std::filesystem::path log_file;
    SettingsFile settings_file;
    if (from_settings) {
#ifdef _WIN32
        SetConsoleOutputCP(CP_UTF8);
#endif
        const std::filesystem::path settings = executable_dir() / "game_settings.txt";
        settings_file = settings_arguments(settings);
        args = settings_file.args;
        log_file = settings_file.log;
        // F10 saves into config.json (into game_settings.txt for one from before 0.25).
        options.frontend.settings_file = settings_file.config.empty() ? settings : settings_file.config;
        if (args.empty()) {
            // No settings, so no language either: both.
            std::printf("No settings found (%s).\nPlease run SM64DS-Recomp.exe first; it builds the game and makes them.\n\n"
                        "Keine Einstellungen gefunden.\nBitte zuerst SM64DS-Recomp.exe ausführen; es baut das Spiel und legt sie an.\n",
                        reinterpret_cast<const char*>(settings.u8string().c_str()));
            std::getchar();
            return ds::kGameSetup;
        }
    }
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string a = args[i].string();
        auto value = [&]() -> const std::filesystem::path* { return i + 1 < args.size() ? &args[++i] : nullptr; };
        if (a == "--virtual" || a == "--window" || a == "--fullscreen" || a == "--shot-pairs" || a == "--wide") {
            if (a == "--virtual") options.mode = ds::ClockMode::Virtual;
            if (a == "--wide") options.wide = true;
            if (a == "--shot-pairs") options.screenshot_pairs = true;
            if (a == "--window") options.window = true;
            if (a == "--fullscreen") options.frontend.fullscreen = true;
            continue;
        }
        if (a == "--dump") {
            const auto* addr = value();
            const auto* count = value();
            if (!addr || !count) return usage();
            dump_addr = static_cast<uint32_t>(std::strtoul(addr->string().c_str(), nullptr, 16));
            dump_count = static_cast<uint32_t>(std::strtoul(count->string().c_str(), nullptr, 0));
            continue;
        }
        const std::filesystem::path* p = value();
        if (!p) return usage();
        const std::string v = a == "--rom" || a == "--extract" || a == "--save" || a == "--screenshots" || a == "--wav" || a == "--textures" ||
                                          a == "--models"
                                  ? std::string()
                                  : p->string();
        if (a == "--rom") options.rom_path = *p;
        else if (a == "--extract") options.extract_dir = *p;
        else if (a == "--save") options.save_path = *p;
        else if (a == "--screenshots") options.screenshot_dir = *p;
        else if (a == "--wav") options.wav_path = *p;
        else if (a == "--textures") textures = *p;
        else if (a == "--models") options.models_dir = *p;
        else if (a == "--texture-dump") {
            if (!ds::parse_on_off(v, texture_dump)) {
                std::fprintf(stderr, "--texture-dump: not \"%s\"\n", v.c_str());
                if (!from_settings) return usage();
            }
        }
        else if (a == "--volume") options.frontend.volume = std::atoi(v.c_str());
        else if (a == "--shot-every") options.screenshot_every = std::strtoull(v.c_str(), nullptr, 0);
        else if (a == "--seconds") options.seconds = std::atof(v.c_str());
        else if (a == "--frames") options.max_frames = std::strtoull(v.c_str(), nullptr, 0);
        else if (a == "--language" || a == "--game-language") {
            const int language = ds::parse_game_language(v);
            if (language < 0) {
                std::fprintf(stderr, "%s: en, fr, de, it or es, not \"%s\"\n", a.c_str(), v.c_str());
                if (!from_settings) return usage();
            } else {
                options.firmware.language = language;
            }
        }
        else if (a == "--ui-language") {
            if (!ds::parse_ui_lang(v, options.frontend.ui_lang)) {
                std::fprintf(stderr, "--ui-language: en or de, not \"%s\"\n", v.c_str());
                if (!from_settings) return usage();
            }
        }
        else if (a == "--status") options.status_interval = std::atof(v.c_str());
        else if (a == "--crash-test") options.crash_test = v;
        else if (a == "--restart-at") {  // test hook: FRAME:LANGUAGE
            const size_t colon = v.find(':');
            options.restart_at = std::strtoull(v.c_str(), nullptr, 0);
            options.restart_language = colon == std::string::npos ? -1 : ds::parse_game_language(v.substr(colon + 1));
            if (options.restart_at == 0 || options.restart_language < 0) return usage();
        }
        else if (a == "--scale") options.frontend.scale = std::atoi(v.c_str());
        else if (a == "--resolution-at") options.resolution_at = std::atof(v.c_str());
        else if (a == "--resolution") {
            options.frontend.resolution = ds::parse_resolution(v);
            if (options.frontend.resolution < 0) {
                std::fprintf(stderr, "--resolution: 1 to 8 or auto, not \"%s\"\n", v.c_str());
                if (!from_settings) return usage();
                options.frontend.resolution = 0;  // a mistyped setting: Auto rather than no game
            }
            resolution_given = true;
        }
        else if (a == "--layout" || a == "--aspect" || a == "--map-size" || a == "--pad" || a == "--analog" ||
                 a == "--stick-run" || a == "--camera-invert" || a == "--renderer" || a == "--top-view" || a == "--top-zoom" ||
                 a == "--top-turn") {
            // A mistyped setting from game_settings.txt keeps the default rather than stopping the game.
            bool ok = true;
            if (a == "--layout") ok = ds::parse_layout(v, options.frontend.layout);
            else if (a == "--aspect") ok = ds::parse_aspect(v, options.frontend.widescreen);
            else if (a == "--pad") ok = ds::parse_pad(v, options.frontend.pad);
            else if (a == "--analog") ok = ds::parse_on_off(v, options.frontend.analog);
            else if (a == "--stick-run") ok = ds::parse_on_off(v, options.frontend.stick_run);
            else if (a == "--camera-invert") ok = ds::parse_on_off(v, options.frontend.camera_invert);
            else if (a == "--renderer") ok = ds::parse_renderer(v, options.frontend.gpu);
            else if (a == "--top-view") ok = ds::parse_on_off(v, options.frontend.top_view);
            else if (a == "--top-turn") ok = ds::parse_on_off(v, options.frontend.top_turn);
            else if (a == "--top-zoom") {
                const int z = ds::parse_top_zoom(v);
                ok = z >= 0;
                if (ok) options.frontend.top_zoom = z;
            }
            else if (const int m = ds::parse_map_size(v); m > 0) options.frontend.map_size = m;
            else ok = false;
            if (!ok) {
                std::fprintf(stderr, "%s: not \"%s\"\n", a.c_str(), v.c_str());
                if (!from_settings) return usage();
            }
        }
        else if (a == "--touch-scenes") ds::set_touch_scenes(v);
        else if (a == "--input") {
            std::string error;
            options.input_script = ds::parse_input_script(v, error);
            if (!error.empty()) {
                std::fprintf(stderr, "--input: %s\n", error.c_str());
                return usage();
            }
        }
        else return usage();
    }
    if (options.rom_path.empty()) return usage();
    ds::set_ui_lang(options.frontend.ui_lang);
    options.frontend.game_language = options.firmware.language;
    if (from_settings && !log_file.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(log_file.parent_path(), ec);
#ifdef _WIN32
        const bool redirected = _wfreopen(log_file.c_str(), L"w", stderr) != nullptr;
#else
        const bool redirected = std::freopen(log_file.c_str(), "w", stderr) != nullptr;
#endif
        std::printf("%s\n", ds::tr("SM64DS-Recomp is running. Please leave this window open; close the game's window to end.",
                                   "SM64DS-Recomp läuft. Dieses Fenster bitte offen lassen; schließe das Spielfenster zum Beenden."));
        if (redirected) std::printf("%s%s\n", ds::tr("Log: ", "Protokoll: "), reinterpret_cast<const char*>(log_file.u8string().c_str()));
        std::fflush(stdout);
    }
    if (from_settings && !settings_file.config.empty()) {
        const std::string where = reinterpret_cast<const char*>(settings_file.config.u8string().c_str());
        if (settings_file.config_read) {
            std::fprintf(stderr, "settings: %s\n", where.c_str());
        } else {
            // The game starts with its defaults; F10 does not write into the broken file.
            const std::string error = ds::config_error_text(settings_file.config, settings_file.config_error, ds::ui_lang() == ds::UiLang::De);
            std::fprintf(stderr, "settings: %s\n", ds::config_error_text(settings_file.config, settings_file.config_error, false).c_str());
            std::printf("%s%s\n", ds::tr("config.json cannot be read, the game starts with the defaults: ",
                                          "config.json lässt sich nicht lesen, das Spiel startet mit den Voreinstellungen: "),
                        error.c_str());
            std::fflush(stdout);
            options.frontend.start_notice = settings_file.config_error.line > 0
                                                ? std::string(ds::tr("config.json: error in line ", "config.json: Fehler in Zeile ")) +
                                                      std::to_string(settings_file.config_error.line) +
                                                      ds::tr(", defaults used", ", Voreinstellungen")
                                                : std::string(ds::tr("config.json is missing: defaults used", "config.json fehlt: Voreinstellungen"));
        }
        for (const std::string& n : settings_file.notes) std::fprintf(stderr, "settings: %s\n", n.c_str());
    }
    // The textures folder: replacements in ersetzen/, with texture_dump each texture drawn into gesehen/.
    if (!textures.empty()) {
        options.textures_dir = textures / "ersetzen";
        if (texture_dump) options.textures_seen_dir = textures / "gesehen";
        std::error_code ec;
        std::filesystem::create_directories(options.textures_dir, ec);
    }
    // Without a window, high resolution only when asked for (Auto has no window to fit).
    if (!options.window && !resolution_given) options.frontend.resolution = 1;
    if (!options.window && options.frontend.resolution == 0) options.frontend.resolution = 1;

    recomp::Cpu cpu;
    ds::crash_handler_install(&cpu);
    int result = ds::run_game(cpu, options, recomp_modules, recomp_module_count);
    // Another game language chosen in the window: the game boots again in it, the window stays.
    while (result == ds::kGameRestart) {
        std::fprintf(stderr, "\n----- report -----\n%s\n----- started again -----\n", ds::game_report(cpu).c_str());
        options.firmware.language = ds::restart_game_language();
        options.frontend.game_language = options.firmware.language;
        options.restart_at = 0;  // the test hook once
        result = ds::run_game(cpu, options, recomp_modules, recomp_module_count);
    }
    if (result != ds::kGameSetup) {
        std::fprintf(stderr, "\n----- report -----\n%s", ds::game_report(cpu).c_str());
        for (uint32_t i = 0; i < dump_count; ++i) std::printf("%08x\n", recomp::read32(cpu, dump_addr + 4 * i));
    }
    std::fflush(stderr);
    if (from_settings && result != ds::kGameStopped) {
        std::printf(ds::tr("\nThe game ended with an error (code %d). What happened is in the log%s%s.\n"
                           "Press Enter to close.\n",
                           "\nDas Spiel wurde mit einem Fehler beendet (Code %d). Was passiert ist, steht im Protokoll%s%s.\n"
                           "Enter drücken zum Schließen.\n"),
                    result, log_file.empty() ? "" : ": ", reinterpret_cast<const char*>(log_file.u8string().c_str()));
        std::fflush(stdout);
        std::getchar();
    }
    return result;
}
