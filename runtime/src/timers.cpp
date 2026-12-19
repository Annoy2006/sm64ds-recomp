// The four ARM9 timers (TMxCNT_L/H): prescaler 1/64/256/1024 bus cycles, count-up (cascade), IRQ on
// overflow. Counters are computed from the time when read; overflows are scheduler events.

#include "hw.hpp"

namespace ds {

std::array<Timer, 4> timers;

namespace {

constexpr unsigned kShift[4] = {0, 6, 8, 10};

bool running(const Timer& t) { return t.control & 0x80; }
bool count_up(int n) { return n > 0 && (timers[n].control & 0x04); }

void reschedule(int n) {
    const Timer& t = timers[n];
    const Event e = static_cast<Event>(kEventTimer0 + n);
    if (!running(t) || count_up(n)) {
        schedule(e, kNever);
        return;
    }
    schedule(e, t.base + (uint64_t{0x10000u - t.counter} << kShift[t.control & 3]));
}

void overflow(recomp::Cpu& cpu, int n);

// A count-up timer counts one overflow of the timer before it.
void tick(recomp::Cpu& cpu, int n) {
    Timer& t = timers[n];
    if (++t.counter == 0) overflow(cpu, n);
}

void overflow(recomp::Cpu& cpu, int n) {
    Timer& t = timers[n];
    t.counter = t.reload;
    if (t.control & 0x40) raise_irq(cpu, kIrqTimer0 << n);
    if (n < 3 && running(timers[n + 1]) && count_up(n + 1)) tick(cpu, n + 1);
}

}  // namespace

void timers_reset() { timers = {}; }

uint16_t timer_read_counter(int n) {
    n &= 3;
    const Timer& t = timers[n];
    if (!running(t) || count_up(n)) return t.counter;
    const uint64_t ticks = (sched.now - t.base) >> kShift[t.control & 3];
    uint64_t value = t.counter + ticks;
    if (value >= 0x10000) value = t.reload + (value - 0x10000) % (0x10000u - t.reload);  // events not yet run
    return static_cast<uint16_t>(value);
}

void timer_write(recomp::Cpu& cpu, int n, uint16_t reload, uint16_t control, bool write_reload, bool write_control) {
    n &= 3;
    Timer& t = timers[n];
    const uint16_t current = timer_read_counter(n);
    if (write_reload) t.reload = reload;
    if (write_control) {
        if (n == 0) control &= ~0x04;  // timer 0 has nothing to count up from
        const bool start = !running(t) && (control & 0x80);
        t.control = control & 0xC7;
        t.counter = start ? t.reload : current;
    } else {
        t.counter = current;
    }
    t.base = sched.now;
    reschedule(n);
    (void)cpu;
}

void timer_overflow_event(recomp::Cpu& cpu, int n) {
    n &= 3;
    Timer& t = timers[n];
    overflow(cpu, n);
    t.base = sched.event_time;
    reschedule(n);
}

}  // namespace ds
