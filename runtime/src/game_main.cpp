// The game program: the runtime, the generated code (modules.cpp and the module files) and this main.
// The launcher builds it on the user's machine and starts it.
//
//   game --rom FILE [--extract DIR] [--save FILE] [--seconds N] [--frames N] [--language N]
//        [--virtual] [--status N] [--dump ADDR COUNT]

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

#include "crash.hpp"
#include "game.hpp"
#include "log.hpp"

extern const recomp::ModuleInfo* const recomp_modules[];
extern const size_t recomp_module_count;

namespace {

int usage() {
    std::fprintf(stderr,
                 "usage: game --rom FILE [--extract DIR] [--save FILE] [--seconds N] [--frames N] [--language N]\n"
                 "            [--virtual] [--status N] [--dump ADDR COUNT]\n");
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

}  // namespace

int main(int argc, char** argv) {
    ds::GameOptions options;
    uint32_t dump_addr = 0, dump_count = 0;
    const std::vector<std::filesystem::path> args = arguments(argc, argv);
    for (size_t i = 0; i < args.size(); ++i) {
        const std::string a = args[i].string();
        auto value = [&]() -> const std::filesystem::path* { return i + 1 < args.size() ? &args[++i] : nullptr; };
        if (a == "--virtual") {
            options.mode = ds::ClockMode::Virtual;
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
        const std::string v = a == "--rom" || a == "--extract" || a == "--save" ? std::string() : p->string();
        if (a == "--rom") options.rom_path = *p;
        else if (a == "--extract") options.extract_dir = *p;
        else if (a == "--save") options.save_path = *p;
        else if (a == "--seconds") options.seconds = std::atof(v.c_str());
        else if (a == "--frames") options.max_frames = std::strtoull(v.c_str(), nullptr, 0);
        else if (a == "--language") options.firmware.language = std::atoi(v.c_str());
        else if (a == "--status") options.status_interval = std::atof(v.c_str());
        else if (a == "--crash-test") options.crash_test = v;
        else return usage();
    }
    if (options.rom_path.empty()) return usage();

    recomp::Cpu cpu;
    ds::crash_handler_install(&cpu);
    const int result = ds::run_game(cpu, options, recomp_modules, recomp_module_count);
    if (result == ds::kGameSetup) return result;
    std::fprintf(stderr, "\n----- report -----\n%s", ds::game_report(cpu).c_str());
    for (uint32_t i = 0; i < dump_count; ++i) std::printf("%08x\n", recomp::read32(cpu, dump_addr + 4 * i));
    return result;
}
