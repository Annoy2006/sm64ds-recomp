// The ARM9 side of the DS hardware: scheduler and clock, interrupt controller and CPU modes, timers, DMA,
// divider and square root unit, display timing, keypad. Specs: GBATEK.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "recomp/ops.hpp"

namespace ds {

// ---- Clock and scheduler -------------------------------------------------------------------------------
// Time is counted in cycles of the 33.513982 MHz bus clock (the one the timers count; the ARM9 runs at
// twice that). A frame is 263 lines of 2130 cycles (59.83 Hz).
constexpr uint64_t kClockHz = 33513982;
constexpr uint32_t kLineCycles = 2130;
constexpr uint32_t kHBlankCycle = 1606;  // where HBlank starts within a line
constexpr uint32_t kLines = 263;
constexpr uint32_t kFrameCycles = kLineCycles * kLines;
constexpr uint64_t kNever = ~uint64_t{0};

enum class ClockMode {
    // Deterministic: time advances at poll points, timing register reads and waits (tests).
    Virtual,
    // Like Virtual, and waits sleep until the host clock reaches the emulated time: 60 frames per second.
    Paced,
};

enum Event { kEventLine, kEventHBlank, kEventTimer0, kEventTimer1, kEventTimer2, kEventTimer3, kEventArm7, kEventSound, kEventCount };

struct Scheduler {
    ClockMode mode = ClockMode::Virtual;
    uint64_t now = 0;
    std::array<uint64_t, kEventCount> at{};
    uint64_t event_time = 0;     // time of the event being run (its handler schedules from there)
    uint32_t poll_quantum = 64;  // cycles a poll or a timing register read moves time on
    uint64_t host_start_ns = 0;  // Paced: host time of cycle 0
};
extern Scheduler sched;

void sched_reset(ClockMode mode);
void schedule(Event e, uint64_t at);
// Runs all events that are due at the current time.
void sync(recomp::Cpu& cpu);
// Moves time on by `cycles` and runs what became due.
void advance(recomp::Cpu& cpu, uint64_t cycles);
// Called by I/O reads of registers that change over time (VCOUNT, DISPSTAT, timers, ...), so that code
// spinning on them sees time pass.
void timing_read(recomp::Cpu& cpu);
// Waits (moving time on) until an enabled interrupt is requested (IE & IF), whether or not IME and CPSR
// let it through. Returns false if nothing can ever wake it (no events pending and IE & IF stays 0).
bool wait_for_interrupt(recomp::Cpu& cpu);
// Sleeps `ns` nanoseconds of host time, also shorter than a millisecond on Windows (a high-resolution
// waitable timer; std::this_thread::sleep_for rounds up to whole milliseconds of the system's timer
// there, which can be 15.6 ms).
void host_sleep_ns(uint64_t ns);

// ---- Interrupts and CPU modes ----------------------------------------------------------------------------
enum Irq : uint32_t {
    kIrqVBlank = 1u << 0, kIrqHBlank = 1u << 1, kIrqVCount = 1u << 2, kIrqTimer0 = 1u << 3,
    kIrqDma0 = 1u << 8, kIrqKeypad = 1u << 12, kIrqIpcSync = 1u << 16, kIrqIpcSendEmpty = 1u << 17,
    kIrqIpcRecvNotEmpty = 1u << 18, kIrqCardDone = 1u << 19, kIrqGxFifo = 1u << 21,
};

struct IrqState {
    uint32_t ime = 0, ie = 0, if_ = 0;
    // Banked r13, r14 and SPSR: index 0 user/system, 1 FIQ, 2 IRQ, 3 supervisor, 4 abort, 5 undefined.
    std::array<uint32_t, 6> r13{}, r14{}, spsr{};
    int depth = 0;  // IRQ handlers running
    std::array<uint64_t, 32> raised{};  // per IF bit: how often it was requested
    uint64_t delivered = 0;             // IRQ handler entries
};
extern IrqState irq;

void irq_reset();
void raise_irq(recomp::Cpu& cpu, uint32_t bits);
// Takes pending interrupts now if IME, IE & IF and CPSR allow, as the BIOS does: IRQ mode, the handler at
// DTCM+0x3FFC, back to the interrupted mode. Repeats while interrupts stay pending.
void check_irq(recomp::Cpu& cpu);
void switch_mode(recomp::Cpu& cpu, uint32_t mode);

// ---- Timers ------------------------------------------------------------------------------------------
struct Timer {
    uint16_t reload = 0;
    uint16_t control = 0;
    uint16_t counter = 0;  // at `base`
    uint64_t base = 0;     // time the counter value was taken (running, not count-up)
};
extern std::array<Timer, 4> timers;
void timers_reset();
uint16_t timer_read_counter(int n);
void timer_write(recomp::Cpu& cpu, int n, uint16_t reload, uint16_t control, bool write_reload, bool write_control);
void timer_overflow_event(recomp::Cpu& cpu, int n);

// ---- DMA ---------------------------------------------------------------------------------------------
enum DmaStart { kDmaImmediate, kDmaVBlank, kDmaHBlank, kDmaDisplayStart, kDmaMainDisplay, kDmaCard, kDmaGbaCart, kDmaGxFifo };
struct DmaChannel {
    uint32_t src = 0, dst = 0, control = 0;  // as written (control: CNT incl. word count)
    uint32_t cur_src = 0, cur_dst = 0, count = 0;
};
extern std::array<DmaChannel, 4> dma;
extern std::array<uint32_t, 4> dma_fill;
void dma_reset();
void dma_write_control(recomp::Cpu& cpu, int n, uint32_t value);
// Starts the enabled channels waiting for `start`.
void dma_trigger(recomp::Cpu& cpu, DmaStart start);

// ---- Divider and square root (results are ready at once) --------------------------------------------
struct MathUnit {
    uint16_t divcnt = 0;
    int64_t numer = 0, denom = 0, quot = 0, rem = 0;
    uint16_t sqrtcnt = 0;
    uint64_t sqrt_param = 0;
    uint32_t sqrt_result = 0;
};
extern MathUnit math;
void math_reset();
void math_divide();
void math_sqrt();
uint32_t isqrt64(uint64_t v);

// ---- Display timing and keypad --------------------------------------------------------------------------
struct Display {
    uint16_t dispstat = 0;
    uint16_t vcount = 0;
    uint64_t frames = 0;
    std::function<void(int line)> on_hblank;  // a line was drawn (registers as at its HBlank)
    std::function<void()> on_vblank;          // a frame is complete
};
extern Display display;
void display_reset();
void line_event(recomp::Cpu& cpu);
void hblank_event(recomp::Cpu& cpu);

struct Keypad {
    uint16_t keyinput = 0x03FF;  // active low: A B Select Start Right Left Up Down R L
    uint16_t keycnt = 0;
};
extern Keypad keypad;

// Called at every poll and while waiting for an interrupt (the game host checks its limits there; it may
// throw to stop the game).
extern void (*poll_hook)(recomp::Cpu& cpu);

// Requests a call of recomp::poll at the next poll point (an interrupt became pending, time must move).
void request_poll(recomp::Cpu& cpu);

// Resets every unit (not memory).
void hw_reset(ClockMode mode);

}  // namespace ds
