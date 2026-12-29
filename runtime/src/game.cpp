#include "game.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <thread>

#include "arm7.hpp"
#include "camera_stick.hpp"
#include "card.hpp"
#include "challenge.hpp"
#include "gpu3d.hpp"
#include "model_pack.hpp"
#include "workers.hpp"
#include "io.hpp"
#include "rom_files.hpp"
#include "log.hpp"
#include "scene.hpp"
#include "memory.hpp"
#include "png.hpp"
#include "pxi.hpp"
#include "recomp/dispatch.hpp"
#include "runtime.hpp"
#include "snd_driver.hpp"
#include "spu.hpp"
#include "texture_pack.hpp"
#include "threads.hpp"
#include "top_view.hpp"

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
    bool restarting = false;  // ... or the window asked for another game language
    std::string stop_reason;
    size_t script_started = 0;  // scripted inputs logged as started
    int script_active = -1;     // the inputs held now, as a key (-1: none applied yet)
    uint64_t pair_shot = 0;     // the frame after a screenshot, taken too (--shot-pairs; 0: none due)
    bool snapshot_pending = false;  // F12: taken at frame snapshot_at
    uint64_t snapshot_at = 0;
    bool hires_pending = false;  // without a window: high resolution starts at options.resolution_at
    // Hang detection: the last frame the screens changed or the 3D engine got a new frame.
    uint64_t progress_frame = 0, hashed_frame = ~0ull, screen_hash = 0, swaps_seen = 0;
    uint64_t stall_since = 0;
    bool stalled = false;
    int stall_reports = 0;
    // Sound: taken from the sound hardware once per frame, to the window and the WAV file.
    uint64_t audio_frame = ~0ull;
    std::vector<int16_t> audio;
    WavWriter wav;
};
Run* run = nullptr;
int restart_language = 1;

void pump_audio(bool force = false) {
    if (!force && display.frames == run->audio_frame) return;
    run->audio_frame = display.frames;
    snd_render_to_now();
    run->audio.clear();
    spu_take(run->audio);
    if (run->options.window) frontend_audio(run->audio);
    if (run->wav.is_open()) run->wav.write(run->audio);
}

// What the hang detection saw in the last run (for the report, which comes after the run).
struct StallStats {
    uint64_t longest = 0, from = 0;
    bool at_end = false;
} stall_stats;

const char* const kScriptButtons[] = {"A", "B", "SELECT", "START", "RIGHT", "LEFT", "UP", "DOWN", "R", "L", "X", "Y"};

// Scripted input (runs without a window): what is held at this frame, applied when it changes.
void scripted_input() {
    const std::vector<ScriptedInput>& script = run->options.input_script;
    const uint64_t frame = display.frames;
    InputState in;
    int key = 0;
    for (size_t i = 0; i < script.size(); ++i) {
        const ScriptedInput& e = script[i];
        if (frame < e.start || frame >= e.start + e.frames) continue;
        key |= 1 << i;
        for (int b = 0; b < kButtonCount; ++b)
            if (e.buttons & (1u << b)) in.held[b] = true;
        if (e.touch) {
            in.touching = true;
            in.touch_x = e.x;
            in.touch_y = e.y;
        }
        if (i >= run->script_started) {
            std::string what;
            for (int b = 0; b < kButtonCount; ++b)
                if (e.buttons & (1u << b)) what += std::string(what.empty() ? "" : "+") + kScriptButtons[b];
            if (e.touch) what += (what.empty() ? "" : "+") + std::string("touch ") + std::to_string(e.x) + "," + std::to_string(e.y);
            log("input: frame " + std::to_string(frame) + ", " + what + " for " + std::to_string(e.frames) + " frames");
            run->script_started = i + 1;
        }
    }
    if (key != run->script_active) {
        apply_input(in);
        run->script_active = key;
    }
}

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

