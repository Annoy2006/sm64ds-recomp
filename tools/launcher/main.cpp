// SM64DS-Recomp: the program the user starts. It asks for the ROM (the user's own dump), extracts it with
// dsd, checks whether the configuration of the SM64DS decompilation project fits this ROM (otherwise
// dsd init creates one), recompiles all game code to C++, builds the game program with a C++ compiler
// (on Windows the pinned llvm-mingw, downloaded once), starts it for a test run and writes a report.
//
// Everything derived from the ROM stays in the data folder next to the program.
//
//   SM64DS-Recomp [--rom FILE] [--choose-rom] [--data DIR] [--dsd FILE] [--decomp-config FILE]
//                 [--extracted DIR] [--cxx FILE] [--runtime DIR] [--game-seconds N] [--no-build] [--yes]

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <optional>
#include <map>
#include <set>
#include <sstream>

#include "build_game.hpp"
#include "config.hpp"
#include "export.hpp"
#include "replace.hpp"
#include "platform.hpp"
#include "program.hpp"
#include "rom_info.hpp"
#include "yaml.hpp"

namespace fs = std::filesystem;
using namespace launcher;

namespace {

constexpr const char* kVersion = "0.23";
constexpr const char* kStampName = ".sm64ds-recomp-source";

struct Options {
    std::optional<fs::path> rom, data, dsd, decomp_config, extracted, cxx, runtime, sdl3;
    std::optional<std::string> fetch_toolchain;  // test hook: only download and unpack llvm-mingw from this URL
    double game_seconds = 60;
    bool no_build = false;  // stop after the recompilation
    bool choose_rom = false;
    bool export_textures = false;  // only export the pictures (data/textures/export), then stop
    bool convert_models = false;   // only turn the user's models (data/modelle) into replacements, then stop
    bool yes = false;  // no questions, no pause: for tests and scripts
};

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// Console output that also goes into the report.
class Report {
public:
    void title(const std::string& s) {
        line("");
        line(s);
        line(std::string(s.size(), '-'));
    }
    void line(const std::string& s) {
        std::cout << s << "\n" << std::flush;
        text_ += s + "\n";
    }
    void write(const fs::path& path) const {
        std::ofstream out(path, std::ios::binary);
        out << text_;
    }

private:
    std::string text_;
};

std::string hex(uint64_t v, int width) {
    std::ostringstream s;
    s << std::hex << std::setw(width) << std::setfill('0') << v;
    return s.str();
}

std::string upper_hex(uint64_t v, int width) {
    std::string s = hex(v, width);
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

std::string now_text() {
    const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    char buf[32];
    std::strftime(buf, sizeof buf, "%Y-%m-%d %H:%M", std::localtime(&t));
    return buf;
}

std::string read_text(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::ostringstream s;
    s << in.rdbuf();
    return s.str();
}

// The last lines of a log file, to show what went wrong.
std::string log_tail(const fs::path& log, size_t lines = 12) {
    const std::string text = read_text(log);
    size_t pos = text.size();
    for (size_t n = 0; n <= lines && pos > 0;) {
        pos = text.rfind('\n', pos - 1);
        if (pos == std::string::npos) {
            pos = 0;
            break;
        }
        ++n;
    }
    return text.substr(pos);
}

bool ask(const Options& opt, const std::string& question, bool default_yes) {
    if (opt.yes) return default_yes;
    std::cout << question << (default_yes ? " [J/n] " : " [j/N] ") << std::flush;
    std::string answer;
    if (!std::getline(std::cin, answer) || answer.empty()) return default_yes;
    return answer[0] == 'j' || answer[0] == 'J' || answer[0] == 'y' || answer[0] == 'Y';
}

// ---- Settings: the chosen ROM is remembered in data/settings.txt ------------------------------------

std::map<std::string, std::string> load_settings(const fs::path& data) {
    std::map<std::string, std::string> s;
    std::istringstream in(read_text(data / "settings.txt"));
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const size_t eq = line.find('=');
        if (eq != std::string::npos) s[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return s;
}

void save_settings(const fs::path& data, const std::map<std::string, std::string>& s) {
    std::ofstream out(data / "settings.txt", std::ios::binary);
    for (const auto& [k, v] : s) out << k << "=" << v << "\n";
}

fs::path pick_rom(const Options& opt, const fs::path& data) {
    if (opt.rom) return *opt.rom;
    const auto settings = load_settings(data);
    if (auto it = settings.find("rom"); it != settings.end() && !opt.choose_rom) {
        const fs::path saved = path_from_utf8(it->second);
        if (fs::exists(saved) && ask(opt, "Zuletzt gewähltes ROM: " + rc::path_text(saved) + "\nDieses verwenden?", true))
            return saved;
    }
    std::cout << "Bitte wähle deinen Dump von Super Mario 64 DS (.nds) aus ...\n" << std::flush;
    const auto chosen = choose_file("Super Mario 64 DS: eigenen ROM-Dump wählen", "DS-ROM", "*.nds");
    if (!chosen) throw Failure("Kein ROM gewählt.");
    return *chosen;
}

// ---- Steps -----------------------------------------------------------------------------------------

void describe_rom(Report& r, const fs::path& rom, const RomInfo& info) {
    r.title("ROM");
    r.line("Datei:           " + rc::path_text(rom));
    r.line("Titel:           " + info.title);
    r.line("Spielcode:       " + info.game_code + " (" + info.region() + "), Revision " + std::to_string(info.revision));
    r.line("Größe:           " + std::to_string(info.size) + " Bytes");
    r.line("CRC32:           " + upper_hex(info.crc32, 8));
    r.line(std::string("Header-Prüfsumme: ") + (info.header_ok() ? "ok" : "FALSCH (gespeichert " +
                                                     upper_hex(info.header_crc, 4) + ", berechnet " +
                                                     upper_hex(info.header_crc_computed, 4) + ")"));
    if (!info.header_ok()) r.line("WARNUNG: Der Header ist beschädigt. Ist der Dump vollständig?");
    if (!info.is_sm64ds())
        throw Failure("Das ist kein Super Mario 64 DS (Spielcode " + info.game_code + "). Bitte wähle den richtigen Dump.");
    if (info.game_code != "ASMP")
        r.line("Hinweis: Das ist nicht die EU-Version. Das Projekt ist für die EU-Version gedacht, der Rest läuft aber "
               "genauso.");
}

void extract_rom(Report& r, const Options& opt, const fs::path& dsd, const fs::path& rom, const RomInfo& info,
                 const fs::path& extract, const fs::path& logs) {
    r.title("Entpacken");
    const std::string stamp = std::to_string(info.size) + " " + upper_hex(info.crc32, 8);
    if (fs::exists(extract / "config.yaml") && read_text(extract / kStampName) == stamp) {
        r.line("Schon entpackt (" + rc::path_text(extract) + ").");
        return;
    }
    if (!fs::exists(dsd)) throw Failure("dsd fehlt: " + rc::path_text(dsd) + ". Bitte das ganze Paket entpacken.");
    fs::remove_all(extract);
    const fs::path log = logs / "dsd-extract.log";
    fs::remove(log);
    std::cout << "Entpacke das ROM mit dsd ...\n" << std::flush;
    std::vector<fs::path> args{"rom", "extract", "-r", rom, "-o", extract};
    int code = run_process(dsd, args, log);
    if (code != 0 && read_text(log).find("ARM7 BIOS") != std::string::npos) {
        r.line("Das ROM ist verschlüsselt (Secure Area). Zum Entschlüsseln braucht dsd das ARM7-BIOS deiner Konsole.");
        const auto bios = opt.yes ? std::nullopt
                                  : choose_file("ARM7-BIOS deiner eigenen Konsole wählen (biosnds7.rom)", "BIOS", "*.*");
        if (!bios) throw Failure("Ohne ARM7-BIOS lässt sich dieses ROM nicht entpacken.");
        fs::remove_all(extract);
        args.insert(args.end(), {"-7", *bios});
        code = run_process(dsd, args, log);
    }
    if (code != 0)
        throw Failure("dsd konnte das ROM nicht entpacken (Code " + std::to_string(code) + "). Ende des Protokolls " +
                      rc::path_text(log) + ":\n" + log_tail(log));
    if (!fs::exists(extract / "config.yaml")) throw Failure("dsd hat kein config.yaml geschrieben, siehe " + rc::path_text(log));
    std::ofstream(extract / kStampName, std::ios::binary) << stamp;
    r.line("Entpackt nach " + rc::path_text(extract) + ".");
}

// Compares the module hashes of a dsd config with the extracted ROM. Returns true if all match.
bool config_matches(Report& r, const fs::path& config, const fs::path& rom_config) {
    std::map<std::string, std::string> expected;
    const rc::YamlNode cfg = rc::load_yaml(config);
    auto take = [&](const rc::YamlNode& m) { expected[m.at("name").str()] = m.at("hash").str(); };
    take(cfg.at("main_module"));
    for (const char* key : {"autoloads", "overlays"})
        if (const rc::YamlNode* list = cfg.find(key); list && !list->is_null())
            for (const rc::YamlNode& m : list->list) take(m);

    std::vector<rc::ModuleSpec> specs;
    try {
        specs = rc::read_dsd_project(config, rom_config);
    } catch (const std::exception& e) {
        r.line("Die Module der Konfiguration passen nicht zum ROM: " + std::string(e.what()));
        return false;
    }
    size_t ok = 0;
    std::vector<std::string> differing;
    for (const rc::ModuleSpec& s : specs) {
        const std::string actual = fs::exists(s.binary) ? hex(fxhash64(rc::read_file(s.binary)), 16) : "fehlt";
        if (actual == expected[s.name]) ++ok;
        else differing.push_back(s.name);
    }
    r.line("Module mit gleicher Prüfsumme: " + std::to_string(ok) + " von " + std::to_string(specs.size()));
    if (!differing.empty()) {
        std::string list;
        for (size_t i = 0; i < differing.size() && i < 12; ++i) list += (i ? ", " : "") + differing[i];
        if (differing.size() > 12) list += ", ...";
        r.line("Abweichend: " + list);
    }
    return differing.empty();
}

fs::path choose_config(Report& r, const Options& opt, const fs::path& base, const fs::path& dsd,
                       const fs::path& rom_config, const fs::path& data, const fs::path& logs) {
    r.title("Konfiguration (Funktionsgrenzen und Namen)");
    const fs::path decomp = opt.decomp_config.value_or(base / "decomp/config/arm9/config.yaml");
    if (fs::exists(decomp)) {
        r.line("Prüfe die Konfiguration des SM64DS-Decomp-Projekts gegen dein ROM ...");
        if (config_matches(r, decomp, rom_config)) {
            r.line("Ergebnis: Sie passt zu deinem ROM. Die Funktionsnamen des Decomp-Projekts werden übernommen.");
            return decomp;
        }
        r.line("Ergebnis: Sie passt nicht zu deinem ROM (andere Version).");
    } else {
        r.line("Keine Decomp-Konfiguration gefunden (" + rc::path_text(decomp) + ").");
    }

    const fs::path own = data / "config" / "arm9" / "config.yaml";
    if (fs::exists(own) && config_matches(r, own, rom_config)) {
        r.line("Verwende die früher mit dsd init erzeugte Konfiguration.");
        return own;
    }
    r.line("Erzeuge eine eigene Konfiguration mit dsd init (das dauert einige Minuten) ...");
    fs::remove_all(data / "config");
    const fs::path log = logs / "dsd-init.log";
    fs::remove(log);
    const int code = run_process(dsd, {"init", "-r", rom_config, "-o", data / "config", "-b", data / "build"}, log);
    if (code != 0 || !fs::exists(own))
        throw Failure("dsd init ist fehlgeschlagen (Code " + std::to_string(code) + "). Ende des Protokolls " +
                      rc::path_text(log) + ":\n" + log_tail(log));
    r.line("Eigene Konfiguration erzeugt: " + rc::path_text(own));
    return own;
}

// `quiet`: a repeat after a learned entry; the report only gets problems, the rest goes to the console.
void recompile(Report& report, const fs::path& config, const fs::path& rom_config, const fs::path& gen,
               const fs::path& overrides, const fs::path& learned, bool quiet = false) {
    struct Sink {
        Report& report;
        bool quiet;
        void line(const std::string& s) {
            if (quiet) std::cout << s << "\n";
            else report.line(s);
        }
    } r{report, quiet};
    if (!quiet) report.title("Recompilation");
    rc::Program program;
    for (const rc::ModuleSpec& spec : rc::read_dsd_project(config, rom_config))
        program.modules.push_back(rc::load_module(spec));
    if (fs::exists(overrides)) {
        const auto list = rc::read_overrides(overrides);
        const auto missing = rc::apply_overrides(program, list);
        size_t replaced = 0, hooks = 0, replaced_found = 0, hooks_found = 0;
        for (const rc::Override& o : list) {
            const bool found = std::find(missing.begin(), missing.end(), o.module + ":" + o.function) == missing.end();
            (o.observes() ? hooks : replaced) += 1;
            (o.observes() ? hooks_found : replaced_found) += found ? 1 : 0;
        }
        r.line("Von der Runtime ersetzte Funktionen: " + std::to_string(replaced_found) + " von " + std::to_string(replaced));
        if (hooks)
            r.line("Von der Runtime beobachtete:       " + std::to_string(hooks_found) + " von " + std::to_string(hooks) +
                   " (Szenenwechsel für die Bildaufteilung, Analogstick, Kamera, Zoom)");
        for (const std::string& m : missing) r.line("  nicht gefunden: " + m);
    }
    const std::vector<rc::LearnedEntry> entries = rc::read_learned_entries(learned);
    if (!entries.empty()) {
        const auto problems = rc::apply_learned_entries(program, entries);
        r.line("Gelernte Einsprünge (" + rc::path_text(learned.filename()) + "): " + std::to_string(entries.size()));
        for (const std::string& p : problems) report.line("  nicht verwendet: " + p);
    }
    std::cout << program.modules.size() << " Module geladen, suche Einsprünge mitten in Funktionen ...\n" << std::flush;
    const size_t extra = rc::find_extra_entries(program);

    fs::create_directories(gen);
    std::vector<std::string> files;
    rc::EmitStats total;
    std::vector<std::string> notes;
    for (size_t i = 0; i < program.modules.size(); ++i) {
        const rc::Module& m = program.modules[i];
        const rc::EmitStats s = rc::emit_module(program, m, gen, 200, files);
        total.functions += s.functions;
        total.instructions += s.instructions;
        total.unresolved_tables += s.unresolved_tables;
        total.undefined += s.undefined;
        total.dynamic_calls += s.dynamic_calls;
        total.failed += s.failed;
        for (const std::string& e : s.errors) notes.push_back(m.name + ": nicht übersetzt: " + e);
        for (const std::string& u : s.untranslated) notes.push_back(m.name + ": nicht übersetzbarer Befehl in " + u);
        if (s.unresolved_tables || s.undefined)
            notes.push_back(m.name + ": " + std::to_string(s.unresolved_tables) + " unaufgelöste berechnete Sprünge, " +
                            std::to_string(s.undefined) + " nicht übersetzbare Befehle");
        std::cout << "\r  " << (i + 1) << "/" << program.modules.size() << " " << m.name << "          " << std::flush;
    }
    std::cout << "\n";
    rc::emit_program_files(program, gen, files);

    // Files of an earlier run that no longer belong to the output.
    const std::set<std::string> current(files.begin(), files.end());
    for (const fs::directory_entry& e : fs::directory_iterator(gen))
        if (e.path().extension() == ".cpp" && !current.count(rc::path_text(e.path().filename()))) fs::remove(e.path());

    r.line("Module:                          " + std::to_string(program.modules.size()));
    r.line("Funktionen:                      " + std::to_string(total.functions));
    r.line("Zusätzliche Einsprünge:          " + std::to_string(extra));
    r.line("Übersetzte Befehle:              " + std::to_string(total.instructions));
    r.line("Unaufgelöste berechnete Sprünge: " + std::to_string(total.unresolved_tables));
    r.line("Nicht übersetzbare Befehle:      " + std::to_string(total.undefined));
    r.line("Aufrufe an unbekannte Adressen:  " + std::to_string(total.dynamic_calls));
    r.line("Nicht übersetzte Funktionen:     " + std::to_string(total.failed));
    r.line("Erzeugte C++-Dateien:            " + std::to_string(files.size()) + " in " + rc::path_text(gen));
    for (const std::string& n : notes) r.line("  " + n);
}

// One start of the game program for a few seconds (no picture yet).
struct GameRun {
    int code = 0;
    std::vector<std::string> lines;             // the log
    std::optional<rc::LearnedEntry> missing;    // a call into code no recompiled function starts at
    std::vector<std::string> missing_context;   // the machine words the game logged with it
    std::vector<fs::path> screenshots;          // both screens every 5 seconds (frame_NNNNN.png) and at the end (last.png)
    bool hires_whole_run = false;               // the 3D frame was drawn large the whole run, not only at its end
};

// What the test run does by itself to get past the title screen, each half a second after a screenshot (one
// every 5 seconds): touch the lower screen, press A or Start.
// In 0.8 the title menu (Mario's head, below it VS., ABENTEUER, SPIELZIMMER) was up by frame 1600; the
// touch at frame 1830 is on ABENTEUER, the A presses after it go on through file select and the intro.
constexpr const char* kTestInput =
    "330+10=touch:128:136,630+5=A,930+5=START,1230+10=touch:128:96,1530+5=A,1830+10=touch:128:176,2130+5=A,"
    "2430+5=A,2730+5=A,3030+5=A,3330+5=A";

constexpr int kHiresScale = 4, kHiresSeconds = 15;

GameRun start_game(const Options& opt, const fs::path& exe, const fs::path& rom, const fs::path& extract,
                   const fs::path& data, const fs::path& logs, const std::string& game_code) {
    const fs::path log = logs / "game.log";
    fs::remove(log);
    fs::create_directories(data / "saves");
    // Screenshots of this run only: the ones of an earlier run go first.
    const fs::path shots = data / "screens";
    std::error_code ec;
    if (fs::is_directory(shots, ec))
        for (const auto& f : fs::directory_iterator(shots, ec))
            if (f.path().extension() == ".png") fs::remove(f.path(), ec);
    // The test run touches the screen and presses buttons on its own: it plays on a copy of the save file, so
    // the one the window uses stays as it is.
    const fs::path save = data / "saves" / (game_code + ".sav"), test_save = data / "saves" / "testlauf.sav";
    fs::remove(test_save, ec);
    if (fs::exists(save, ec)) fs::copy_file(save, test_save, ec);
    // The last seconds of the run also draw the 3D frame at 4x, to show what it costs on this computer.
    const int seconds = static_cast<int>(opt.game_seconds);
    const int hires_at = seconds > 2 * kHiresSeconds ? seconds - kHiresSeconds : 0;
    GameRun run;
    run.hires_whole_run = hires_at == 0;
    run.code = run_process(exe, {"--rom", rom, "--extract", extract, "--save", test_save,
                                 "--seconds", std::to_string(seconds), "--status", "2",
                                 "--screenshots", shots, "--shot-every", "300", "--shot-pairs", "--input", kTestInput,
                                 "--wav", logs / "testlauf.wav", "--resolution", std::to_string(kHiresScale),
                                 "--resolution-at", std::to_string(hires_at), "--wide", "--models", data / "modelle" / "gebaut"},
                           log);
    if (fs::is_directory(shots, ec))
        for (const auto& f : fs::directory_iterator(shots, ec))
            if (f.path().extension() == ".png") run.screenshots.push_back(f.path());
    std::sort(run.screenshots.begin(), run.screenshots.end());
    std::istringstream in(read_text(log));
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        run.lines.push_back(l);
        // "[runtime] missing entry: MODULE ADDR arm|thumb after MODULE:ADDR" (the last function entered)
        const std::string tag = "[runtime] missing entry: ";
        if (l.rfind(tag, 0) == 0) {
            std::istringstream words(l.substr(tag.size()));
            rc::LearnedEntry e;
            std::string addr, mode, after_word, after;
            if (words >> e.module >> addr >> mode >> after_word >> after && (mode == "arm" || mode == "thumb")) {
                e.addr = static_cast<uint32_t>(std::stoul(addr, nullptr, 16));
                e.thumb = mode == "thumb";
                e.note = "after " + after;
                run.missing = e;
            }
        } else if (run.missing && l.rfind("[runtime]   code at ", 0) == 0) {
            run.missing_context.push_back(l.substr(10));
        }
    }
    return run;
}

// The sound of the test run, from the report's "sound driver:" and "sound output:" lines.
void report_sound(Report& r, const GameRun& run, const fs::path& logs) {
    double rendered = -1, audible = 0, peak = 0;
    int master = -1;
    unsigned long long sequences = 0, ended = 0, notes = 0, no_instrument = 0, no_wave = 0, no_channel = 0;
    bool driver = false, ignored = false;
    for (const std::string& l : run.lines) {
        const size_t out = l.find("sound output: "), drv = l.find("sound driver: ");
        if (out != std::string::npos)
            std::sscanf(l.c_str() + out, "sound output: %lf s rendered, %lf s of it audible, peak %lf dB", &rendered, &audible, &peak);
        if (drv != std::string::npos)
            driver = std::sscanf(l.c_str() + drv,
                                 "sound driver: %llu sequences started (%llu ended), %llu notes (%llu without instrument, "
                                 "%llu without wave, %llu without a free channel)",
                                 &sequences, &ended, &notes, &no_instrument, &no_wave, &no_channel) == 6;
        ignored |= l.find("sound commands ignored") != std::string::npos;
        if (const size_t mv = l.find("; master volume "); out != std::string::npos && mv != std::string::npos)
            master = std::atoi(l.c_str() + mv + 16);
    }
    if (rendered < 0) return;  // the run ended before its report
    char buf[200];
    std::snprintf(buf, sizeof buf, "Ton: %.1f s erzeugt, davon %.1f s hörbar, lauteste Stelle %.1f dB.", rendered, audible, peak);
    r.line(buf);
    if (driver) {
        r.line("     " + std::to_string(sequences) + " Musikstücke und Geräusche (Sequenzen) gestartet, " + std::to_string(notes) +
               " Noten gespielt.");
        if (no_instrument + no_wave + no_channel > 0)
            r.line("     Nicht gespielt: " + std::to_string(no_instrument) + " Noten ohne Instrument, " + std::to_string(no_wave) +
                   " ohne Klangdaten, " + std::to_string(no_channel) + " ohne freien Kanal.");
    }
    const fs::path wav = logs / "testlauf.wav";
    std::error_code ec;
    if (fs::exists(wav, ec)) r.line("     Mitschnitt zum Anhören: " + rc::path_text(wav));
    if (ignored) {
        r.line("Aber: Das Spiel nummeriert seine Ton-Befehle anders als jede bekannte SDK-Version, darum hat die");
        r.line("Runtime sie nicht ausgeführt (im Protokoll: \"sound commands ignored\").");
    } else if (audible < 0.1 && rendered > 5) {
        r.line("Aber: Im Testlauf war nichts zu hören" +
               std::string(master == 0 ? " (die Master-Lautstärke steht auf 0)" : "") + ". Die ersten Ton-Befehle des");
        r.line("Spiels stehen im Protokoll (\"arm7: sound command\"); sie helfen, den Fehler zu finden.");
    }
}

// The high-resolution 3D frames of the test run, from the report's "3D high resolution:" line.
void report_hires(Report& r, const GameRun& run, const fs::path& shots) {
    int scale = 0, threads = 0;
    unsigned long long frames = 0, waits = 0;
    double avg = 0, longest = 0, wait = 0;
    bool found = false;
    for (const std::string& l : run.lines) {
        const size_t at = l.find("3D high resolution: ");
        if (at == std::string::npos) continue;
        found = std::sscanf(l.c_str() + at,
                            "3D high resolution: %dx, %llu frames drawn, %lf ms each on average (longest %lf) on %d threads; "
                            "the game waited for one %llu times, %lf ms per frame on average",
                            &scale, &frames, &avg, &longest, &threads, &waits, &wait) == 7;
    }
    if (!found || frames == 0) return;
    char buf[240];
    const std::string when = run.hires_whole_run ? "im ganzen Testlauf" : "in den letzten " + std::to_string(kHiresSeconds) + " s";
    std::snprintf(buf, sizeof buf, "3D in %dx Auflösung und 16:9 (%d x %d), probeweise %s: im Schnitt %.1f ms pro Bild", scale,
                  342 * scale, 192 * scale, when.c_str(), avg);
    r.line(buf);
    std::snprintf(buf, sizeof buf, "     (längstes %.1f ms) mit %d Threads.", longest, threads);
    r.line(buf);
    if (avg < 12)
        r.line("     Das reicht für 60 Bilder pro Sekunde; im Fenster stellt F10 die Auflösung ein (bis 8x).");
    else if (avg < 16.7)
        r.line("     Knapp genug für 60 Bilder pro Sekunde; höher als 4x wird es eng. Im Fenster: F10.");
    else
        r.line("     Zu langsam für 60 Bilder pro Sekunde: im Fenster mit F10 eine kleinere Stufe wählen.");
    // "3D widescreen: N lists made 16:9, M of them with the view widened at the sides"
    for (const std::string& l : run.lines) {
        unsigned long long lists = 0, widened = 0;
        const size_t at = l.find("3D widescreen: ");
        if (at == std::string::npos ||
            std::sscanf(l.c_str() + at, "3D widescreen: %llu lists made 16:9, %llu of them", &lists, &widened) != 2 || lists == 0)
            continue;
        r.line("     Breitbild: in " + std::to_string(widened) + " von " + std::to_string(lists) +
               " 3D-Bildern zeigte die Kamera seitlich mehr; in den");
        r.line("     übrigen (z. B. flache Menüs) bleibt das Bild in der Mitte, daneben die Hintergrundfarbe.");
    }
    std::error_code ec;
    if (fs::exists(shots / "last-hires.png", ec)) r.line("     Bild davon: " + rc::path_text(shots / "last-hires.png"));
}

// "scenes: N changes; NAME@FRAME[(touch)] ...": which scenes the game went through, and where the window
// shows the touchscreen big.
void report_scenes(Report& r, const GameRun& run) {
    for (const std::string& l : run.lines) {
        const size_t at = l.find("scenes: ");
        if (at != 0) continue;
        std::istringstream in(l.substr(8));
        std::string count, word;
        in >> count >> word;  // "N" "changes;"
        std::string list;
        int shown = 0;
        while (in >> word) {
            const size_t a = word.find('@');
            if (a == std::string::npos) continue;
            const bool touch = word.size() > 7 && word.compare(word.size() - 7, 7, "(touch)") == 0;
            const std::string name = word.substr(0, a);
            const std::string frame = word.substr(a + 1, (touch ? word.size() - 7 : word.size()) - a - 1);
            if (shown++ >= 12) continue;
            list += (list.empty() ? "" : ", ") + name + " (ab Bild " + frame + (touch ? ", Touchscreen groß" : "") + ")";
        }
        r.line("Szenen im Testlauf (" + count + " Wechsel" + (shown > 12 ? ", die ersten 12" : "") + "): " + list);
        r.line("     Im Fenster ist in Szenen mit \"Touchscreen groß\" das untere Bild groß, sonst klein unten rechts;");
        r.line("     Tab tauscht. Welche Szenen das sind, steht als touch_scenes in game_settings.txt.");
        return;
    }
}

void report_run(Report& r, const GameRun& run, const fs::path& logs) {
    switch (run.code) {
        case 0: {
            r.line("Ergebnis: Das Spiel lief bis zum Zeitlimit ohne Fehler der Runtime.");
            // "longest time without a change on the screens: N frames from frame F (until the end)"
            for (const std::string& l : run.lines) {
                const std::string tag = "longest time without a change on the screens: ";
                if (l.rfind(tag, 0) != 0 || l.find("(until the end)") == std::string::npos) continue;
                const size_t from = l.find("from frame ");
                const std::string frame = from == std::string::npos ? "?" : l.substr(from + 11, l.find(' ', from + 11) - from - 11);
                r.line("Aber: Seit Bild " + frame + " hat sich auf den Bildschirmen nichts mehr geändert, und es kam kein");
                r.line("neues 3D-Bild: Das Spiel hängt vermutlich. Wo seine Threads stehen, steht unten unter \"threads:\".");
            }
            break;
        }
        case 1: r.line("Ergebnis: Das Spiel hat etwas getan, das die Runtime noch nicht kann (Details unten)."); break;
        case 2: r.line("Ergebnis: Das Spiel ließ sich nicht starten (Details unten)."); break;
        case 3: r.line("Ergebnis: Das Spiel ist abgestürzt; wo, steht unten nach \"CRASH\"."); break;
        default: {
            const auto u = static_cast<uint32_t>(run.code);
            const std::string what = u == 0xC0000005u ? " (Speicherzugriffsfehler)"
                                     : u == 0xC00000FDu ? " (Stapelüberlauf)"
                                     : u == 0xC0000409u ? " (Abbruch)"
                                                        : "";
            r.line("Ergebnis: Das Spiel ist abgestürzt (Code 0x" + hex(u, 8) + what + ").");
            break;
        }
    }
    if (!run.screenshots.empty()) {
        r.line("Bildschirmfotos (oben der obere, darunter der untere Bildschirm), in " + rc::path_text(run.screenshots[0].parent_path()) + ":");
        std::string names;
        for (const fs::path& p : run.screenshots) names += (names.empty() ? "  " : ", ") + rc::path_text(p.filename());
        r.line(names);
        r.line("Ein grobes Textbild des letzten Bildes steht im Protokoll unter \"screens at frame\". Das Bild nach");
        r.line("jedem Foto ist dabei, weil manche Spiele 3D abwechselnd auf beide Bildschirme zeichnen.");
    }
    report_sound(r, run, logs);
    if (!run.screenshots.empty()) report_hires(r, run, run.screenshots[0].parent_path());
    report_scenes(r, run);
    // The whole log if short, otherwise its start and end (the report section is at the end).
    r.line("Protokoll (" + rc::path_text(logs / "game.log") + "):");
    const std::vector<std::string>& lines = run.lines;
    const size_t head = 100, tail = 300;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines.size() > head + tail && i == head) r.line("  [... " + std::to_string(lines.size() - head - tail) + " Zeilen ...]");
        if (lines.size() > head + tail && i >= head && i < lines.size() - tail) continue;
        r.line("  " + lines[i]);
    }
}

