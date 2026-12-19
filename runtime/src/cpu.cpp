// CP15 (system control coprocessor of the ARM946E-S), poll points, and what happens on errors.

#include <atomic>
#include <map>

#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "runtime.hpp"

namespace ds {

namespace {

std::map<uint32_t, uint32_t> cp15_other;  // registers that only need to read back (protection, cache)

uint32_t key(uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) { return (op1 << 12) | (crn << 8) | (crm << 4) | op2; }

}  // namespace

void cp15_reset() { cp15_other.clear(); }

void halt(recomp::Cpu& cpu) {
    if (!wait_for_interrupt(cpu)) throw Fatal("halted with no interrupt that could ever wake the CPU");
    check_irq(cpu);
}

}  // namespace ds

namespace recomp {

uint32_t cp15_read(Cpu&, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
    if (crn == 0 && crm == 0) {
        switch (op2) {
            case 1: return 0x0F0D2112;  // cache type
            case 2: return 0x00140180;  // TCM size: 32 KiB ITCM, 16 KiB DTCM
            default: return 0x41059461; // ARM946E-S
        }
    }
    if (crn == 1 && crm == 0 && op2 == 0) return ds::mem.cp15_control;
    if (crn == 9 && crm == 1) return op2 == 0 ? ds::mem.dtcm_region : ds::mem.itcm_region;
    auto it = ds::cp15_other.find(ds::key(op1, crn, crm, op2));
    return it == ds::cp15_other.end() ? 0 : it->second;
}

void cp15_write(Cpu& cpu, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2, uint32_t value) {
    if (crn == 1 && crm == 0 && op2 == 0) return ds::set_cp15_control(value);
    if (crn == 9 && crm == 1) {
        if (op2 == 0) ds::set_tcm_regions(value, ds::mem.itcm_region);
        else if (op2 == 1) ds::set_tcm_regions(ds::mem.dtcm_region, value);
        return;
    }
    if (crn == 7 && ((crm == 0 && op2 == 4) || (crm == 8 && op2 == 2))) return ds::halt(cpu);  // wait for interrupt
    if (crn == 7) return;  // cache maintenance: there is no cache
    ds::cp15_other[ds::key(op1, crn, crm, op2)] = value;
}

void poll(Cpu& cpu) {
    std::atomic_ref<uint32_t>(cpu.poll_pending).store(0, std::memory_order_relaxed);
    ds::advance(cpu, ds::sched.mode == ds::ClockMode::Virtual ? ds::sched.poll_quantum : 0);
    if (ds::poll_hook) ds::poll_hook(cpu);
    ds::check_irq(cpu);
    // Virtual time only moves when code reaches the runtime: keep busy loops coming back.
    if (ds::sched.mode == ds::ClockMode::Virtual) ds::request_poll(cpu);
}

void undefined(Cpu&, uint32_t addr, uint32_t instr) {
    char buf[128];
    std::snprintf(buf, sizeof buf, "instruction %08x at %08x was not translated", instr, addr);
    throw ds::Fatal(buf);
}

}  // namespace recomp
