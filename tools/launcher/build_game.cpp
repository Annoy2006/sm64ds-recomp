#include "build_game.hpp"
#include "files.hpp"

#include <algorithm>
#include <atomic>
#include <fstream>
#include <iostream>
#include <iterator>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

#include "platform.hpp"
#include "sha256.hpp"
#include "tool_lang.hpp"

namespace fs = std::filesystem;
using toollang::tr;

namespace launcher {

const ToolchainRelease kLlvmMingw = {
    "llvm-mingw-20251202-ucrt-x86_64",
    "https://github.com/mstorsjo/llvm-mingw/releases/download/20251202/llvm-mingw-20251202-ucrt-x86_64.zip",
    "f2adfc859287f4051abf5c23c7476b16a982d0f8e6c32aa2f929a06535454f4b",
    181332968ull,
};

namespace {

std::string text(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

std::string read_text(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(f), {});
}

std::string tail(const fs::path& log, size_t lines) {
    const std::string s = read_text(log);
    size_t pos = s.size(), n = 0;
    while (pos > 0 && n <= lines) {
        --pos;
        if (s[pos] == '\n') ++n;
    }
    return s.substr(pos == 0 ? 0 : pos + 1);
}

struct Failure : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// ---- Toolchain ----------------------------------------------------------------------------------------

void download(const Say& say, const std::string& url, const fs::path& to) {
    const fs::path part = fs::path(to).concat(".part");
    std::error_code ec;
    fs::remove(part, ec);
    const fs::path curl = find_program("curl.exe");
    int code;
    if (!curl.empty()) {
        code = run_process_console(curl, {"-L", "--fail", "--retry", "3", "-#", "-o", part, path_from_utf8(url)});
    } else {
        const fs::path ps = find_program("powershell.exe");
        if (ps.empty())
            throw Failure(tr("Neither curl.exe nor PowerShell found: the compiler cannot be downloaded.",
                             "Weder curl.exe noch PowerShell gefunden: der Compiler lässt sich nicht laden."));
        std::string target = text(part);
        for (size_t i = 0; (i = target.find('\'', i)) != std::string::npos; i += 2) target.insert(i, "'");
        say(tr("(curl.exe is missing, downloading with PowerShell; that shows no progress)", "(curl.exe fehlt, lade mit PowerShell; das zeigt keinen Fortschritt)"));
        code = run_process_console(ps, {"-NoProfile", "-Command",
                                        path_from_utf8("$ProgressPreference='SilentlyContinue'; Invoke-WebRequest -Uri '" + url +
                                                       "' -OutFile '" + target + "'")});
    }
    if (code != 0 || !fs::exists(part))
        throw Failure(tr("Downloading the compiler failed (code ", "Der Download des Compilers ist fehlgeschlagen (Code ") + std::to_string(code) +
                      tr("). Is there an internet connection? Address: ", "). Besteht eine Internetverbindung? Adresse: ") + url);
    const auto size = fs::file_size(part);
    const std::string sha = sha256_file(part);
    if (size != kLlvmMingw.size || sha != kLlvmMingw.sha256) {
        fs::remove(part, ec);
        throw Failure(tr("The downloaded compiler does not have the expected checksum (", "Der geladene Compiler hat nicht die erwartete Prüfsumme (") +
                      std::to_string(size) + " Bytes, SHA-256 " + sha +
                      tr("). It was deleted; please try again later.", "). Er wurde gelöscht; bitte später noch einmal versuchen."));
    }
    fs::rename(part, to);
}

void unpack(const Say& say, const fs::path& zip, const fs::path& dir, const fs::path& log) {
    say(tr("Unpacking the compiler (about 690 MB) ...", "Entpacke den Compiler (etwa 690 MB) ..."));
    int code;
#ifdef _WIN32
    const fs::path tar = find_program("tar.exe");  // bsdtar, reads zip; part of Windows 10 1803 and later
#else
    const fs::path tar;
    const fs::path unzip = find_program("unzip");
    if (!unzip.empty()) code = run_process(unzip, {"-q", "-o", zip, "-d", dir}, log);
    else
#endif
    if (!tar.empty()) {
        code = run_process(tar, {"-xf", zip, "-C", dir}, log);
    } else {
        const fs::path ps = find_program("powershell.exe");
        if (ps.empty())
            throw Failure(tr("Neither tar.exe nor PowerShell found: the compiler cannot be unpacked.",
                             "Weder tar.exe noch PowerShell gefunden: der Compiler lässt sich nicht entpacken."));
        auto q = [](std::string s) {
            for (size_t i = 0; (i = s.find('\'', i)) != std::string::npos; i += 2) s.insert(i, "'");
            return "'" + s + "'";
        };
        code = run_process(ps, {"-NoProfile", "-Command",
                                path_from_utf8("Expand-Archive -Force -LiteralPath " + q(text(zip)) + " -DestinationPath " + q(text(dir)))},
                           log);
    }
    if (code != 0)
        throw Failure(tr("Unpacking the compiler failed (code ", "Entpacken des Compilers fehlgeschlagen (Code ") + std::to_string(code) +
                      tr("), see ", "), siehe ") + text(log));
}

// ---- Build --------------------------------------------------------------------------------------------

struct Unit {
    fs::path source, object, key_file, log;
    std::string key;
    std::vector<std::string> extra;  // flags for this file only
};

// "-I" and a path, without going through a narrow string (Windows paths need not be ASCII).
fs::path flag_path(const char* flag, const fs::path& p) { return fs::path(flag).concat(p.native()); }

std::vector<fs::path> files_with(const fs::path& dir, const std::string& ext) {
    std::vector<fs::path> out;
    if (!fs::exists(dir)) return out;
    for (const fs::directory_entry& e : fs::directory_iterator(dir))
        if (e.is_regular_file() && e.path().extension() == ext) out.push_back(e.path());
    std::sort(out.begin(), out.end());
    return out;
}

// For a response file: forward slashes and double quotes read the same with GNU and Windows rules.
std::string rsp_arg(const fs::path& p) {
    std::string s = text(p);
    std::replace(s.begin(), s.end(), '\\', '/');
    return "\"" + s + "\"";
}

}  // namespace

fs::path fetch_llvm_mingw(const Say& say, const fs::path& tools_dir, const std::string& url) {
    const fs::path dir = tools_dir / kLlvmMingw.name;
    say(tr("To build, the program needs the free C++ compiler llvm-mingw once (a 181 MB download from GitHub,",
           "Zum Bauen braucht das Programm einmalig den freien C++-Compiler llvm-mingw (181 MB Download von GitHub,"));
    say(tr("unpacked about 690 MB in ", "entpackt etwa 690 MB in ") + text(tools_dir) + ").");
    fs::create_directories(tools_dir / "download");
    const fs::path zip = tools_dir / "download" / (std::string(kLlvmMingw.name) + ".zip");
    if (!fs::exists(zip) || fs::file_size(zip) != kLlvmMingw.size || sha256_file(zip) != kLlvmMingw.sha256) {
        say(tr("Downloading ", "Lade ") + url + " ...");
        download(say, url, zip);
    }
    say(tr("Download checked (size and SHA-256 are right).", "Download geprüft (Größe und SHA-256 stimmen)."));
    // Unpacked into a scratch folder first, so an interrupted unpack never looks like a finished compiler.
    const fs::path partial = tools_dir / "partial";
    std::error_code ec;
    fs::remove_all(partial, ec);
    fs::create_directories(partial);
    unpack(say, zip, partial, tools_dir / "download" / "unpack.log");
    if (!fs::exists(partial / kLlvmMingw.name))
        throw Failure(tr("After unpacking, the folder is missing: ", "Nach dem Entpacken fehlt der Ordner ") + std::string(kLlvmMingw.name));
    fs::remove_all(dir, ec);
    fs::rename(partial / kLlvmMingw.name, dir);
    fs::remove_all(partial, ec);
    fs::remove(zip, ec);
    say(tr("Compiler ready: ", "Compiler bereit: ") + text(dir));
    return dir;
}

Toolchain ensure_toolchain(const Say& say, const fs::path& tools_dir, bool assume_yes, const std::optional<fs::path>& cxx_override) {
    Toolchain tc;
#ifdef _WIN32
    tc.windows = true;
#endif
    if (cxx_override) {
        if (!fs::exists(*cxx_override)) throw Failure(tr("Compiler not found: ", "Compiler nicht gefunden: ") + text(*cxx_override));
        tc.cxx = *cxx_override;
        tc.windows = cxx_override->filename().string().find("mingw32") != std::string::npos || tc.windows;
        say("Compiler: " + text(tc.cxx));
        return tc;
    }
#ifdef _WIN32
    const fs::path dir = tools_dir / kLlvmMingw.name;
    tc.cxx = dir / "bin" / "x86_64-w64-mingw32-clang++.exe";
    if (fs::exists(tc.cxx)) {
        say("Compiler: " + std::string(kLlvmMingw.name) + tr(" (there already)", " (schon vorhanden)"));
        return tc;
    }
    if (!assume_yes &&
        !confirm(tr("SM64DS-Recomp: download the compiler", "SM64DS-Recomp: Compiler laden"),
                 tr("To build the game, the free C++ compiler llvm-mingw is downloaded once (181 MB from github.com, "
                    "unpacked about 690 MB in the folder tools next to this program).\n\nDownload it now?",
                    "Zum Bauen des Spiels wird einmalig der freie C++-Compiler llvm-mingw geladen (181 MB von github.com, "
                    "entpackt etwa 690 MB im Ordner tools neben diesem Programm).\n\nJetzt laden?")))
        throw Failure(tr("Without a compiler the game cannot be built (download declined).", "Ohne Compiler lässt sich das Spiel nicht bauen (Download abgelehnt)."));
    fetch_llvm_mingw(say, tools_dir, kLlvmMingw.url);
    if (!fs::exists(tc.cxx)) throw Failure(tr("After unpacking, this is missing: ", "Nach dem Entpacken fehlt ") + text(tc.cxx));
    return tc;
#else
    (void)tools_dir;
    (void)assume_yes;
    for (const char* name : {"clang++", "c++", "g++"}) {
        tc.cxx = find_program(name);
        if (!tc.cxx.empty()) {
            say("Compiler: " + text(tc.cxx));
            return tc;
        }
    }
    throw Failure(tr("No C++ compiler found (clang++, c++ or g++).", "Kein C++-Compiler gefunden (clang++, c++ oder g++)."));
#endif
}

BuildResult build_game(const Say& say, const Toolchain& tc, const fs::path& runtime_dir, const fs::path& gen_dir,
                       const fs::path& build_dir, const fs::path& logs, const fs::path& sdl_dir) {
    BuildResult result;
    const bool sdl = !sdl_dir.empty() && fs::exists(sdl_dir / "include" / "SDL3" / "SDL.h");
    const fs::path include = runtime_dir / "include", src = runtime_dir / "src", obj = build_dir / "obj";
    fs::create_directories(obj);
    if (!fs::exists(src / "game_main.cpp")) throw Failure(tr("The runtime sources are missing: ", "Die Runtime-Quellen fehlen: ") + text(src));
    if (!fs::exists(gen_dir / "modules.cpp")) throw Failure(tr("The generated code is missing: ", "Der erzeugte Code fehlt: ") + text(gen_dir));

    std::vector<std::string> flags = {"-std=c++20", "-O1", "-fno-strict-aliasing", "-w"};
    if (sdl) flags.push_back("-DRECOMP_HAVE_SDL3");
    std::vector<fs::path> compile_args(flags.begin(), flags.end());
    compile_args.push_back(flag_path("-I", include));
    compile_args.push_back(flag_path("-I", src));
    if (sdl) compile_args.push_back(flag_path("-I", sdl_dir / "include"));
    // Every object depends on the headers, the flags and the compiler.
    Sha256 common;
    for (const fs::path& h : files_with(include / "recomp", ".hpp")) common.update(read_text(h).data(), fs::file_size(h));
    for (const fs::path& h : files_with(src, ".hpp")) common.update(read_text(h).data(), fs::file_size(h));
    for (const std::string& f : flags) common.update(f.data(), f.size() + 1);
    const std::string cxx_text = text(tc.cxx);
    common.update(cxx_text.data(), cxx_text.size());
    const std::string common_key = common.hex_digest();

    std::vector<Unit> units;
    auto add = [&](const fs::path& source, const std::string& prefix, std::vector<std::string> extra) {
        Unit u;
        u.source = source;
        u.extra = std::move(extra);
        const std::string stem = prefix + "_" + text(source.stem());
        u.object = obj / (stem + ".o");
        u.key_file = obj / (stem + ".key");
        u.log = obj / (stem + ".log");
        Sha256 h;
        const std::string content = read_text(source);
        h.update(content.data(), content.size());
        h.update(common_key.data(), common_key.size());
        for (const std::string& f : u.extra) h.update(f.data(), f.size() + 1);
        u.key = h.hex_digest();
        units.push_back(std::move(u));
    };
    // The runtime (renderers, sound) is small and does the heavy drawing: optimized more than the game's code.
    for (const fs::path& f : files_with(src, ".cpp")) add(f, "rt", {"-O2"});
    for (const fs::path& f : files_with(gen_dir, ".cpp")) add(f, "gen", {});

    std::vector<Unit*> todo;
    for (Unit& u : units) {
        if (fs::exists(u.object) && read_text(u.key_file) == u.key) ++result.reused;
        else todo.push_back(&u);
    }
    const unsigned jobs = std::max(1u, std::thread::hardware_concurrency());
    if (!todo.empty())
        say(tr("Compiling ", "Kompiliere ") + std::to_string(todo.size()) + tr(" of ", " von ") + std::to_string(units.size()) +
            tr(" files with ", " Dateien mit ") + std::to_string(jobs) +
            tr(" processes (a few minutes the first time) ...", " Prozessen (beim ersten Mal einige Minuten) ..."));
    std::atomic<size_t> next{0}, done{0};
    std::mutex mutex;
    std::vector<Unit*> failed;
    auto worker = [&] {
        for (size_t i; (i = next++) < todo.size();) {
            Unit& u = *todo[i];
            std::error_code ec;
            fs::remove(u.log, ec);
            fs::remove(u.key_file, ec);
            const fs::path tmp = fs::path(u.object).concat(".tmp");
            std::vector<fs::path> args = compile_args;
            args.insert(args.end(), u.extra.begin(), u.extra.end());
            args.insert(args.end(), {"-c", u.source, "-o", tmp});
            const int code = run_process(tc.cxx, args, u.log);
            std::lock_guard<std::mutex> lock(mutex);
            if (code == 0 && fs::exists(tmp)) {
                fs::rename(tmp, u.object, ec);
                std::ofstream(u.key_file, std::ios::binary) << u.key;
            } else {
                failed.push_back(&u);
            }
            std::cout << "\r  " << ++done << "/" << todo.size() << "   " << std::flush;
        }
    };
    std::vector<std::thread> threads;
    for (unsigned j = 0; j < std::min<size_t>(jobs, todo.size()); ++j) threads.emplace_back(worker);
    for (std::thread& t : threads) t.join();
    if (!todo.empty()) std::cout << "\n";
    result.compiled = todo.size() - failed.size();
    if (!failed.empty()) {
        std::string msg = std::to_string(failed.size()) + tr(" file(s) could not be compiled, first ", " Datei(en) ließen sich nicht kompilieren, zuerst ") +
                          text(failed.front()->source) + ":\n" + tail(failed.front()->log, 30);
        throw Failure(msg);
    }

    // Link (response file: the command line of all objects can be too long for Windows).
    result.exe = build_dir / (tc.windows ? "SM64DS-Game.exe" : "SM64DS-Game");
    Sha256 link_key;
    for (const Unit& u : units) link_key.update(u.key.data(), u.key.size());
    link_key.update(sdl ? "sdl3" : "-", sdl ? 4 : 1);
    const std::string lkey = link_key.hex_digest();
    // The window needs SDL3.dll next to the game (Windows looks there first).
    const fs::path sdl_dll = sdl_dir / "bin" / "SDL3.dll";
    if (sdl && tc.windows && fs::exists(sdl_dll)) {
        Placed placed;
        try {
            placed = place_copy(sdl_dll, build_dir / "SDL3.dll");
        } catch (const std::exception& e) {
            throw Failure(std::string(tr("SDL3.dll could not be copied next to the game: ", "SDL3.dll ließ sich nicht neben das Spiel kopieren: ")) + e.what());
        }
        if (placed == Placed::KeptOld)
            say(tr("Note: SDL3.dll next to the game could not be replaced (is the game still running?); the one there stays.",
                   "Hinweis: SDL3.dll neben dem Spiel ließ sich nicht ersetzen (läuft das Spiel noch?); die vorhandene bleibt."));
    }
    const fs::path link_key_file = build_dir / "link.key";
    if (todo.empty() && fs::exists(result.exe) && read_text(link_key_file) == lkey) {
        say(tr("The game is up to date (all ", "Spiel ist aktuell (alle ") + std::to_string(units.size()) +
            tr(" files unchanged): ", " Dateien unverändert): ") + text(result.exe));
        return result;
    }
    const fs::path rsp = build_dir / "link.rsp";
    {
        std::ofstream r(rsp, std::ios::binary);
        for (const Unit& u : units) r << rsp_arg(u.object) << "\n";
        r << "-o\n" << rsp_arg(result.exe) << "\n";
        // Windows: a 16 MiB main stack (the default is 1 MiB); the game's first thread runs on it.
        r << (tc.windows ? "-static\n-Wl,--stack,16777216\n" : "-pthread\n");
        if (sdl && tc.windows) {  // the import library as a file: with -static, -lSDL3 would only look for libSDL3.a
            r << rsp_arg(sdl_dir / "lib" / "libSDL3.dll.a") << "\n";
        } else if (sdl) {
            r << rsp_arg(flag_path("-L", sdl_dir / "lib")) << "\n-lSDL3\n" << rsp_arg(flag_path("-Wl,-rpath,", sdl_dir / "lib")) << "\n";
        }
    }
    const fs::path log = logs / "link.log";
    std::error_code ec;
    fs::remove(log, ec);
    fs::remove(link_key_file, ec);
    const int code = run_process(tc.cxx, {flag_path("@", rsp)}, log);
    if (code != 0 || !fs::exists(result.exe))
        throw Failure(tr("Linking failed (code ", "Linken fehlgeschlagen (Code ") + std::to_string(code) + "):\n" + tail(log, 30));
    std::ofstream(link_key_file, std::ios::binary) << lkey;
    result.linked = true;
    if (!sdl) say(tr("(built without SDL3: the game has no window)", "(ohne SDL3 gebaut: das Spiel hat kein Fenster)"));
    say(tr("Built: ", "Gebaut: ") + text(result.exe) + " (" + std::to_string(result.compiled) + tr(" files compiled, ", " Dateien kompiliert, ") +
        std::to_string(result.reused) + tr(" reused)", " wiederverwendet)"));
    return result;
}

}  // namespace launcher