// What the game needs to start by itself (game_main.cpp reads game_settings.txt next to it when it has no
// arguments), and on Windows Spielen.bat next to the launcher, which starts it.
void write_game_settings(const fs::path& game_exe, const fs::path& rom, const fs::path& extract, const fs::path& data,
                         const std::string& game_code, const fs::path& base, bool default_data) {
    auto utf8 = [](const fs::path& p) {
        const std::u8string u = fs::absolute(p).u8string();
        return std::string(u.begin(), u.end());
    };
    const fs::path file = game_exe.parent_path() / "game_settings.txt";
    // What the player chose stays (in the file or with F10 in the window); the paths are written anew.
    std::map<std::string, std::string> kept = {{"scale", "0"},      {"fullscreen", "0"}, {"volume", "100"}, {"resolution", "auto"},
                                               {"layout", "single"}, {"aspect", "16:9"}, {"map_size", "30"}, {"touch_scenes", ""},
                                               {"pad", "ds"},        {"analog", "1"},     {"stick_run", "1"},
                                               {"camera_invert", "0"}, {"renderer", "gpu"}, {"texture_dump", "0"},
                                               {"top_view", "0"},      {"top_zoom", "mittel"}, {"top_turn", "1"}};
    {
        std::istringstream in(read_text(file));
        for (std::string l; std::getline(in, l);) {
            if (!l.empty() && l.back() == '\r') l.pop_back();
            const size_t eq = l.find('=');
            if (l.empty() || l[0] == '#' || eq == std::string::npos) continue;
            const auto it = kept.find(l.substr(0, eq));
            if (it != kept.end() && (eq + 1 < l.size() || it->first == "touch_scenes")) it->second = l.substr(eq + 1);
        }
    }
    std::ofstream f(file, std::ios::binary);
    f << "# Von SM64DS-Recomp geschrieben: womit SM64DS-Game ohne Argumente startet.\n"
      << "rom=" << utf8(rom) << "\n"
      << "extract=" << utf8(extract) << "\n"
      << "save=" << utf8(data / "saves" / (game_code + ".sav")) << "\n"
      << "log=" << utf8(data / "logs" / "game-window.log") << "\n"
      << "screenshots=" << utf8(data / "screens" / "fenster") << "\n"
      << "# Eigene Texturen: Bilder in textures\\ersetzen ersetzen die Textur mit der Kennung in ihrem Namen\n"
      << "# (name__0123456789abcdef.png, wie der Export sie nennt); F5 im Spiel lädt sie neu.\n"
      << "textures=" << utf8(data / "textures") << "\n"
      << "# Eigene Modelle: aus data\\modelle umgerechnet (Modelle-einbauen.bat); das Spiel liest sie beim Start.\n"
      << "models=" << utf8(data / "modelle" / "gebaut") << "\n"
      << "# Fenstergröße beim Start: 1, 2, 3 ... (mal 342 x 192 bei single und 16:9, 256 x 192 bei 4:3,\n"
      << "# 256 x 384 bei dual), 0 = passend zum Bildschirm.\n"
      << "scale=" << kept["scale"] << "\n"
      << "# Vollbild: 1 = an, 0 = aus; im Spiel mit F10 (F11 schaltet nur bis zum Ende um).\n"
      << "fullscreen=" << kept["fullscreen"] << "\n"
      << "# Lautstärke in Prozent (0 = ohne Ton, bis 400); im Spiel schaltet M den Ton aus und an.\n"
      << "volume=" << kept["volume"] << "\n"
      << "# 3D-Auflösung: 1 bis 8 (mal die des DS) oder auto (passend zum Fenster); im Spiel mit F10 einstellbar.\n"
      << "resolution=" << kept["resolution"] << "\n"
      << "# 3D zeichnen: gpu = auf der Grafikkarte (schnell, auch in hoher Auflösung; ohne OpenGL 3.3 zeichnet der\n"
      << "# Prozessor), cpu = mit dem Prozessor; im Spiel mit F10.\n"
      << "renderer=" << kept["renderer"] << "\n"
      << "# Bildaufteilung: single (ein großes Bild, das andere klein unten rechts) oder dual (beide übereinander); im Spiel mit F10.\n"
      << "layout=" << kept["layout"] << "\n"
      << "# Format des großen Bildes: 16:9 (Breitbild, das 3D zeigt seitlich mehr) oder 4:3; im Spiel mit F10.\n"
      << "aspect=" << kept["aspect"] << "\n"
      << "# Höhe des kleinen Bildes in Prozent der Fensterhöhe (15 bis 50); im Spiel mit F10.\n"
      << "map_size=" << kept["map_size"] << "\n"
      << "# Szenen, in denen der Touchscreen groß ist (Klassennamen aus dem Decomp, mit Komma getrennt, * am Ende\n"
      << "# für alle, die so anfangen). Leer = Voreinstellung: dScDSMT_c,dScMiniGm_c,dScMg*,dScMB_c,dScEntry_c\n"
      << "touch_scenes=" << kept["touch_scenes"] << "\n"
      << "# Gamepad-Tasten: ds (nach Lage wie beim DS: rechts A, unten B, oben X, links Y) oder xbox\n"
      << "# (nach Beschriftung: A unten = A, B rechts = B, X links = X, Y oben = Y); im Spiel mit F10.\n"
      << "pad=" << kept["pad"] << "\n"
      << "# Linker Stick: 1 = stufenlos (Richtung und Stärke, in den Leveln wie der Touch-Stick des Spiels),\n"
      << "# 0 = acht Richtungen wie das Steuerkreuz; im Spiel mit F10.\n"
      << "analog=" << kept["analog"] << "\n"
      << "# Bei analog=0: 1 = linker Stick ganz gedrückt rennt (drückt Y dazu, nicht in Menüs und\n"
      << "# Minispielen); 0 = rennen nur mit Y; im Spiel mit F10.\n"
      << "stick_run=" << kept["stick_run"] << "\n"
      << "# Rechter Stick dreht die Kamera: 0 = nach rechts gedrückt schaut Mario nach rechts, 1 = umgekehrt;\n"
      << "# im Spiel mit F10.\n"
      << "camera_invert=" << kept["camera_invert"] << "\n"
      << "# Kleines Bild: 1 = Draufsicht (die 3D-Welt von oben um Mario), 0 = Touchscreen mit der Karte des Spiels;\n"
      << "# im Spiel mit V, R3 lang gedrückt oder F10.\n"
      << "top_view=" << kept["top_view"] << "\n"
      << "# Wie weit die Draufsicht reicht: nah, mittel oder weit; im Spiel mit F10.\n"
      << "top_zoom=" << kept["top_zoom"] << "\n"
      << "# Draufsicht: 1 = oben ist, wohin die Kamera schaut (dreht mit), 0 = fest; im Spiel mit F10.\n"
      << "top_turn=" << kept["top_turn"] << "\n"
      << "# 1 = jede Textur, die das Spiel zeichnet, einmal nach textures\\gesehen schreiben (schon passend zum\n"
      << "# Ersetzen benannt), für Texturen, die der Export nicht findet; 0 = aus.\n"
      << "texture_dump=" << kept["texture_dump"] << "\n";
    if (!f) throw Failure("Konnte " + rc::path_text(file) + " nicht schreiben.");
#ifdef _WIN32
    if (default_data && game_exe.extension() == ".exe")  // relative to the .bat: works wherever the folder is
        std::ofstream(base / "Spielen.bat", std::ios::binary) << "@echo off\r\n\"%~dp0data\\build\\SM64DS-Game.exe\"\r\n";
#else
    (void)base;
    (void)default_data;
#endif
}

