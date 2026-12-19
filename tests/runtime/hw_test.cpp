// Hardware units through their I/O registers: divider, square root, timers, display timing, DMA, PXI,
// interrupt delivery (BIOS style) and CP15 wait-for-interrupt. Expected values from GBATEK.

#include <cmath>
#include <random>

#include "hw.hpp"
#include "memory.hpp"
#include "pxi.hpp"
#include "recomp/dispatch.hpp"
#include "recomp/ops.hpp"
#include "runtime.hpp"
#include "test.hpp"

using namespace recomp;

namespace {

Cpu fresh() {
    Cpu cpu;
    ds::runtime_reset(cpu, ds::ClockMode::Virtual);
    cpu.poll_pending = 0;
    ds::sched.poll_quantum = 0;  // exact times in these tests
    return cpu;
}

uint64_t read64(Cpu& cpu, uint32_t addr) { return read32(cpu, addr) | (uint64_t{read32(cpu, addr + 4)} << 32); }
void write64(Cpu& cpu, uint32_t addr, uint64_t v) {
    write32(cpu, addr, static_cast<uint32_t>(v));
    write32(cpu, addr + 4, static_cast<uint32_t>(v >> 32));
}

// An IRQ handler in C++, registered with the dispatcher like recompiled code.
struct HandlerLog {
    int calls = 0;
    uint32_t mode = 0, spsr = 0, lr = 0;
} handler_log;

constexpr uint32_t kHandlerAddr = 0x02001000;
constexpr uint32_t kDtcm = 0x027E0000;

void test_irq_handler(Cpu& cpu) {
    ++handler_log.calls;
    handler_log.mode = cpu.cpsr_ctrl;
    handler_log.spsr = cpu.spsr;
    handler_log.lr = cpu.r[14];
    const uint32_t pending = read32(cpu, 0x04000210) & read32(cpu, 0x04000214);
    write32(cpu, 0x04000214, pending);                                          // acknowledge
    write32(cpu, kDtcm + 0x3FF8, read32(cpu, kDtcm + 0x3FF8) | pending);        // BIOS check flags
    cpu.r[0] = cpu.r[1] = cpu.r[2] = cpu.r[3] = cpu.r[12] = 0xDEAD;             // allowed to clobber these
}

const FunctionEntry kEntries[] = {{kHandlerAddr, test_irq_handler, 0, 0}};
const ModuleInfo kModule = {"test", ModuleKind::Main, -1, kHandlerAddr, 4, kEntries, 1};
const ModuleInfo* const kModules[] = {&kModule};

// System mode, interrupts on, DTCM at 0x027E0000 with the handler pointer and an IRQ stack.
Cpu with_irq_handler() {
    Cpu cpu = fresh();
    handler_log = {};
    register_modules(kModules, 1);
    cp15_write(cpu, 0, 9, 1, 0, kDtcm | (5 << 1));
    write32(cpu, kDtcm + 0x3FFC, kHandlerAddr);
    ds::irq.r13[2] = kDtcm + 0x3F00;  // IRQ mode stack
    cpu.cpsr_ctrl = 0x1F;
    cpu.r[13] = 0x02100000;
    write32(cpu, 0x04000208, 1);  // IME
    return cpu;
}

}  // namespace

