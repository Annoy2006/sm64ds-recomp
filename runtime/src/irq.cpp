// Interrupt controller (IME/IE/IF), CPU modes with banked registers, CPSR/SPSR access and interrupt
// entry as the ARM9 BIOS does it.

#include <bit>

#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "recomp/dispatch.hpp"
#include "threads.hpp"

namespace ds {

IrqState irq;

namespace {

// Where the handler returns to: the BIOS code after its call.
constexpr uint32_t kBiosIrqReturn = 0xFFFF0290u;

int bank_of(uint32_t mode) {
    switch (mode & 0x1F) {
        case 0x11: return 1;  // FIQ
        case 0x12: return 2;  // IRQ
        case 0x13: return 3;  // supervisor
        case 0x17: return 4;  // abort
        case 0x1B: return 5;  // undefined
        default: return 0;    // user, system
    }
}

void set_flags(recomp::Cpu& cpu, uint32_t psr) {
    cpu.n = psr >> 31;
    cpu.z = (psr >> 30) & 1;
    cpu.c = (psr >> 29) & 1;
    cpu.v = (psr >> 28) & 1;
    cpu.q = (psr >> 27) & 1;
}

void deliver(recomp::Cpu& cpu) {
    ++irq.delivered;
    const uint32_t interrupted = recomp::read_cpsr(cpu);
    switch_mode(cpu, 0x12);
    cpu.spsr = interrupted;
    cpu.cpsr_ctrl = (cpu.cpsr_ctrl & ~0xFFu) | 0x92;  // IRQ mode, ARM state, IRQs off
    // Return address (interrupted instruction + 4): the running thread's token. The recompiled code
    // continues where it was interrupted; a different address after the handler means a thread switch.
    cpu.r[14] = current_thread_token() + 4;

    // BIOS: stmfd sp!, {r0-r3, r12, lr}
    uint32_t sp = cpu.r[13] - 24;
    const uint32_t saved[6] = {cpu.r[0], cpu.r[1], cpu.r[2], cpu.r[3], cpu.r[12], cpu.r[14]};
    for (int i = 0; i < 6; ++i) recomp::write32(cpu, sp + 4 * i, saved[i]);
    cpu.r[13] = sp;

    const uint32_t handler = recomp::read32(cpu, dtcm_base() + 0x3FFC);
    cpu.r[0] = 0x04000000;
    cpu.r[14] = kBiosIrqReturn;
    ++irq.depth;
    recomp::call(cpu, handler);
    --irq.depth;

    // BIOS: ldmfd sp!, {r0-r3, r12, lr}; subs pc, lr, #4
    sp = cpu.r[13];
    uint32_t* regs[6] = {&cpu.r[0], &cpu.r[1], &cpu.r[2], &cpu.r[3], &cpu.r[12], &cpu.r[14]};
    for (int i = 0; i < 6; ++i) *regs[i] = recomp::read32(cpu, sp + 4 * i);
    cpu.r[13] = sp + 24;
    const uint32_t resume = cpu.r[14] - 4;
    const uint32_t psr = cpu.spsr;
    set_flags(cpu, psr);
    switch_mode(cpu, psr & 0x1F);
    cpu.cpsr_ctrl = psr & 0xFF;
    if (resume != current_thread_token()) continue_at(cpu, resume | ((psr >> 5) & 1));  // the SDK switched threads
}

}  // namespace

void irq_reset() { irq = {}; }

void raise_irq(recomp::Cpu& cpu, uint32_t bits) {
    for (uint32_t b = bits; b; b &= b - 1) ++irq.raised[std::countr_zero(b)];
    irq.if_ |= bits;
    if (irq.ie & bits) request_poll(cpu);
}

void check_irq(recomp::Cpu& cpu) {
    while ((irq.ime & 1) && (irq.ie & irq.if_) && !(cpu.cpsr_ctrl & 0x80)) deliver(cpu);
}

void switch_mode(recomp::Cpu& cpu, uint32_t mode) {
    const int from = bank_of(cpu.cpsr_ctrl), to = bank_of(mode);
    if (from != to) {
        irq.r13[from] = cpu.r[13];
        irq.r14[from] = cpu.r[14];
        if (from) irq.spsr[from] = cpu.spsr;
        cpu.r[13] = irq.r13[to];
        cpu.r[14] = irq.r14[to];
        cpu.spsr = to ? irq.spsr[to] : 0;
    }
    cpu.cpsr_ctrl = (cpu.cpsr_ctrl & ~0x1Fu) | (mode & 0x1F);
}

}  // namespace ds

namespace recomp {

uint32_t read_cpsr(Cpu& cpu) {
    return (cpu.n << 31) | (cpu.z << 30) | (cpu.c << 29) | (cpu.v << 28) | (cpu.q << 27) | cpu.cpsr_ctrl;
}

void write_cpsr(Cpu& cpu, uint32_t value, uint32_t mask) {
    if (mask & 0xFF000000u) ds::set_flags(cpu, value);
    if (mask & 0xFFu) {
        const uint32_t ctrl = (cpu.cpsr_ctrl & ~(mask & 0xFFu)) | (value & mask & 0xFFu);
        if ((ctrl ^ cpu.cpsr_ctrl) & 0x1F) ds::switch_mode(cpu, ctrl & 0x1F);
        cpu.cpsr_ctrl = ctrl;
        if (!(ctrl & 0x80)) ds::check_irq(cpu);  // interrupts enabled: pending ones are taken now
    }
}

uint32_t read_spsr(Cpu& cpu) { return cpu.spsr; }

uint32_t user_reg(Cpu& cpu, unsigned r) {
    if (ds::bank_of(cpu.cpsr_ctrl) == 0) return cpu.r[r];
    return r == 13 ? ds::irq.r13[0] : ds::irq.r14[0];
}

void set_user_reg(Cpu& cpu, unsigned r, uint32_t value) {
    if (ds::bank_of(cpu.cpsr_ctrl) == 0) cpu.r[r] = value;
    else (r == 13 ? ds::irq.r13[0] : ds::irq.r14[0]) = value;
}

void write_spsr(Cpu& cpu, uint32_t value, uint32_t mask) {
    if (ds::bank_of(cpu.cpsr_ctrl) == 0) return;  // user and system mode have no SPSR
    cpu.spsr = (cpu.spsr & ~mask) | (value & mask);
}

void exception_return(Cpu& cpu, uint32_t target) {
    const uint32_t psr = cpu.spsr;
    ds::set_flags(cpu, psr);
    ds::switch_mode(cpu, psr & 0x1F);
    cpu.cpsr_ctrl = psr & 0xFF;
    if (ds::is_thread_token(target)) return ds::continue_at(cpu, target);  // e.g. a recompiled OS_LoadContext
    jump(cpu, target | ((psr >> 5) & 1));
}

}  // namespace recomp
