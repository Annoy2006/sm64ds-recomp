// Clock, scheduler, display timing and keypad.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include "arm7.hpp"
#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "snd_driver.hpp"

namespace ds {

Scheduler sched;
void (*poll_hook)(recomp::Cpu& cpu) = nullptr;
Display display;
Keypad keypad;

namespace {

uint64_t host_ns() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

uint64_t host_cycles() {
    const uint64_t ns = host_ns() - sched.host_start_ns;
    return ns / 1000000000u * kClockHz + ns % 1000000000u * kClockHz / 1000000000u;
}

uint64_t next_event_time() {
    return *std::min_element(sched.at.begin(), sched.at.end());
}

// Paced: lets the host clock catch up with emulated time (at most a frame ahead).
void pace() {
    if (sched.mode != ClockMode::Paced) return;
    const uint64_t host = host_cycles();
    if (sched.now <= host + kLineCycles) return;
    const uint64_t ahead = std::min<uint64_t>(sched.now - host, kFrameCycles);
    std::this_thread::sleep_for(std::chrono::nanoseconds(ahead * 1000000000u / kClockHz));
}

void run_event(recomp::Cpu& cpu, int e) {
    switch (e) {
        case kEventLine: line_event(cpu); break;
        case kEventHBlank: hblank_event(cpu); break;
        case kEventTimer0:
        case kEventTimer1:
        case kEventTimer2:
        case kEventTimer3: timer_overflow_event(cpu, e - kEventTimer0); break;
        case kEventArm7: arm7_event(cpu); break;
        case kEventSound: snd_event(cpu); break;
        default: break;
    }
}

}  // namespace

void sched_reset(ClockMode mode) {
    sched = {};
    sched.mode = mode;
    sched.at.fill(kNever);
    sched.host_start_ns = host_ns();
    schedule(kEventLine, 0);
}

void schedule(Event e, uint64_t at) { sched.at[e] = at; }

void sync(recomp::Cpu& cpu) {
    for (;;) {
        int e = -1;
        uint64_t t = kNever;
        for (int i = 0; i < kEventCount; ++i)
            if (sched.at[i] < t) t = sched.at[i], e = i;
        if (e < 0 || t > sched.now) return;
        sched.at[e] = kNever;
        sched.event_time = t;
        run_event(cpu, e);
    }
}

void advance(recomp::Cpu& cpu, uint64_t cycles) {
    sched.now += cycles;
    if (sched.mode == ClockMode::Paced) sched.now = std::max(sched.now, host_cycles());
    sync(cpu);
}

void timing_read(recomp::Cpu& cpu) {
    advance(cpu, sched.poll_quantum);
    pace();
}

bool wait_for_interrupt(recomp::Cpu& cpu) {
    while (!(irq.ie & irq.if_)) {
        const uint64_t next = next_event_time();
        if (next == kNever) return false;
        sched.now = std::max(sched.now, next);
        pace();
        sync(cpu);
        if (poll_hook) poll_hook(cpu);
    }
    return true;
}

void request_poll(recomp::Cpu& cpu) { std::atomic_ref<uint32_t>(cpu.poll_pending).store(1, std::memory_order_relaxed); }

// ---- Display timing ----------------------------------------------------------------------------------

void display_reset() {
    display.dispstat = 0;
    display.vcount = kLines - 1;  // the first line event starts line 0
    display.frames = 0;
}

void line_event(recomp::Cpu& cpu) {
    const uint64_t t = sched.event_time;
    const uint16_t line = static_cast<uint16_t>((display.vcount + 1) % kLines);
    display.vcount = line;
    display.dispstat &= ~0x0002;  // HBlank ends
    if (line == 192) {
        display.dispstat |= 0x0001;
        ++display.frames;
        if (display.dispstat & 0x0008) raise_irq(cpu, kIrqVBlank);
        dma_trigger(cpu, kDmaVBlank);
        arm7_vblank(cpu);
        gpu2d_vblank();
        gpu3d_vblank(cpu);
        if (display.on_vblank) display.on_vblank();
    } else if (line == kLines - 1) {
        display.dispstat &= ~0x0001;  // VBlank flag clears in the last line
    }
    const uint16_t lyc = static_cast<uint16_t>((display.dispstat >> 8) | ((display.dispstat & 0x80) << 1));
    if (line == lyc) {
        display.dispstat |= 0x0004;
        if (display.dispstat & 0x0020) raise_irq(cpu, kIrqVCount);
    } else {
        display.dispstat &= ~0x0004;
    }
    schedule(kEventHBlank, t + kHBlankCycle);
    schedule(kEventLine, t + kLineCycles);
}

void hblank_event(recomp::Cpu& cpu) {
    display.dispstat |= 0x0002;
    if (display.vcount < 192) {
        // The line is drawn with the registers as they are now; HBlank DMA and the HBlank interrupt
        // change them for the next one.
        gpu2d_render_line(display.vcount);
        if (display.on_hblank) display.on_hblank(display.vcount);
    }
    if (display.dispstat & 0x0010) raise_irq(cpu, kIrqHBlank);
    if (display.vcount < 192) dma_trigger(cpu, kDmaHBlank);
}

void hw_reset(ClockMode mode) {
    sched_reset(mode);
    irq_reset();
    timers_reset();
    dma_reset();
    math_reset();
    display_reset();
    keypad = {};
}

}  // namespace ds