TEST(divider) {
    Cpu cpu = fresh();
    auto divide = [&](uint16_t mode, int64_t num, int64_t den) {
        write16(cpu, 0x04000280, mode);
        write64(cpu, 0x04000290, static_cast<uint64_t>(num));
        write64(cpu, 0x04000298, static_cast<uint64_t>(den));
    };
    divide(0, 7, -2);
    CHECK_EQ(read64(cpu, 0x040002A0), static_cast<uint64_t>(-3));
    CHECK_EQ(read64(cpu, 0x040002A8), 1u);
    CHECK_EQ(read16(cpu, 0x04000280) & 0x4000, 0u);
    divide(0, 5, 0);
    CHECK_EQ(read64(cpu, 0x040002A0), 0x00000000FFFFFFFFull);  // -1 with the upper word "inverted"
    CHECK_EQ(read64(cpu, 0x040002A8), 5u);
    CHECK_EQ(read16(cpu, 0x04000280) & 0x4000, 0x4000u);
    divide(0, -5, 0);
    CHECK_EQ(read64(cpu, 0x040002A0), 0xFFFFFFFF00000001ull);
    CHECK_EQ(read64(cpu, 0x040002A8), static_cast<uint64_t>(-5));
    divide(0, INT32_MIN, -1);
    CHECK_EQ(read64(cpu, 0x040002A0), 0x80000000ull);
    divide(0, 9, int64_t{1} << 32);  // 32-bit denominator 0, but the 64-bit register is not: no flag
    CHECK_EQ(read64(cpu, 0x040002A0), 0x00000000FFFFFFFFull);
    CHECK_EQ(read16(cpu, 0x04000280) & 0x4000, 0u);
    divide(1, int64_t{1} << 32, 2);
    CHECK_EQ(read64(cpu, 0x040002A0), 0x80000000ull);
    divide(1, -100, 0);
    CHECK_EQ(read64(cpu, 0x040002A0), 1u);
    divide(2, 0x123456789ABCDEFll, 0x10000000000ll);
    CHECK_EQ(read64(cpu, 0x040002A0), 0x12345ull);
    CHECK_EQ(read64(cpu, 0x040002A8), 0x6789ABCDEFull);
    divide(2, INT64_MIN, -1);
    CHECK_EQ(read64(cpu, 0x040002A0), static_cast<uint64_t>(INT64_MIN));
    // Writing only the numerator recomputes with the old denominator.
    divide(0, 100, 7);
    write32(cpu, 0x04000290, 50);
    CHECK_EQ(read32(cpu, 0x040002A0), 7u);
}

TEST(square_root) {
    Cpu cpu = fresh();
    write16(cpu, 0x040002B0, 0);
    write64(cpu, 0x040002B8, 0xFFFFFFFF00000000ull | 1000000);  // 32-bit mode: upper word ignored
    CHECK_EQ(read32(cpu, 0x040002B4), 1000u);
    write32(cpu, 0x040002B8, 0xFFFFFFFF);
    CHECK_EQ(read32(cpu, 0x040002B4), 0xFFFFu);
    write16(cpu, 0x040002B0, 1);
    write64(cpu, 0x040002B8, ~0ull);
    CHECK_EQ(read32(cpu, 0x040002B4), 0xFFFFFFFFu);
    std::mt19937_64 rng(5);
    for (int i = 0; i < 20000; ++i) {
        const uint64_t v = rng() >> (rng() % 64);
        const uint64_t r = ds::isqrt64(v);
        if (!(r * r <= v && (r + 1) * (r + 1) > v)) {
            CHECK_EQ(r, static_cast<uint64_t>(std::sqrt(static_cast<long double>(v))));
            break;
        }
    }
}

TEST(timers_count_overflow_cascade) {
    Cpu cpu = fresh();
    write16(cpu, 0x04000100, 0xFF00);  // TM0 reload
    write16(cpu, 0x04000102, 0x00C0);  // start, IRQ, prescaler 1
    write16(cpu, 0x04000106, 0x0084);  // TM1: count-up, start
    ds::advance(cpu, 0x80);
    CHECK_EQ(read16(cpu, 0x04000100), 0xFF80u);
    CHECK_EQ(read32(cpu, 0x04000214) & ds::kIrqTimer0, 0u);
    ds::advance(cpu, 0x80);
    CHECK_EQ(read16(cpu, 0x04000100), 0xFF00u);  // reloaded at the overflow
    CHECK_EQ(read32(cpu, 0x04000214) & ds::kIrqTimer0, ds::kIrqTimer0);
    CHECK_EQ(read16(cpu, 0x04000104), 1u);
    ds::advance(cpu, 0x100 * 2 + 0x10);
    CHECK_EQ(read16(cpu, 0x04000104), 3u);
    CHECK_EQ(read16(cpu, 0x04000100), 0xFF10u);
    write16(cpu, 0x04000102, 0x0000);  // stop: the counter keeps its value
    ds::advance(cpu, 0x1000);
    CHECK_EQ(read16(cpu, 0x04000100), 0xFF10u);
    write16(cpu, 0x0400010A, 0x0081);  // TM2: prescaler 64
    ds::advance(cpu, 640);
    CHECK_EQ(read16(cpu, 0x04000108), 10u);
    write32(cpu, 0x0400010C, 0x00830000u | 0xFFFE);  // TM3: reload and start in one word, prescaler 1024
    ds::advance(cpu, 1024 * 2);
    CHECK_EQ(read16(cpu, 0x0400010C), 0xFFFEu);  // overflowed and reloaded
}