// The folder of the ROM's files in dsd's extraction (files_dir in its config.yaml; "files" if it has none).
fs::path rom_files_dir(const fs::path& extract) {
    std::istringstream in(read_text(extract / "config.yaml"));
    for (std::string l; std::getline(in, l);) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        const size_t at = l.find("files_dir:");
        if (at == std::string::npos || l.find_first_not_of(' ') != at) continue;
        std::string v = l.substr(at + 10);
        v.erase(0, v.find_first_not_of(" \t"));
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
        if (v.size() >= 2 && (v.front() == '"' || v.front() == '\'') && v.back() == v.front()) v = v.substr(1, v.size() - 2);
        if (!v.empty()) return extract / path_from_utf8(v);
    }
    return extract / "files";
}

// The pictures of the user's own ROM: every model's textures with the model as OBJ, the 2D graphics.
void export_textures(Report& report, const fs::path& extract, const fs::path& data) {
    report.title("Texturen exportieren");
    const fs::path files = rom_files_dir(extract), out = data / "textures" / "export";
    if (!fs::is_directory(files)) throw Failure("Dateien des entpackten ROMs nicht gefunden: " + rc::path_text(files));
    fs::create_directories(data / "textures" / "ersetzen");
    report.line("Lese die Modelle und 2D-Grafiken aus " + rc::path_text(files) + " ...");
    const auto started = std::chrono::steady_clock::now();
    const assets::ExportResult r = assets::export_all(files, out, [](const std::string& l) { std::cout << l << "\n" << std::flush; });
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - started).count();
    report.line("Fertig nach " + std::to_string(seconds) + " s: " + std::to_string(r.models) + " Modelle mit " + std::to_string(r.textures) +
                " Texturen, " + std::to_string(r.objs) + " davon als OBJ für Blender;");
    report.line(std::to_string(r.screens) + " 2D-Bilder, " + std::to_string(r.sheets) + " Kachelblätter, " + std::to_string(r.palettes) +
                " Paletten. Nicht exportiert: " + std::to_string(r.failed) + " (Gründe in der Übersicht).");
    for (size_t i = 0; i < r.problems.size() && i < 10; ++i) report.line("  " + r.problems[i]);
    report.line("Ordner:    " + rc::path_text(out) + " (3d: je Modell ein Ordner, 2d: nach Ordnern des Spiels)");
    report.line("Übersicht: " + rc::path_text(out / "uebersicht.txt"));
    report.line("");
    report.line("Ersetzen im Spiel: eine Textur bearbeiten (gern größer, 2-, 4-, 8- oder 16-mal, höchstens 1024 x 1024),");
    report.line("den Teil \"__\" und die 16 Zeichen danach im Namen lassen und das Bild nach");
    report.line(rc::path_text(data / "textures" / "ersetzen") + " legen (Unterordner sind erlaubt). Das Spiel nimmt");
    report.line("es beim nächsten Start; im Fenster lädt F5 die Bilder sofort neu. Für 2D-Grafik geht das Ersetzen noch nicht.");
    report.line("Fehlt eine Textur im Export (z. B. aus einer Animation): texture_dump=1 in game_settings.txt schreibt");
    report.line("jede Textur, die das Spiel zeichnet, nach data\\textures\\gesehen, schon passend benannt.");
    report.line("Die Bilder stammen aus deinem ROM: nur für dich, nicht weitergeben oder hochladen.");
}

