// The game program: the runtime, the generated code (modules.cpp and the module files) and this main.
// The launcher builds it on the user's machine and starts it.
//
//   game --rom FILE [--extract DIR] [--save FILE] [--seconds N] [--frames N] [--language N]
//        [--virtual] [--status N] [--dump ADDR COUNT]

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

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

}  // namespace

int main(int argc, char** argv) {
    ds::GameOptions options;
    uint32_t dump_addr = 0, dump_count = 0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto value = [&]() -> const char* { return i + 1 < argc ? argv[++i] : nullptr; };
        const char* v = nullptr;
        if (a == "--virtual") {
            options.mode = ds::ClockMode::Virtual;
            continue;
        }
        if (a == "--dump") {
            const char* addr = value();
            const char* count = value();
            if (!addr || !count) return usage();
            dump_addr = static_cast<uint32_t>(std::strtoul(addr, nullptr, 16));
            dump_count = static_cast<uint32_t>(std::strtoul(count, nullptr, 0));
            continue;
        }
        if (!(v = value())) return usage();
        if (a == "--rom") options.rom_path = v;
        else if (a == "--extract") options.extract_dir = v;
        else if (a == "--save") options.save_path = v;
        else if (a == "--seconds") options.seconds = std::atof(v);
        else if (a == "--frames") options.max_frames = std::strtoull(v, nullptr, 0);
        else if (a == "--language") options.firmware.language = std::atoi(v);
        else if (a == "--status") options.status_interval = std::atof(v);
        else return usage();
    }
    if (options.rom_path.empty()) return usage();

    recomp::Cpu cpu;
    const int result = ds::run_game(cpu, options, recomp_modules, recomp_module_count);
    if (result == ds::kGameSetup) return result;
    std::fprintf(stderr, "\n----- report -----\n%s", ds::game_report(cpu).c_str());
    for (uint32_t i = 0; i < dump_count; ++i) std::printf("%08x\n", recomp::read32(cpu, dump_addr + 4 * i));
    return result;
}
