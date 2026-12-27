// Running the recompiled game: load the ROM, boot it like the firmware, run the ARM9 entry point with
// the clock paced to the host (or virtual, for tests), and report what happened when it stops.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "frontend.hpp"
#include "hw.hpp"
#include "recomp/ops.hpp"
#include "rom.hpp"

namespace ds {

// Input at fixed frames, for runs without a window: from frame `start` for `frames` frames, the buttons in
// `buttons` (bits in Button order) are held, and the touch screen is touched at (x, y) if `touch`.
struct ScriptedInput {
    uint64_t start = 0, frames = 1;
    uint16_t buttons = 0;
    bool touch = false;
    int x = 0, y = 0;
};

// "FRAME+FRAMES=WHAT,..." with WHAT one of A B X Y L R START SELECT UP DOWN LEFT RIGHT or touch:X:Y, several
// joined by '&' ("300+10=touch:128:96", "600+5=A&RIGHT"). Empty on a syntax error, with the reason in `error`.
std::vector<ScriptedInput> parse_input_script(const std::string& text, std::string& error);

struct GameOptions {
    std::filesystem::path rom_path;
    std::filesystem::path extract_dir;  // dsd's extracted ROM: the secure area if the dump's is encrypted
    std::filesystem::path save_path;    // backup memory (empty: not kept)
    ClockMode mode = ClockMode::Paced;
    double seconds = 0;          // stop after this much host time (0: no limit)
    double resolution_at = 0;    // without a window: draw the 3D frame large (frontend.resolution) from this host second on
    bool wide = false;           // without a window: from resolution_at on also 16:9 (gpu3d_set_wide; last-hires.png)
    uint64_t max_frames = 0;     // stop after this many frames (0: no limit)
    double status_interval = 5;  // host seconds between status lines in the log (0: none)
    FirmwareSettings firmware;
    std::filesystem::path screenshot_dir;  // PNGs of both screens go here (empty: none)
    uint64_t screenshot_every = 0;         // a screenshot every this many frames, and one at the end (last.png)
    bool screenshot_pairs = false;         // and one of the frame after each (games that alternate their screens)
    bool window = false;                   // show the game in a window and take input from it (needs SDL3)
    FrontendOptions frontend;
    std::string crash_test;  // test hook: "segv" or "stack" crashes the program on purpose at frame 3
    // Test hook: at this frame (0: never) the run ends as if the window had asked for restart_language.
    uint64_t restart_at = 0;
    int restart_language = 1;
    std::vector<ScriptedInput> input_script;  // input without a window (test runs); ignored with one
    std::filesystem::path wav_path;           // the sound as a WAV file (empty: none)
    // Replacement textures (texture_pack.hpp): pictures in textures_dir; each texture drawn written to
    // textures_seen_dir (empty: neither).
    std::filesystem::path textures_dir, textures_seen_dir;
    // Replacement models (model_pack.hpp): the *.smdl files the launcher made, in models_dir (empty: none).
    std::filesystem::path models_dir;
};

// Exit codes of run_game.
constexpr int kGameStopped = 0;  // a limit (time, frames) was reached
constexpr int kGameFailed = 1;   // the game hit something the runtime cannot do
constexpr int kGameSetup = 2;    // no game ran (ROM missing, wrong ROM for the generated code, ...)
// The window asked for another game language (frontend_restart_requested): start the game again with
// restart_game_language() as the firmware's language; the window stays open for it.
constexpr int kGameRestart = 4;  // (3 is kGameCrashed, crash.hpp)

int run_game(recomp::Cpu& cpu, const GameOptions& options, const recomp::ModuleInfo* const* modules, size_t module_count);

// After kGameRestart: the language the window asked for (the firmware's number).
int restart_game_language();

// What happened: frames, interrupts, threads, PXI, card, the last functions entered.
std::string game_report(recomp::Cpu& cpu);

}  // namespace ds