// The function a code address lies in ("main:02012345+0x1c"), from the module's function table.
std::string function_of(recomp::Cpu& cpu, uint32_t addr) {
    const recomp::ModuleInfo* m = recomp::module_at(cpu, addr);
    if (!m || !m->function_count) return hex(addr);
    const recomp::FunctionEntry* f = m->functions;
    size_t lo = 0, hi = m->function_count;  // the last entry at or below addr
    while (hi - lo > 1) {
        const size_t mid = (lo + hi) / 2;
        (f[mid].addr <= addr ? lo : hi) = mid;
    }
    if (f[lo].addr > addr) return std::string(m->name) + ":" + hex(addr);
    char off[16];
    std::snprintf(off, sizeof off, "+0x%x", addr - f[lo].addr);
    return std::string(m->name) + ":" + hex(f[lo].addr) + (addr == f[lo].addr ? "" : off);
}

// Return addresses on a thread's stack: words that point just behind a call instruction (BL, BLX, or
// "mov lr, pc" before a BX) in loaded code. A guess at the call chain, innermost first.
std::string call_chain(recomp::Cpu& cpu, uint32_t sp) {
    std::string out;
    int found = 0;
    for (uint32_t a = sp & ~3u; a < (sp & ~3u) + 0x1000 && found < 10; a += 4) {
        if (!cpu_readable(a)) break;
        const uint32_t v = recomp::read32(cpu, a);
        if (v < 0x01000000 || v >= 0x03000000) continue;
        bool call = false;
        if (v & 1) {
            const uint32_t at = (v & ~1u) - 2;
            if (!cpu_readable(at) || !recomp::module_at(cpu, at)) continue;
            const uint16_t h = recomp::read16(cpu, at);
            call = (h & 0xE800) == 0xE800 || (h & 0xFF87) == 0x4780;
        } else if ((v & 3) == 0) {
            const uint32_t at = v - 4;
            if (!cpu_readable(at) || !recomp::module_at(cpu, at)) continue;
            const uint32_t w = recomp::read32(cpu, at);
            call = ((w & 0x0F000000) == 0x0B000000 && (w >> 28) != 0xF) || (w & 0xFE000000) == 0xFA000000 ||
                   (w & 0x0FFFFFF0) == 0x012FFF30 ||
                   ((w & 0x0FFFFFF0) == 0x012FFF10 && cpu_readable(v - 8) && recomp::read32(cpu, v - 8) == 0xE1A0E00F);
        }
        if (!call) continue;
        out += (found++ ? " < " : "") + function_of(cpu, (v & ~1u) - ((v & 1) ? 2 : 4));
    }
    return out.empty() ? "-" : out;
}

