#include "game.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <thread>

#include "arm7.hpp"
#include "card.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "png.hpp"
#include "pxi.hpp"
#include "recomp/dispatch.hpp"
#include "runtime.hpp"
#include "threads.hpp"

namespace ds {

namespace {

using Clock = std::chrono::steady_clock;

struct Run {
    GameOptions options;
    Clock::time_point start;
    Clock::time_point next_status;
    std::atomic<bool> time_up{false};
    uint64_t next_shot = 0;  // the frame of the next screenshot
    bool stopping = false;  // a limit was reached: the Fatal that unwinds the game is the regular end
    std::string stop_reason;
};
Run* run = nullptr;

double host_seconds() { return std::chrono::duration<double>(Clock::now() - run->start).count(); }

std::string hex(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", v);
    return buf;
}

std::string last_function() {
    const recomp::TraceEntry& e = recomp::trace_ring[(recomp::trace_pos + recomp::kTraceSize - 1) % recomp::kTraceSize];
    return e.module ? std::string(e.module) + ":" + hex(e.addr) : "-";
}

void status_line() {
    char buf[256];
    std::snprintf(buf, sizeof buf, "status: %.1f s, frame %llu (%.1f s emulated), irqs %llu, threads %zu, PXI words %llu, card reads %llu, in %s",
                  host_seconds(), static_cast<unsigned long long>(display.frames),
                  static_cast<double>(sched.now) / static_cast<double>(kClockHz), static_cast<unsigned long long>(irq.delivered),
                  thread_count(), [] {
                      unsigned long long n = 0;
                      for (uint64_t w : arm7_stats.words_by_tag) n += w;
                      return n;
                  }(),
                  static_cast<unsigned long long>(card_stats.rom_reads), last_function().c_str());
    log(buf);
}

void stop(const std::string& reason) {
    run->stopping = true;
    run->stop_reason = reason;
    throw Fatal(reason);
}

// Test hook for the crash report: a real stack overflow on whatever stack the game runs on, or a fault.
volatile int crash_depth_limit = 1 << 30;
[[gnu::noinline]] int overflow_stack(int depth) {
    volatile char frame[1024];
    frame[0] = static_cast<char>(depth);
    if (depth >= crash_depth_limit) return frame[0];
    return overflow_stack(depth + 1) + frame[0];
}

void crash_test(const std::string& kind) {
    log("crash test: " + kind);
    if (kind == "stack") {
        overflow_stack(0);
    } else {
        volatile uintptr_t bad = 16;  // an address no host process has mapped
        *reinterpret_cast<volatile int*>(bad) = 0;
    }
}

void on_poll(recomp::Cpu&) {
    if (run->stopping) return;  // already unwinding (another coroutine)
    if (!run->options.crash_test.empty() && display.frames >= 3) crash_test(run->options.crash_test);
    if (run->options.window && !frontend_update()) stop("window closed");
    if (run->time_up.load(std::memory_order_relaxed))
        stop("time limit reached (" + std::to_string(static_cast<int>(run->options.seconds)) + " s)");
    if (run->options.max_frames && display.frames >= run->options.max_frames)
        stop("frame limit reached (" + std::to_string(run->options.max_frames) + " frames)");
    if (run->options.screenshot_every && screens.frame >= run->next_shot) {
        char name[32];
        std::snprintf(name, sizeof name, "frame_%05llu.png", static_cast<unsigned long long>(screens.frame));
        if (!write_screens_png(run->options.screenshot_dir / name, screens)) log_once("could not write a screenshot", 0);
        run->next_shot = (screens.frame / run->options.screenshot_every + 1) * run->options.screenshot_every;
    }
    if (run->options.status_interval > 0 && Clock::now() >= run->next_status) {
        run->next_status += std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(run->options.status_interval));
        status_line();
    }
}

// A call to code no recompiled function starts at. One line the launcher reads (it learns the address as an extra
// entry point and builds again), and the machine words around the target and at the start of the last function
// entered, to see why.
[[noreturn]] void on_dispatch_failed(recomp::Cpu& cpu, uint32_t target) {
    const recomp::ModuleInfo* m = recomp::module_at(cpu, target);
    const bool thumb = target & 1;
    const uint32_t at = target & ~1u;
    if (m) log(std::string("missing entry: ") + m->name + " " + hex(at) + (thumb ? " thumb" : " arm") + " after " + last_function());
    auto words = [&](uint32_t from, int count) {
        std::string line;
        for (int i = 0; i < count; ++i) {
            const uint32_t a = from + 4 * i;
            line += (i ? " " : "") + (cpu_readable(a) ? hex(recomp::read32(cpu, a)) : std::string("--------"));
        }
        return line;
    };
    log("  code at " + hex((at & ~3u) - 16) + ": " + words((at & ~3u) - 16, 4) + " | " + words(at & ~3u, 8));
    const recomp::TraceEntry& last = recomp::trace_ring[(recomp::trace_pos + recomp::kTraceSize - 1) % recomp::kTraceSize];
    if (last.module) log("  code at " + hex(last.addr) + " (" + last_function() + "): " + words(last.addr & ~3u, 8));
    throw Fatal("code at " + hex(target) + " was called, but no recompiled function starts there (from " + last_function() +
                (m ? ")" : "; no module has code there)"));
}

std::vector<uint8_t> read_secure_area(const std::filesystem::path& extract_dir) {
    if (extract_dir.empty()) return {};
    std::ifstream f(extract_dir / "arm9" / "arm9.bin", std::ios::binary);
    if (!f) return {};
    std::vector<uint8_t> data(0x800);
    f.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
    if (f.gcount() != static_cast<std::streamsize>(data.size())) return {};
    return data;
}

}  // namespace