TEST(display_timing) {
    Cpu cpu = fresh();
    write16(cpu, 0x04000004, static_cast<uint16_t>((100 << 8) | 0x28));  // VBlank + VCount IRQ, LYC 100
    ds::advance(cpu, 0);
    CHECK_EQ(read16(cpu, 0x04000006), 0u);
    ds::advance(cpu, ds::kHBlankCycle);
    CHECK_EQ(read16(cpu, 0x04000004) & 2, 2u);  // in HBlank
    ds::advance(cpu, 100 * ds::kLineCycles - ds::kHBlankCycle);
    CHECK_EQ(read16(cpu, 0x04000006), 100u);
    CHECK_EQ(read16(cpu, 0x04000004) & 7, 4u);  // VCount match, no VBlank
    CHECK_EQ(read32(cpu, 0x04000214), ds::kIrqVCount);
    ds::advance(cpu, 92 * ds::kLineCycles);
    CHECK_EQ(read16(cpu, 0x04000006), 192u);
    CHECK_EQ(read16(cpu, 0x04000004) & 1, 1u);
    CHECK_EQ(read32(cpu, 0x04000214), ds::kIrqVCount | ds::kIrqVBlank);
    ds::advance(cpu, 70 * ds::kLineCycles);
    CHECK_EQ(read16(cpu, 0x04000006), 262u);
    CHECK_EQ(read16(cpu, 0x04000004) & 1, 0u);  // VBlank flag already clear in line 262
    ds::advance(cpu, ds::kLineCycles);
    CHECK_EQ(read16(cpu, 0x04000006), 0u);
    CHECK_EQ(ds::display.frames, 1u);
}

TEST(dma_transfers) {
    Cpu cpu = fresh();
    for (uint32_t i = 0; i < 8; ++i) write32(cpu, 0x02010000 + 4 * i, 0x100 + i);
    // Immediate, 32-bit, 4 words, IRQ.
    write32(cpu, 0x040000B0, 0x02010000);
    write32(cpu, 0x040000B4, 0x02020000);
    write32(cpu, 0x040000B8, 0xC4000004u);
    CHECK_EQ(read32(cpu, 0x0202000C), 0x103u);
    CHECK_EQ(read32(cpu, 0x02020010), 0u);
    CHECK_EQ(read32(cpu, 0x040000B8) >> 31, 0u);  // done: enable cleared
    CHECK_EQ(read32(cpu, 0x04000214), ds::kIrqDma0);
    // 16-bit, source decrementing, destination fixed: the last halfword written wins.
    write32(cpu, 0x040000BC, 0x02010006);
    write32(cpu, 0x040000C0, 0x02030000);
    write32(cpu, 0x040000C4, 0x80000000u | (1u << 23) | (2u << 21) | 2);
    CHECK_EQ(read16(cpu, 0x02030000), 0x101u);  // halfwords at +6 (0x0000), then +4 (0x0101)
    // Fill from the DMA fill register, VBlank start, repeat.
    write32(cpu, 0x040000E0, 0xA5A5A5A5u);
    write32(cpu, 0x040000C8, 0x040000E0);
    write32(cpu, 0x040000CC, 0x02040000);
    write32(cpu, 0x040000D0, 0x80000000u | (1u << 27) | (1u << 26) | (1u << 25) | (2u << 23) | (3u << 21) | 2);
    CHECK_EQ(read32(cpu, 0x02040000), 0u);  // waits for VBlank
    ds::advance(cpu, 192 * ds::kLineCycles + 1);
    CHECK_EQ(read32(cpu, 0x02040004), 0xA5A5A5A5u);
    CHECK_EQ(read32(cpu, 0x040000D0) >> 31, 1u);  // repeat: stays enabled
    write32(cpu, 0x02040000, 0);
    ds::advance(cpu, ds::kFrameCycles);
    CHECK_EQ(read32(cpu, 0x02040000), 0xA5A5A5A5u);  // dest reloaded (mode 3) and written again
}

