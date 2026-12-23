// Hardware units through their I/O registers: divider, square root, timers, display timing, DMA, PXI,
// interrupt delivery (BIOS style) and CP15 wait-for-interrupt. Expected values from GBATEK.

#include <cmath>
#include <random>

#include "arm7.hpp"
#include "hw.hpp"
#include "memory.hpp"
#include "pxi.hpp"
#include "recomp/dispatch.hpp"
#include "recomp/ops.hpp"
#include "runtime.hpp"
#include "fixtures.hpp"
#include "test.hpp"

using namespace recomp;
using namespace fixtures;

namespace {

uint64_t read64(Cpu& cpu, uint32_t addr) { return read32(cpu, addr) | (uint64_t{read32(cpu, addr + 4)} << 32); }
void write64(Cpu& cpu, uint32_t addr, uint64_t v) {
    write32(cpu, addr, static_cast<uint32_t>(v));
    write32(cpu, addr + 4, static_cast<uint32_t>(v >> 32));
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

// The touch screen requests of the SDK's TP.c as the ARM7 replacement answers them.
TEST(arm7_touch_screen) {
    Cpu cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);  // FIFO on
    constexpr uint32_t kTag = 6, kStart = 1u << 25, kEnd = 1u << 24;
    auto request = [&](std::initializer_list<uint32_t> words) {
        for (uint32_t w : words) write32(cpu, 0x04000188, kTag | (w << 6));
    };
    auto replies = [&]() {
        std::vector<uint32_t> r;
        while (!(read16(cpu, 0x04000184) & 0x100)) r.push_back(read32(cpu, 0x04100000) >> 6);
        return r;
    };
    using V = std::vector<uint32_t>;
    request({kStart | (3 << 8) | 4, kEnd | (1 << 16) | 20});  // TP_RequestSetStability(4, 20)
    CHECK(replies() == V{kEnd | (3 << 8)});
    request({kStart | (1 << 8) | 2, kEnd | (1 << 16) | 100});  // auto sampling: 2 per frame from line 100
    CHECK(replies() == V{kEnd | (1 << 8)});
    ds::arm7_input.touching = true;
    ds::arm7_input.touch_x = 10;
    ds::arm7_input.touch_y = 20;
    ds::arm7_vblank(cpu);
    CHECK(replies() == (V{kEnd | (0x10 << 8), kEnd | (0x10 << 8)}));
    CHECK_EQ(read16(cpu, 0x027FFFAA), 160u);                      // x raw, low bits of y
    CHECK_EQ(read16(cpu, 0x027FFFAC), (320u >> 4) | 0x100u);      // rest of y, touched
    request({kStart | (1 << 8) | 2, kEnd | (1 << 16) | 100});     // already on
    CHECK(replies() == V{kEnd | (1 << 8) | 3});                   // illegal status
    request({kStart | kEnd | (2 << 8)});                          // off
    CHECK(replies() == V{kEnd | (2 << 8)});
    ds::arm7_vblank(cpu);
    CHECK(replies().empty());
    ds::arm7_input = {};
    request({kStart | kEnd | (0 << 8)});  // sample once: not touched
    CHECK(replies() == V{kEnd});
    CHECK_EQ(read16(cpu, 0x027FFFAA) | read16(cpu, 0x027FFFAC), 0u);
}

// Power management: a register read is answered with REGnVALUE and the value.
TEST(arm7_power_management) {
    Cpu cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);
    write32(cpu, 0x04000188, 8 | ((3u << 24 | (0x65 << 8) | 0) << 6));  // PMi_ReadRegister(0)
    CHECK_EQ(read32(cpu, 0x04100000) >> 6, (1u << 24) | (0x70u << 8) | 0x0Du);
    write32(cpu, 0x04000188, 8 | ((3u << 24 | (0x60 << 8)) << 6));  // PM sync
    CHECK_EQ(read32(cpu, 0x04100000) >> 6, (1u << 24) | (0x60u << 8));
    CHECK_EQ(read16(cpu, 0x04000184) & 0x100, 0x100u);  // nothing more
}

