// The window: both screens one above the other, the keyboard, gamepads and the mouse as the DS's
// buttons and touch screen. With SDL3 (RECOMP_HAVE_SDL3); without it, frontend_open says so and fails.
//
// Keys (by position, as on a German or US keyboard): arrow keys = D-pad, D = A, S = B, W = X, A = Y,
// Q = L, E = R, Enter = Start, Backspace or right Shift = Select; F11 = full screen, F12 = a snapshot for
// the log (a screenshot, the threads and the display registers), M = sound off and on, F10 = the settings
// panel (the 3D resolution: a slider from the DS's own up to 8 times as large, or "Auto" to fit the window).
// Gamepads by position: right/bottom/top/left face button = A/B/X/Y, shoulders and triggers = L/R,
// Start/Back = Start/Select, D-pad and left stick = D-pad. Left mouse button on the lower screen = touch.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace ds {

enum Button : uint8_t { kButtonA, kButtonB, kSelect, kStart, kRight, kLeft, kUp, kDown, kButtonR, kButtonL, kButtonX, kButtonY, kButtonCount };

struct InputState {
    std::array<bool, kButtonCount> held{};
    bool touching = false;
    int touch_x = 0, touch_y = 0;  // pixels on the lower screen
};

// Into the DS: KEYINPUT (active low), the ARM7's X/Y buttons and touch screen. Opposite directions held
// together (the D-pad cannot do that) count as neither; touch positions are clamped to the screen.
void apply_input(const InputState& s);

struct FrontendOptions {
    int scale = 0;  // window size in multiples of 256x384 (0: as large as fits, at most 3)
    bool fullscreen = false;
    int volume = 100;  // sound in percent (0: no sound device opened)
    int resolution = 0;  // the 3D frame at 1-8 times the DS's resolution; 0: Auto, as large as the window shows it
    std::filesystem::path settings_file;  // a changed resolution is saved there ("resolution="); empty: not saved
};

// "auto" -> 0, "1".."8" (also "4x") -> that; -1 if neither.
int parse_resolution(const std::string& text);
// Sets `key=value` in a settings file of "key=value" lines: the line of `key` is replaced (the first one)
// or added at the end, with `comment` above it if it is new. False if the file could not be written.
bool save_setting(const std::filesystem::path& file, const std::string& key, const std::string& value, const std::string& comment = "");

bool frontend_available();  // built with SDL3
// Opens the window. False (with a log line saying why) if there is no SDL3 or no display.
bool frontend_open(const FrontendOptions& options);
// Shows the newest complete frame (if a new one exists) and takes the input. False once the window was closed.
bool frontend_update();
// Sound: stereo 16-bit frames at kSpuSampleRate, queued for the sound device. The queue is held near
// 60 ms by playing up to 1% faster or slower; what comes while it is too long is dropped.
void frontend_audio(const std::vector<int16_t>& frames);
// True once after each press of F12.
bool frontend_snapshot_requested();
void frontend_close();
// For tests: what the window shows (0xFFRRGGBB, row by row); empty without a window.
std::vector<uint32_t> frontend_capture(int& width, int& height);
// For tests: where the resolution slider is in the window (pixels: from x0 to x1 at height y) while the
// panel is open, and the resolution set (0 Auto, 1-8); false without a window or with the panel closed.
bool frontend_slider(float& x0, float& x1, float& y, int& resolution);

}  // namespace ds