// The user's own models (data/modelle): each in place of the game's model of the same name.
// Alone (Modelle-einbauen.bat) a missing ROM folder is an error; on the way to building the game, a note.
void convert_models(Report& report, const fs::path& extract, const fs::path& data, bool alone) {
    report.title("Eigene Modelle");
    const fs::path files = rom_files_dir(extract), models = data / "modelle", out = models / "gebaut";
    const std::string missing = "Dateien des entpackten ROMs nicht gefunden: " + rc::path_text(files);
    if (!fs::is_directory(files)) {
        if (alone) throw Failure(missing);
        report.line(missing + "; übersprungen.");
        return;
    }
    fs::create_directories(models);
    const assets::ModelPackResult r = assets::build_model_packs(files, models, out);
    if (r.sources == 0) {
        report.line("Keine eigenen Modelle in " + rc::path_text(models) + ".");
        report.line("Ein Modell (.dae oder .obj, z. B. aus Blender) ersetzt das Modell des Spiels mit demselben Namen:");
        report.line("obj_star.dae ersetzt den Stern (obj_star.bmd), obj_star_kara.dae den schon gesammelten. Oder ein");
        report.line("Ordner mit dem Namen (modelle\\obj_star\\) mit der Datei darin. Die Namen stehen im Texturen-Export");
        report.line("unter data\\textures\\export\\3d. Danach Modelle-einbauen.bat starten, dann das Spiel.");
        return;
    }
    for (const std::string& l : r.lines) report.line("  " + l);
    report.line(std::to_string(r.built) + " von " + std::to_string(r.sources) + " Modellen umgerechnet nach " + rc::path_text(out) +
                "; das Spiel nimmt sie beim nächsten Start.");
    report.line("Das neue Modell bekommt Größe und Platz des Originals, dessen Material (Textur, Glanz) und dessen");
    report.line("Bewegung. Steht es im Spiel verdreht, drehe es in Blender und rechne es neu um.");
    report.line("Die umgerechneten Modelle bleiben bei dir: nicht weitergeben oder hochladen.");
}