TEST(pxi_fifo_and_sync) {
    Cpu cpu = fresh();
    std::vector<uint32_t> got;
    ds::pxi.arm7_receive = [&](Cpu& c, uint32_t w) {
        got.push_back(w);
        ds::pxi_arm7_send(c, w + 1);  // the ARM7 answers at once
    };
    uint8_t sync_seen = 0;
    ds::pxi.arm7_sync = [&](Cpu&, uint8_t bits, bool) { sync_seen = bits; };
    write16(cpu, 0x04000180, 0x4500);  // output 5, IRQ enable
    CHECK_EQ(sync_seen, 5u);
    ds::pxi_arm7_set_sync(cpu, 0x9, true);
    CHECK_EQ(read16(cpu, 0x04000180), 0x4509u);
    CHECK_EQ(read32(cpu, 0x04000214), ds::kIrqIpcSync);
    write32(cpu, 0x04000214, ~0u);
    write16(cpu, 0x04000184, 0x8408);  // enable, receive IRQ, clear send FIFO
    CHECK_EQ(read16(cpu, 0x04000184), 0x8501u);  // both FIFOs empty
    write32(cpu, 0x04000188, 41);
    CHECK_EQ(got.size(), 1u);
    CHECK_EQ(read16(cpu, 0x04000184) & 0x100, 0u);  // receive FIFO not empty
    CHECK_EQ(read32(cpu, 0x04000214), ds::kIrqIpcRecvNotEmpty);
    CHECK_EQ(read32(cpu, 0x04100000), 42u);
    CHECK_EQ(read32(cpu, 0x04100000), 42u);  // empty: last value again, error flag
    CHECK_EQ(read16(cpu, 0x04000184) & 0x4000, 0x4000u);
    write16(cpu, 0x04000184, 0xC400);  // acknowledge the error
    CHECK_EQ(read16(cpu, 0x04000184) & 0x4000, 0u);
    ds::pxi.arm7_receive = nullptr;
    ds::pxi.arm7_sync = nullptr;
}

TEST(irq_delivery_like_bios) {
    Cpu cpu = with_irq_handler();
    write32(cpu, 0x04000210, ds::kIrqVBlank);
    write16(cpu, 0x04000004, 0x0008);
    for (int i = 0; i < 4; ++i) cpu.r[i] = i + 1;
    cpu.r[12] = 12;
    cpu.r[14] = 0x0200ABCD;
    cpu.c = 1;
    ds::advance(cpu, 192 * ds::kLineCycles);
    CHECK_EQ(handler_log.calls, 0);  // raised, but only taken at a poll point
    CHECK(cpu.poll_pending != 0);
    poll(cpu);
    CHECK_EQ(handler_log.calls, 1);
    CHECK_EQ(handler_log.mode, 0x92u);          // IRQ mode, IRQs off
    CHECK_EQ(handler_log.spsr, 0x2000001Fu);    // interrupted: system mode, carry set
    CHECK_EQ(handler_log.lr, 0xFFFF0290u);      // returns into the BIOS
    for (int i = 0; i < 4; ++i) CHECK_EQ(cpu.r[i], static_cast<uint32_t>(i + 1));
    CHECK_EQ(cpu.r[12], 12u);
    CHECK_EQ(cpu.r[13], 0x02100000u);
    CHECK_EQ(cpu.r[14], 0x0200ABCDu);
    CHECK_EQ(cpu.cpsr_ctrl, 0x1Fu);
    CHECK_EQ(cpu.c, 1u);
    CHECK_EQ(ds::irq.r13[2], kDtcm + 0x3F00);  // IRQ stack balanced
    CHECK_EQ(read32(cpu, kDtcm + 0x3FF8), ds::kIrqVBlank);
    // With CPSR.I set, a pending interrupt waits; enabling it through MSR takes it at once.
    cpu.cpsr_ctrl = 0x9F;
    ds::advance(cpu, ds::kFrameCycles);
    poll(cpu);
    CHECK_EQ(handler_log.calls, 1);
    write_cpsr(cpu, 0x1F, 0xFF);
    CHECK_EQ(handler_log.calls, 2);
}

TEST(cp15_wait_for_interrupt) {
    Cpu cpu = with_irq_handler();
    write32(cpu, 0x04000210, ds::kIrqTimer0);
    write16(cpu, 0x04000100, 0xF000);
    write16(cpu, 0x04000102, 0x00C0);
    const uint64_t before = ds::sched.now;
    cp15_write(cpu, 0, 7, 0, 4, 0);  // wait for interrupt
    CHECK_EQ(handler_log.calls, 1);
    CHECK_EQ(ds::sched.now - before, 0x1000u);
    CHECK_EQ(cp15_read(cpu, 0, 9, 1, 0), kDtcm | (5u << 1));
    CHECK_EQ(cp15_read(cpu, 0, 0, 0, 0), 0x41059461u);
}

TEST(keypad) {
    Cpu cpu = fresh();
    ds::keypad.keyinput = 0x03FE;  // A pressed
    CHECK_EQ(read16(cpu, 0x04000130), 0x03FEu);
    write16(cpu, 0x04000132, 0x4001);
    CHECK_EQ(read16(cpu, 0x04000132), 0x4001u);
}
