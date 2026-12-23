// Runs a recompiled test program (tests/asm/runtime) on the runtime: loads it at 0x02000000, calls its
// entry function and prints the result words.
//
//   asm_host CODE.bin ENTRY RESULTS COUNT

#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include "memory.hpp"
#include "recomp/dispatch.hpp"
#include "runtime.hpp"
#include "scene.hpp"
#include "threads.hpp"

extern const recomp::ModuleInfo* const recomp_modules[];
extern const size_t recomp_module_count;

int main(int argc, char** argv) {
    if (argc != 5) {
        std::fprintf(stderr, "usage: asm_host CODE.bin ENTRY RESULTS COUNT\n");
        return 2;
    }
    recomp::Cpu cpu;
    ds::runtime_reset(cpu, ds::ClockMode::Virtual);
    FILE* f = std::fopen(argv[1], "rb");
    if (!f) return 2;
    std::vector<uint8_t> code(1 << 20);
    code.resize(std::fread(code.data(), 1, code.size(), f));
    std::fclose(f);
    for (size_t i = 0; i < code.size(); ++i) recomp::write8(cpu, 0x02000000 + static_cast<uint32_t>(i), code[i]);
    recomp::register_modules(recomp_modules, recomp_module_count);

    const uint32_t entry = static_cast<uint32_t>(std::strtoul(argv[2], nullptr, 16));
    const uint32_t results = static_cast<uint32_t>(std::strtoul(argv[3], nullptr, 16));
    const int count = std::atoi(argv[4]);
    cpu.r[13] = 0x02300000;
    try {
        recomp::call(cpu, entry);
    } catch (const ds::Fatal& e) {
        std::printf("FATAL %s\n", e.what());
        return 1;
    }
    for (int i = 0; i < count; ++i) std::printf("%08x\n", recomp::read32(cpu, results + 4 * i));
    std::printf("cycles %llu frames %llu threads %zu\n", static_cast<unsigned long long>(ds::sched.now),
                static_cast<unsigned long long>(ds::display.frames), ds::thread_count());
    std::string scenes;
    for (const ds::Scene& s : ds::scene_history()) scenes += (scenes.empty() ? "" : ",") + s.name;
    std::printf("scenes %s\n", scenes.c_str());
    return 0;
}