Options parse(const std::vector<std::string>& args) {
    Options o;
    for (size_t i = 1; i < args.size(); ++i) {
        const std::string& a = args[i];
        auto value = [&]() -> fs::path {
            if (i + 1 >= args.size()) throw Failure("Wert fehlt für " + a);
            return path_from_utf8(args[++i]);
        };
        if (a == "--rom") o.rom = value();
        else if (a == "--choose-rom") o.choose_rom = true;
        else if (a == "--data") o.data = value();
        else if (a == "--dsd") o.dsd = value();
        else if (a == "--decomp-config") o.decomp_config = value();
        else if (a == "--extracted") o.extracted = value();
        else if (a == "--cxx") o.cxx = value();
        else if (a == "--runtime") o.runtime = value();
        else if (a == "--sdl3") o.sdl3 = value();
        else if (a == "--game-seconds") o.game_seconds = std::atof(rc::path_text(value()).c_str());
        else if (a == "--no-build") o.no_build = true;
        else if (a == "--fetch-toolchain") o.fetch_toolchain = rc::path_text(value());
        else if (a == "--yes") o.yes = true;
        else if (a == "--export-textures") o.export_textures = true;
        else if (a == "--models") o.convert_models = true;
        else if (a == "--help" || a == "-h") {
            std::cout << "SM64DS-Recomp [--rom DATEI] [--choose-rom] [--data ORDNER] [--dsd DATEI]\n"
                         "              [--decomp-config DATEI] [--extracted ORDNER] [--cxx DATEI]\n"
                         "              [--runtime ORDNER] [--sdl3 ORDNER] [--game-seconds N] [--no-build] [--yes]\n"
                         "              [--export-textures] [--models]\n"
                         "  --export-textures: nur die Texturen, Modelle und 2D-Grafik nach data\\textures\\export\n"
                         "  --models: nur die eigenen Modelle aus data\\modelle für das Spiel umrechnen\n";
            std::exit(0);
        } else throw Failure("Unbekannte Option: " + a);
    }
    return o;
}

}  // namespace

