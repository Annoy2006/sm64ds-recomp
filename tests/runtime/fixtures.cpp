#include "fixtures.hpp"

#include <vector>

#include "hw.hpp"
#include "recomp/dispatch.hpp"
#include "runtime.hpp"

using namespace recomp;

namespace fixtures {

HandlerLog handler_log;

namespace {

void test_irq_handler(Cpu& cpu) {
    ++handler_log.calls;
    handler_log.mode = cpu.cpsr_ctrl;
    handler_log.spsr = cpu.spsr;
    handler_log.lr = cpu.r[14];
    const uint32_t pending = read32(cpu, 0x04000210) & read32(cpu, 0x04000214);
    write32(cpu, 0x04000214, pending);                                    // acknowledge
    write32(cpu, kDtcm + 0x3FF8, read32(cpu, kDtcm + 0x3FF8) | pending);  // BIOS check flags
    cpu.r[0] = cpu.r[1] = cpu.r[2] = cpu.r[3] = cpu.r[12] = 0xDEAD;       // allowed to clobber these
}

std::vector<FunctionEntry> entries;
ModuleInfo module_info;
const ModuleInfo* modules[1];

void install() {
    module_info = {"test", ModuleKind::Main, -1, 0x02000000, 0x400000, entries.data(), entries.size()};
    modules[0] = &module_info;
    register_modules(modules, 1);
}

}  // namespace

Cpu fresh() {
    Cpu cpu;
    ds::runtime_reset(cpu, ds::ClockMode::Virtual);
    cpu.poll_pending = 0;
    ds::sched.poll_quantum = 0;  // exact times
    entries = {{kHandlerAddr, test_irq_handler, 0, 0}};
    install();
    return cpu;
}

Cpu with_irq_handler() {
    Cpu cpu = fresh();
    handler_log = {};
    cp15_write(cpu, 0, 9, 1, 0, kDtcm | (5 << 1));
    write32(cpu, kDtcm + 0x3FFC, kHandlerAddr);
    ds::irq.r13[2] = kDtcm + 0x3F00;  // IRQ mode stack
    cpu.cpsr_ctrl = 0x1F;
    cpu.r[13] = 0x02100000;
    write32(cpu, 0x04000208, 1);  // IME
    return cpu;
}

void register_functions(std::initializer_list<FunctionEntry> more) {
    entries.insert(entries.end(), more.begin(), more.end());
    install();
}

}  // namespace fixtures