// Sound command lists in three generations of the SDK's numbering: the first list (SHARED_WORK alone)
// names the shared work and the numbering; finishCommandTag counts the lists; that numbering's
// SETUP_ALARM and START_TIMER start an alarm, which reports "alarm | id << 8" on the sound tag (7).
TEST(arm7_sound_command_numbering) {
    struct Variant {
        uint32_t shared_work, start_timer, setup_alarm, other_start_timer;
    };
    for (const Variant v : {Variant{29, 12, 18, 9}, Variant{27, 10, 16, 12}, Variant{25, 9, 15, 12}}) {
        Cpu cpu = fresh();
        write16(cpu, 0x04000184, 0x8408);
        constexpr uint32_t kWork = 0x02011000, kList = 0x02010000;
        auto command = [&](uint32_t at, uint32_t next, uint32_t id, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
            const uint32_t words[6] = {next, id, a0, a1, a2, a3};
            for (int i = 0; i < 6; ++i) write32(cpu, at + 4 * i, words[i]);
        };
        auto send = [&](uint32_t list) { write32(cpu, 0x04000188, 7 | (list << 6)); };
        command(kList, 0, v.shared_work, kWork, 0, 0, 0);
        send(kList);
        CHECK_EQ(read32(cpu, kWork), 1u);

        // START_TIMER of another numbering: not a timer here, no alarm.
        command(kList + 0x40, kList + 0x60, v.setup_alarm, 3, 100, 100, 0x21);
        command(kList + 0x60, 0, v.other_start_timer, 0, 0, 1u << 3, 0);
        send(kList + 0x40);
        CHECK_EQ(read32(cpu, kWork), 2u);
        ds::advance(cpu, 300 * 64);
        CHECK_EQ(read16(cpu, 0x04000184) & 0x100, 0x100u);  // nothing received

        command(kList + 0x80, 0, v.start_timer, 0, 0, 1u << 3, 0);
        send(kList + 0x80);
        CHECK_EQ(read32(cpu, kWork), 3u);
        CHECK_EQ(read16(cpu, 0x04000184) & 0x100, 0x100u);
        ds::advance(cpu, 100 * 64 + 1);
        CHECK_EQ(read32(cpu, 0x04100000), 7u | ((3u | (0x21u << 8)) << 6));
    }

    // A numbering not known: the shared work is still counted, nothing else is taken as a timer.
    Cpu cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);
    write32(cpu, 0x02010000, 0);
    write32(cpu, 0x02010004, 40);
    write32(cpu, 0x02010008, 0x02011000);
    write32(cpu, 0x04000188, 7 | (0x02010000u << 6));
    CHECK_EQ(read32(cpu, 0x02011000), 1u);
    // A first list with more than SHARED_WORK: found by a known ID (27 here) and an address in main RAM
    // whose first word is 0; not by an unknown ID (40) or an address outside main RAM.
    cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);
    write32(cpu, 0x02010000, 0x02010020);
    write32(cpu, 0x02010004, 40);
    write32(cpu, 0x02010008, 0x02012000);
    write32(cpu, 0x02010020, 0x02010040);
    write32(cpu, 0x02010024, 27);
    write32(cpu, 0x02010028, 0x06000000);
    write32(cpu, 0x02010040, 0);
    write32(cpu, 0x02010044, 27);
    write32(cpu, 0x02010048, 0x02011000);
    write32(cpu, 0x04000188, 7 | (0x02010000u << 6));
    CHECK_EQ(read32(cpu, 0x02011000), 1u);
    CHECK_EQ(read32(cpu, 0x02012000), 0u);
    // Neither: no shared work, nothing written.
    cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);
    write32(cpu, 0x02010000, 0x02010020);
    write32(cpu, 0x02010004, 40);
    write32(cpu, 0x02010008, 0x02011000);
    write32(cpu, 0x02010020, 0);
    write32(cpu, 0x02010024, 41);
    write32(cpu, 0x04000188, 7 | (0x02010000u << 6));
    CHECK_EQ(read32(cpu, 0x02011000), 0u);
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