std::string trace_text(const std::vector<recomp::TraceEntry>& entries) {
    std::string out, prev;
    int repeat = 0;
    auto flush = [&] {
        if (prev.empty()) return;
        out += (out.empty() ? "" : " ") + prev + (repeat > 1 ? "(" + std::to_string(repeat) + "x)" : "");
    };
    for (const recomp::TraceEntry& e : entries) {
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
    return out.empty() ? "-" : out;
}

// Every game thread: how often it ran, the functions it entered last, the calls on its stack.
std::string threads_text(recomp::Cpu& cpu) {
    std::string s;
    for (const ThreadInfo& t : thread_infos(cpu)) {
        char buf[160];
        std::snprintf(buf, sizeof buf, "  thread %u%s: %s, switched to %llu times, sp %08x%s\n",
                      (t.token & 0xFFFF) / 16, t.start_pc ? (" (starts at " + hex(t.start_pc) + ")").c_str() : " (the first)",
                      t.running ? "running" : "waiting", static_cast<unsigned long long>(t.runs), t.sp, "");
        s += buf;
        if (!t.running) s += "    entered last: " + trace_text(t.last) + "\n";
        s += "    calls on the stack (innermost first, a guess): " + call_chain(cpu, t.sp) + "\n";
    }
    return s;
}

// The display registers: which engine shows where, what each draws, VRAM banks, capture, brightness.
std::string display_text() {
    char buf[512];
    auto r16 = [](uint32_t off) { return static_cast<unsigned>(io::reg16(off)); };
    auto r32 = [](uint32_t off) { return static_cast<unsigned>(io::reg32(off)); };
    std::snprintf(buf, sizeof buf,
                  "  POWCNT1 %04x (engine A on the %s screen), DISP3DCNT %04x, DISPCAPCNT %08x (captures %llu, %llu of them "
                  "into a bank not mapped to the CPU)\n"
                  "  engine A: DISPCNT %08x, BG0-3CNT %04x %04x %04x %04x, BLDCNT %04x, BLDALPHA %04x, MASTER_BRIGHT %04x\n"
                  "  engine B: DISPCNT %08x, BG0-3CNT %04x %04x %04x %04x, BLDCNT %04x, BLDALPHA %04x, MASTER_BRIGHT %04x\n"
                  "  VRAMCNT A-I: %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                  r16(0x304), (r16(0x304) & 0x8000) ? "top" : "bottom", r16(0x060), r32(0x064),
                  static_cast<unsigned long long>(capture_stats.captures), static_cast<unsigned long long>(capture_stats.not_lcdc),
                  r32(0x000), r16(0x008), r16(0x00A), r16(0x00C), r16(0x00E), r16(0x050), r16(0x052), r16(0x06C),
                  r32(0x1000), r16(0x1008), r16(0x100A), r16(0x100C), r16(0x100E), r16(0x1050), r16(0x1052), r16(0x106C),
                  mem.vramcnt[0], mem.vramcnt[1], mem.vramcnt[2], mem.vramcnt[3], mem.vramcnt[4], mem.vramcnt[5],
                  mem.vramcnt[6], mem.vramcnt[7], mem.vramcnt[8]);
    return buf;
}

uint64_t screens_hash() {
    uint64_t h = 1469598103934665603ull;
    for (uint32_t v : screens.top) h = (h ^ v) * 1099511628211ull;
    for (uint32_t v : screens.bottom) h = (h ^ v) * 1099511628211ull;
    return h;
}

// Hang detection: the screens did not change and the 3D engine got no new frame for 3 seconds. Logs the
// threads and the display state (the first 5 times), and when the screens change again.
constexpr uint64_t kStallFrames = 180;
void watch_progress(recomp::Cpu& cpu) {
    if (screens.frame != run->hashed_frame) {
        run->hashed_frame = screens.frame;
        const uint64_t h = screens_hash();
        if (h != run->screen_hash) {
            run->screen_hash = h;
            run->progress_frame = screens.frame;
        }
    }
    if (gpu3d_stats.swaps != run->swaps_seen) {
        run->swaps_seen = gpu3d_stats.swaps;
        run->progress_frame = display.frames;
    }
    if (run->stalled && run->progress_frame > run->stall_since) {
        run->stalled = false;
        const uint64_t length = run->progress_frame - run->stall_since;
        log("stall over: the screens change again at frame " + std::to_string(run->progress_frame) + " (after " +
            std::to_string(length) + " frames)");
    }
    if (!run->stalled && display.frames > run->progress_frame + kStallFrames) {
        run->stalled = true;
        run->stall_since = run->progress_frame;
        if (run->stall_reports++ < 5) {
            log("stall: nothing changed on the screens and no new 3D frame since frame " + std::to_string(run->progress_frame) +
                " (now " + std::to_string(display.frames) + "); the threads and the display:\n" + threads_text(cpu) +
                display_text());
        }
    }
    if (run->stalled && display.frames - run->stall_since > stall_stats.longest) {
        stall_stats.longest = display.frames - run->stall_since;
        stall_stats.from = run->stall_since;
    }
}

void status_line() {
    char buf[256];
    std::snprintf(buf, sizeof buf, "status: %.1f s, frame %llu (%.1f s emulated), irqs %llu, threads %zu, PXI words %llu, card reads %llu, 3D frames %llu, in %s",
                  host_seconds(), static_cast<unsigned long long>(display.frames),
                  static_cast<double>(sched.now) / static_cast<double>(kClockHz), static_cast<unsigned long long>(irq.delivered),
                  thread_count(), [] {
                      unsigned long long n = 0;
                      for (uint64_t w : arm7_stats.words_by_tag) n += w;
                      return n;
                  }(),
                  static_cast<unsigned long long>(card_stats.rom_reads), static_cast<unsigned long long>(gpu3d_stats.swaps),
                  last_function().c_str());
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

void on_poll(recomp::Cpu& cpu) {
    if (run->stopping) return;  // already unwinding (another coroutine)
    watch_progress(cpu);
    if (!run->options.crash_test.empty() && display.frames >= 3) crash_test(run->options.crash_test);
    pump_audio();
    if (run->options.window && !frontend_update()) stop("window closed");
    int language = 0;
    if (!(run->options.window && frontend_restart_requested(language)) && run->options.restart_at &&
        display.frames >= run->options.restart_at)
        language = run->options.restart_language;
    if (language > 0) {
        restart_language = language;
        run->restarting = true;
        stop(std::string("the game starts again in another language (") + game_language_name(language) + ")");
    }
    if (run->options.window && frontend_snapshot_requested()) {
        // While the graphics card draws the 3D, the DS's own picture is made without it: a few frames
        // with it first, for the screenshot.
        run->snapshot_at = display.frames + (gpu3d_native_skipped() ? 3 : 0);
        run->snapshot_pending = true;
        gpu3d_want_native(5);
    }
    if (run->snapshot_pending && display.frames >= run->snapshot_at) {
        run->snapshot_pending = false;
        std::string shot;
        if (!run->options.screenshot_dir.empty()) {
            char name[32];
            std::snprintf(name, sizeof name, "f12_%05llu.png", static_cast<unsigned long long>(screens.frame));
            shot = write_screens_png(run->options.screenshot_dir / name, screens)
                       ? ", screenshot " + (run->options.screenshot_dir / name).string()
                       : ", could not write the screenshot";
        }
        log("snapshot (F12) at frame " + std::to_string(display.frames) + shot + "; the threads and the display:\n" +
            threads_text(cpu) + display_text());
    }
    if (!run->options.window && !run->options.input_script.empty()) scripted_input();
    if (run->hires_pending && host_seconds() >= run->options.resolution_at) {
        run->hires_pending = false;
        gpu3d_set_hires_scale(run->options.frontend.resolution);
        if (run->options.wide) gpu3d_set_wide(true);
        log("3D: from frame " + std::to_string(display.frames) + " on also drawn at " +
            std::to_string(run->options.frontend.resolution) + "x" + (run->options.wide ? " and 16:9" : "") + " on " +
            std::to_string(worker_threads()) + " threads (last-hires.png at the end)");
    }
    if (run->time_up.load(std::memory_order_relaxed))
        stop("time limit reached (" + std::to_string(static_cast<int>(run->options.seconds)) + " s)");
    if (run->options.max_frames && display.frames >= run->options.max_frames)
        stop("frame limit reached (" + std::to_string(run->options.max_frames) + " frames)");
    const bool pair_due = run->pair_shot && screens.frame >= run->pair_shot;
    if ((run->options.screenshot_every && screens.frame >= run->next_shot) || pair_due) {
        char name[32];
        std::snprintf(name, sizeof name, "frame_%05llu.png", static_cast<unsigned long long>(screens.frame));
        if (!write_screens_png(run->options.screenshot_dir / name, screens)) log_once("could not write a screenshot", 0);
        if (pair_due) {
            run->pair_shot = 0;
        } else {
            run->next_shot = (screens.frame / run->options.screenshot_every + 1) * run->options.screenshot_every;
            if (run->options.screenshot_pairs) run->pair_shot = screens.frame + 1;
        }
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

std::vector<ScriptedInput> parse_input_script(const std::string& text, std::string& error) {
    std::vector<ScriptedInput> out;
    size_t pos = 0;
    while (pos <= text.size()) {
        const size_t comma = std::min(text.find(',', pos), text.size());
        const std::string item = text.substr(pos, comma - pos);
        pos = comma + 1;
        if (item.empty()) {
            if (comma == text.size()) break;
            continue;
        }
        ScriptedInput e;
        const size_t plus = item.find('+'), eq = item.find('=');
        if (plus == std::string::npos || eq == std::string::npos || plus > eq) {
            error = "\"" + item + "\": expected FRAME+FRAMES=WHAT";
            return {};
        }
        char* end = nullptr;
        e.start = std::strtoull(item.c_str(), &end, 10);
        if (end != item.c_str() + plus) { error = "\"" + item + "\": the frame is not a number"; return {}; }
        e.frames = std::strtoull(item.c_str() + plus + 1, &end, 10);
        if (end != item.c_str() + eq || e.frames == 0) { error = "\"" + item + "\": the length is not a number above 0"; return {}; }
        size_t p = eq + 1;
        while (p <= item.size()) {
            const size_t amp = std::min(item.find('&', p), item.size());
            std::string what = item.substr(p, amp - p);
            p = amp + 1;
            for (char& c : what) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            if (what.rfind("TOUCH:", 0) == 0) {
                if (std::sscanf(what.c_str() + 6, "%d:%d", &e.x, &e.y) != 2) { error = "\"" + item + "\": touch:X:Y expected"; return {}; }
                e.touch = true;
                continue;
            }
            int b = 0;
            while (b < kButtonCount && what != kScriptButtons[b]) ++b;
            if (b == kButtonCount) { error = "\"" + item + "\": unknown button \"" + what + "\""; return {}; }
            e.buttons |= static_cast<uint16_t>(1u << b);
        }
        out.push_back(e);
    }
    if (out.size() > 30) { error = "at most 30 inputs"; return {}; }
    return out;
}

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

    if (!options.textures_dir.empty() || !options.textures_seen_dir.empty())
        tex3d::texture_pack_open(options.textures_dir, options.textures_seen_dir);
    model_pack_open(options.models_dir);
    // The figure's challenge (challenge.hpp): only with a window (the test runs stay as they are), its green
    // stars next to the save file.
    challenge_check_reset();
    challenge().open(options.window && !options.save_path.empty() ? options.save_path.parent_path() / "green_stars.txt"
                                                                  : std::filesystem::path{});

    // High resolution: the window sets it as it opens (Auto or the setting) and with F10; without one, as the
    // options say, from resolution_at on.
    gpu3d_set_hires_scale(1);
    gpu3d_set_wide(false);
    state.hires_pending = !options.window && (options.frontend.resolution > 1 || options.wide);
    if (options.window && !frontend_open(options.frontend)) {
        log("cannot start: no window (see above)");
        run = nullptr;
        return kGameSetup;
    }

    if (!options.wav_path.empty()) {
        if (state.wav.open(options.wav_path.string(), kSpuSampleRate))
            log("sound: recording to " + path_text(options.wav_path));
        else
            log("sound: cannot write " + path_text(options.wav_path));
    }
    state.start = Clock::now();
    state.next_shot = options.screenshot_every;
    stall_stats = {};
    state.next_status = state.start + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(options.status_interval));
    poll_hook = on_poll;
    // Paced: a host thread asks for a poll every millisecond, so the game keeps up with the clock and the
    // interrupts it is due; and it says when the time limit is up.
    std::atomic<bool> ticking{true};
    std::thread ticker;
    if (options.mode == ClockMode::Paced || options.seconds > 0) {
        ticker = std::thread([&] {
            while (ticking.load()) {
                host_sleep_ns(1000000);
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
            if (state.restarting) result = kGameRestart;
        } else {
            end = std::string("error: ") + e.what();
            result = kGameFailed;
        }
    }
    ticking.store(false);
    if (ticker.joinable()) ticker.join();
    poll_hook = nullptr;
    pump_audio(true);
    state.wav.close();
    if (options.window && result != kGameRestart) frontend_close();
    stall_stats.at_end = state.stalled;
    log("end: " + end);
    if (model_pack_active()) log("models: " + std::to_string(model_pack_hits()) + " display lists drawn as replacements");
    model_pack_close();
    challenge().close();
    if (!options.screenshot_dir.empty() && screens.frame > 0 && !write_screens_png(options.screenshot_dir / "last.png", screens))
        log("could not write " + (options.screenshot_dir / "last.png").string());
    if (!options.screenshot_dir.empty() && hires_screen.scale > 0 && (hires_screen.scale > 1 || hires_screen.width > kScreenWidth)) {
        const std::filesystem::path p = options.screenshot_dir / "last-hires.png";
        if (!write_png(p, hires_screen.pixels.data(), hires_screen.width * hires_screen.scale, kScreenHeight * hires_screen.scale))
            log("could not write " + p.string());
    }
    gpu3d_set_hires_scale(1);
    gpu3d_set_wide(false);
    gpu3d_hires_idle();
    tex3d::texture_pack_close();
    run = nullptr;
    return result;
}

int restart_game_language() { return restart_language; }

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
    std::snprintf(buf, sizeof buf, "3D: %llu commands, %llu swaps, %llu frames rendered; last list %u polygons, %u vertices%s\n",
                  static_cast<unsigned long long>(gpu3d_stats.commands), static_cast<unsigned long long>(gpu3d_stats.swaps),
                  static_cast<unsigned long long>(gpu3d_stats.frames_rendered), gpu3d_stats.polygons, gpu3d_stats.vertices,
                  gpu3d_stats.overflow ? " (polygon or vertex RAM ran full)" : "");
    s += buf;
    const HiresStats hs = gpu3d_hires_stats();
    if (hs.frames) {
        std::snprintf(buf, sizeof buf,
                      "3D high resolution: %dx, %llu frames drawn, %.1f ms each on average (longest %.1f) on %d threads; "
                      "the game waited for one %llu times, %.2f ms per frame on average\n",
                      hs.scale, static_cast<unsigned long long>(hs.frames), hs.draw_ms / static_cast<double>(hs.frames), hs.max_ms,
                      worker_threads(), static_cast<unsigned long long>(hs.waits),
                      display.frames ? hs.wait_ms / static_cast<double>(display.frames) : 0.0);
        s += buf;
    }
    if (gpu3d_stats.wide_lists) {
        std::snprintf(buf, sizeof buf, "3D widescreen: %llu lists made 16:9, %llu of them with the view widened at the sides\n",
                      static_cast<unsigned long long>(gpu3d_stats.wide_lists), static_cast<unsigned long long>(gpu3d_stats.widened_lists));
        s += buf;
    }
    if (gpu3d_stats.top_lists) {
        const TopViewStats ts = top_view_stats();
        std::snprintf(buf, sizeof buf, "3D top view: %llu lists (%.0f polygons each), %llu box tests inside only for it\n",
                      static_cast<unsigned long long>(gpu3d_stats.top_lists),
                      static_cast<double>(gpu3d_stats.top_polygons) / static_cast<double>(gpu3d_stats.top_lists),
                      static_cast<unsigned long long>(gpu3d_stats.top_boxes));
        s += buf;
        std::snprintf(buf, sizeof buf,
                      "3D top view: %llu camera frames, %llu views from above, %llu other views, %llu actors drawn out of sight\n",
                      static_cast<unsigned long long>(ts.cameras), static_cast<unsigned long long>(ts.matrices),
                      static_cast<unsigned long long>(ts.other_views), static_cast<unsigned long long>(ts.drawn_anyway));
        s += buf;
    }
    const CameraStats& cs = camera_stats();
    if (cs.held || cs.zoom_asked) {
        std::snprintf(buf, sizeof buf,
                      "right stick: turned the camera in %llu frames (%llu slowed, %llu at full speed); zoom: %llu steps asked, "
                      "%llu closer (%llu into Mario's eyes), %llu farther, %llu at an end, %llu refused here, %llu not taken\n",
                      static_cast<unsigned long long>(cs.held), static_cast<unsigned long long>(cs.scaled),
                      static_cast<unsigned long long>(cs.full), static_cast<unsigned long long>(cs.zoom_asked),
                      static_cast<unsigned long long>(cs.zoom_closer), static_cast<unsigned long long>(cs.zoom_eyes),
                      static_cast<unsigned long long>(cs.zoom_farther), static_cast<unsigned long long>(cs.zoom_end),
                      static_cast<unsigned long long>(cs.zoom_refused), static_cast<unsigned long long>(cs.zoom_dropped));
        s += buf;
    }
    if (scene_changes()) {
        s += "scenes: " + std::to_string(scene_changes()) + " changes;";
        const std::vector<Scene>& h = scene_history();
        for (size_t i = h.size() > 30 ? h.size() - 30 : 0; i < h.size(); ++i)
            s += " " + h[i].name + "@" + std::to_string(h[i].frame) + (scene_wants_touch(h[i].name) ? "(touch)" : "");
        s += "\n";
    }
    s += rom_files_summary();
    if (previous_screens.frame > 0)
        s += "screens at frame " + std::to_string(previous_screens.frame) + ":\n" + screens_text(previous_screens);
    if (screens.frame > 0) s += "screens at frame " + std::to_string(screens.frame) + ":\n" + screens_text(screens);
    s += "display:\n" + display_text();
    if (stall_stats.longest)
        s += "longest time without a change on the screens: " + std::to_string(stall_stats.longest) + " frames from frame " +
             std::to_string(stall_stats.from) + (stall_stats.at_end ? " (until the end)" : "") + "\n";
    s += "threads:\n" + threads_text(cpu);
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