int main(int argc, char** argv) {
    init_console();
    Options opt;
    Report report;
    fs::path data;
    int last_run_code = 0;  // the test run's exit code
    int status = 0;
    try {
        opt = parse(utf8_args(argc, argv));
        const fs::path base = executable_dir();
        data = opt.data.value_or(base / "data");
        const fs::path logs = data / "logs";
        fs::create_directories(logs);
#ifdef _WIN32
        const fs::path dsd = opt.dsd.value_or(base / "tools" / "dsd.exe");
#else
        const fs::path dsd = opt.dsd.value_or(base / "tools" / "dsd");
#endif

        if (opt.fetch_toolchain) {
            fetch_llvm_mingw([](const std::string& l) { std::cout << l << "\n"; }, base / "tools", *opt.fetch_toolchain);
            return 0;
        }
        report.line(std::string("SM64DS-Recomp ") + kVersion + " - " + now_text());
        report.line("Alles, was aus dem ROM entsteht, bleibt in " + rc::path_text(data) + ".");

        const fs::path rom = pick_rom(opt, data);
        const RomInfo info = read_rom_info(rom);
        describe_rom(report, rom, info);
        auto settings = load_settings(data);
        const std::u8string rom_u8 = rom.u8string();
        settings["rom"] = std::string(rom_u8.begin(), rom_u8.end());
        save_settings(data, settings);

        const fs::path extract = opt.extracted.value_or(data / "extract");
        if (!opt.extracted) extract_rom(report, opt, dsd, rom, info, extract, logs);
        const fs::path rom_config = extract / "config.yaml";
        if (!fs::exists(rom_config)) throw Failure("Entpacktes ROM nicht gefunden: " + rc::path_text(rom_config));

        if (opt.export_textures) {
            export_textures(report, extract, data);
        } else if (opt.convert_models) {
            convert_models(report, extract, data, true);
        } else {
            const fs::path config = choose_config(report, opt, base, dsd, rom_config, data, logs);
            const fs::path learned = data / "learned_entries.txt";
            recompile(report, config, rom_config, data / "gen", base / "overrides.txt", learned);
            convert_models(report, extract, data, false);
            if (!opt.no_build) {
                const Say say = [&](const std::string& s) { report.line(s); };
                const Say console = [](const std::string& s) { std::cout << s << "\n"; };
                const fs::path runtime = opt.runtime.value_or(base / "runtime");
                report.title("Spiel bauen");
                const Toolchain tc = ensure_toolchain(say, base / "tools", opt.yes, opt.cxx);
                const fs::path sdl3 = opt.sdl3.value_or(base / "sdl3");
                const bool window = fs::exists(sdl3 / "include" / "SDL3" / "SDL.h");
                BuildResult built = build_game(say, tc, runtime, data / "gen", data / "build", logs, sdl3);
                if (opt.game_seconds > 0) {
                    report.title("Testlauf");
                    report.line("Starte das Spiel für " + std::to_string(static_cast<int>(opt.game_seconds)) +
                                " Sekunden ohne Fenster; alle 5 Sekunden ein Bildschirmfoto und eines vom Bild danach.");
                    report.line("Um über das Titelbild hinauszukommen, berührt der Testlauf jeweils eine halbe Sekunde nach einem");
                    report.line("Foto den unteren Bildschirm oder drückt A oder Start (im Protokoll: \"input:\"). Er spielt mit");
                    report.line("einer Kopie des Spielstands (data\\saves\\testlauf.sav). Ändert sich 3 Sekunden lang nichts auf den");
                    report.line("Bildschirmen, schreibt das Spiel ins Protokoll, wo seine Threads stehen (\"stall:\") ...");
                    // A call into code no recompiled function starts at: learn the address as an entry point,
                    // translate and build again (only the changed files), start again.
                    constexpr int kMaxRounds = 40;
                    GameRun run;
                    for (int round = 1;; ++round) {
                        std::cout << "Testlauf " << round << " ...\n" << std::flush;
                        run = start_game(opt, built.exe, rom, extract, data, logs, info.game_code);
                        if (!run.missing) break;
                        std::vector<rc::LearnedEntry> entries = rc::read_learned_entries(learned);
                        const rc::LearnedEntry& e = *run.missing;
                        bool known = false;
                        for (const rc::LearnedEntry& k : entries) known |= k.module == e.module && k.addr == e.addr;
                        const std::string what = e.module + " 0x" + hex(e.addr, 8) + (e.thumb ? " (Thumb)" : " (ARM)") + ", " +
                                                 (e.note.rfind("after ", 0) == 0 ? "zuletzt betreten: " + e.note.substr(6) : e.note);
                        if (known) {
                            report.line("Fehlender Einsprung " + what + " war schon gelernt, wurde aber nicht übernommen.");
                            break;
                        }
                        if (round == kMaxRounds) {
                            report.line("Nach " + std::to_string(kMaxRounds) + " Durchläufen abgebrochen; beim nächsten Start geht es weiter.");
                            break;
                        }
                        report.line("Durchlauf " + std::to_string(round) + ": Einsprung " + what + " gelernt.");
                        for (const std::string& c : run.missing_context) report.line("    " + c);
                        entries.push_back(e);
                        rc::write_learned_entries(learned, entries);
                        std::cout << "Neuer Einsprung gelernt, übersetze und baue neu ...\n" << std::flush;
                        recompile(report, config, rom_config, data / "gen", base / "overrides.txt", learned, true);
                        built = build_game(console, tc, runtime, data / "gen", data / "build", logs, sdl3);
                    }
                    report_run(report, run, logs);
                    last_run_code = run.code;
                }
                write_game_settings(built.exe, rom, extract, data, info.game_code, base, !opt.data);
                if (window) {
                    report.title("Spielen");
    #ifdef _WIN32
                    report.line(opt.data ? "Starten: " + rc::path_text(built.exe) + " (ohne Argumente)"
                                         : "Starten: Spielen.bat (neben SM64DS-Recomp.exe) oder " + rc::path_text(built.exe));
    #else
                    report.line("Starten: " + rc::path_text(built.exe) + " (ohne Argumente)");
    #endif
                    report.line("Bild:   Ein großes Bild in 16:9 (das 3D zeigt seitlich mehr), der Touchscreen klein in 4:3 unten");
                    report.line("        rechts, etwa 1 cm vom Rand. In Menüs und Minispielen ist der Touchscreen groß. Tab tauscht");
                    report.line("        die beiden Bilder bis zur nächsten Szene. V (oder R3 lang gedrückt) zeigt im kleinen Bild");
                    report.line("        statt des Touchscreens die Draufsicht: die 3D-Welt von oben um Mario (Reichweite und");
                    report.line("        Ausrichtung in F10). Der Touchscreen ist dann in den Leveln nicht zu bedienen.");
                    report.line("Tasten: Pfeiltasten = Steuerkreuz, D = A, S = B, W = X, A = Y, Q = L, E = R,");
                    report.line("        Enter = Start, Rücktaste = Select, F11 = Vollbild, M = Ton aus/an. Maus auf dem Bild des");
                    report.line("        Touchscreens (groß oder klein) = Touchscreen.");
                    report.line("        F10 = Einstellungen: 3D-Auflösung von 1x (wie der DS, 256 x 192) bis 8x oder Auto, 3D");
                    report.line("        zeichnen (Grafikkarte oder Prozessor), Anordnung (ein Bild + Karte oder zwei Bilder");
                    report.line("        übereinander), Bildformat 16:9 oder 4:3, Größe des kleinen Bildes, Vollbild, Gamepad-");
                    report.line("        Tasten, Stick (stufenlos oder 8 Richtungen), Rennen mit dem Stick, Kamera (normal oder");
                    report.line("        umgekehrt), kleines Bild (Touchscreen oder Draufsicht) mit Reichweite und Ausrichtung.");
                    report.line("        Pfeile hoch/runter wählen die Zeile, links/rechts ändern; bleibt gespeichert.");
                    report.line("        F12 = Zustand des Spiels ins Protokoll (mit Bildschirmfoto in data\\screens\\fenster), zur");
                    report.line("        Fehlersuche, wenn das Spiel hängt. F5 = eigene Texturen neu laden (siehe unten).");
                    report.line("Gamepad: Tasten nach Lage wie beim DS (rechts A, unten B, oben X, links Y) oder, in F10 unter");
                    report.line("        \"Gamepad\" umgestellt, nach Beschriftung wie auf Xbox-Pads und dem ROG Ally (A = A, B = B,");
                    report.line("        X = X, Y = Y). Schultertasten und Trigger = L/R, Steuerkreuz = Steuerkreuz. Der linke Stick");
                    report.line("        steuert Mario in den Leveln stufenlos (leicht gedrückt geht er, ganz gedrückt rennt er), in");
                    report.line("        Menüs wirkt er wie das Steuerkreuz; in F10 unter \"Stick\" auf 8 Richtungen umstellbar.");
                    report.line("        Der rechte Stick dreht die Kamera, je weiter gedrückt, desto schneller (in F10 unter");
                    report.line("        \"Kamera\" umkehrbar); nach oben holt er sie näher heran, nach unten schiebt er sie weiter");
                    report.line("        weg (weit, nah, Marios Augen). Linken Stick drücken = Einstellungen (dort: Steuerkreuz");
                    report.line("        wählt, A oder B schließt), rechten Stick drücken = Bilder tauschen, rechten Stick eine");
                    report.line("        halbe Sekunde halten = Draufsicht an/aus.");
                    report.line("Einstellungen: " + rc::path_text(built.exe.parent_path() / "game_settings.txt") + " (volume= für die");
                    report.line("        Lautstärke in Prozent, resolution=, renderer=, layout=, aspect=, map_size=, touch_scenes=,");
                    report.line("        fullscreen=, pad=, analog=, stick_run=, camera_invert=, top_view=, top_zoom=, top_turn=,");
                    report.line("        texture_dump=).");
                    report.line("Texturen: Texturen-exportieren.bat (oder SM64DS-Recomp.exe --export-textures) legt alle Texturen,");
                    report.line("        die Modelle als OBJ für Blender und die 2D-Grafik nach data\\textures\\export. Bearbeitete");
                    report.line("        Texturen (auch größer) in data\\textures\\ersetzen ersetzen die originalen im Spiel.");
                    report.line("Modelle: eigene Modelle (.dae, .obj) in data\\modelle ersetzen die des Spiels mit demselben");
                    report.line("        Namen (obj_star.dae den Stern); Modelle-einbauen.bat rechnet sie um (siehe oben).");
                } else {
                    report.line("(Ohne SDL3 gebaut: kein Fenster. Der Ordner sdl3 neben dem Programm fehlt.)");
                }
                const bool play_now = window && !opt.yes && (opt.game_seconds <= 0 || last_run_code == 0) &&
                                      ask(opt, "\nSpiel jetzt im Fenster starten?", true);
                if (play_now) {
                    std::cout << "Starte " << rc::path_text(built.exe) << " ...\n" << std::flush;
                    const int code = run_process_console(built.exe, {});
                    report.line("Spiel im Fenster beendet (Code " + std::to_string(code) + "); Protokoll: " +
                                rc::path_text(logs / "game-window.log"));
                }
            }

            report.title("Wie es weitergeht");
            report.line("Das Spiel läuft aus dem übersetzten Code, mit 2D- und 3D-Grafik, Ton und Eingabe im Fenster; das");
            report.line("3D-Bild auf Wunsch in bis zu 8-facher Auflösung und in 16:9 (F10). Der");
            report.line("Testlauf zeigt, wie weit es kommt; seine Bildschirmfotos liegen in data\\screens, sein Ton in");
            report.line("data\\logs\\testlauf.wav. Ruft das Spiel Code an einer Stelle auf, die der Recompiler nicht kannte,");
            report.line("lernt das Programm sie (data\\learned_entries.txt), baut neu und startet noch einmal.");
        }
    } catch (const std::exception& e) {
        report.line("");
        report.line(std::string("FEHLER: ") + e.what());
        status = 1;
    }

    if (!data.empty() && fs::exists(data)) {
        const fs::path path = data / "report.txt";
        report.write(path);
        std::cout << "\nBericht: " << rc::path_text(path) << "\n";
        if (!opt.yes) open_text_file(path);
    }
    if (!opt.yes) {
        std::cout << "Enter drücken zum Beenden." << std::flush;
        std::string line;
        std::getline(std::cin, line);
    }
    return status;
}