int run_game(recomp::Cpu& cpu, const GameOptions& options, const recomp::ModuleInfo* const* modules, size_t module_count) {
    Run state;
    state.options = options;
    run = &state;
    try {
        rom_load(options.rom_path);
    } catch (const Fatal& e) {
        log(std::string("cannot start: ") + e.what());
        run = nullptr;
        return kGameSetup;
    }
    runtime_reset(cpu, options.mode);
    recomp::register_modules(modules, module_count);
    recomp::set_dispatch_failed(on_dispatch_failed);
    card_set_save_path(options.save_path);
    std::vector<uint8_t> secure_area;
    if (secure_area_encrypted()) secure_area = read_secure_area(options.extract_dir);
    const uint32_t entry = firmware_boot(cpu, options.firmware, secure_area);
    if (!recomp::find_function(cpu, entry)) {
        log("cannot start: the ARM9 entry point " + hex(entry) +
            " has no recompiled function: the generated code was made from another ROM");
        run = nullptr;
        return kGameSetup;
    }

    if (options.window && !frontend_open(options.frontend)) {
        log("cannot start: no window (see above)");
        run = nullptr;
        return kGameSetup;
    }

    state.start = Clock::now();
    state.next_shot = options.screenshot_every;
    state.next_status = state.start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(options.status_interval));
    poll_hook = on_poll;
    // Paced: a host thread asks for a poll every half millisecond, so the game keeps up with the clock and
    // the interrupts it is due; and it says when the time limit is up.
    std::atomic<bool> ticking{true};
    std::thread ticker;
    if (options.mode == ClockMode::Paced || options.seconds > 0) {
        ticker = std::thread([&] {
            while (ticking.load()) {
                std::this_thread::sleep_for(std::chrono::microseconds(500));
                if (options.seconds > 0 && host_seconds() >= options.seconds) state.time_up.store(true);
                request_poll(cpu);
            }
        });
    }

    int result = kGameStopped;
    std::string end;
    try {
        recomp::call(cpu, entry);
        end = "the ARM9 entry function returned";
        result = kGameFailed;
    } catch (const std::exception& e) {
        if (state.stopping) {
            end = state.stop_reason;
        } else {
            end = std::string("error: ") + e.what();
            result = kGameFailed;
        }
    }
    ticking.store(false);
    if (ticker.joinable()) ticker.join();
    poll_hook = nullptr;
    if (options.window) frontend_close();
    log("end: " + end);
    if (!options.screenshot_dir.empty() && screens.frame > 0 && !write_screens_png(options.screenshot_dir / "last.png", screens))
        log("could not write " + (options.screenshot_dir / "last.png").string());
    run = nullptr;
    return result;
}

std::string game_report(recomp::Cpu& cpu) {
    std::string s;
    char buf[256];
    std::snprintf(buf, sizeof buf, "frames: %llu, emulated time %.2f s\n", static_cast<unsigned long long>(display.frames),
                  static_cast<double>(sched.now) / static_cast<double>(kClockHz));
    s += buf;
    s += "interrupts handled: " + std::to_string(irq.delivered) + "; requested by source:";
    static const char* const names[] = {"VBlank", "HBlank", "VCount", "Timer0", "Timer1", "Timer2", "Timer3", "SIO",
                                        "DMA0",   "DMA1",   "DMA2",   "DMA3",   "Keypad", "GBA",    "?14",    "?15",
                                        "IPCSync", "IPCSendEmpty", "IPCRecv", "CardDone", "CardIREQ", "GXFIFO"};
    for (uint32_t i = 0; i < 32; ++i)
        if (irq.raised[i]) s += " " + std::string(i < std::size(names) ? names[i] : "?") + "=" + std::to_string(irq.raised[i]);
    std::snprintf(buf, sizeof buf, "\nIME %u, IE %08x, IF %08x, CPSR %08x\n", irq.ime, irq.ie, irq.if_, recomp::read_cpsr(cpu));
    s += buf;
    s += "game threads (coroutines): " + std::to_string(thread_count()) + "\n";
    s += arm7_summary() + "\n";
    std::snprintf(buf, sizeof buf, "card: %llu ROM reads (%llu bytes), %llu save reads, %llu save writes\n",
                  static_cast<unsigned long long>(card_stats.rom_reads), static_cast<unsigned long long>(card_stats.rom_bytes),
                  static_cast<unsigned long long>(card_stats.backup_reads), static_cast<unsigned long long>(card_stats.backup_writes));
    s += buf;
    if (screens.frame > 0) s += "screens at frame " + std::to_string(screens.frame) + ":\n" + screens_text(screens);
    s += "registers:";
    for (int i = 0; i < 16; ++i) s += (i % 8 == 0 ? "\n " : "") + std::string(" r") + std::to_string(i) + "=" + hex(cpu.r[i]);
    s += "\nlast functions entered (oldest first):\n";
    std::string prev;
    int repeat = 0;
    auto flush = [&] {
        if (prev.empty()) return;
        s += "  " + prev + (repeat > 1 ? "  (" + std::to_string(repeat) + "x)" : "") + "\n";
    };
    const uint32_t count = std::min<uint32_t>(recomp::trace_pos, recomp::kTraceSize);
    for (uint32_t i = recomp::trace_pos - count; i != recomp::trace_pos; ++i) {
        const recomp::TraceEntry& e = recomp::trace_ring[i % recomp::kTraceSize];
        const std::string name = std::string(e.module ? e.module : "?") + ":" + hex(e.addr);
        if (name == prev) {
            ++repeat;
            continue;
        }
        flush();
        prev = name;
        repeat = 1;
    }
    flush();
    return s;
}

}  // namespace ds
