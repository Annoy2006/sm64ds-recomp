// The window, the keyboard, gamepads and the mouse as the DS's buttons and touch screen. With SDL3
// (RECOMP_HAVE_SDL3); without it, frontend_open says so and fails.
//
// Two layouts. Single (the default): one big picture, 16:9 (the 3D frame wider, gpu3d_set_wide) or 4:3,
// and the other screen small (4:3) at the bottom right, about 1 cm from the window's edges. Which screen
// is big follows the game's scene (scene.hpp): in the courses the upper one with the map small, in menus
// and minigames the touchscreen (4:3). Tab swaps them until the next scene. Dual: both screens one above
// the other, as on the DS.
//
// Keys (by position, as on a German or US keyboard): arrow keys = D-pad, D = A, S = B, W = X, A = Y,
// Q = L, E = R, Enter = Start, Backspace or right Shift = Select; Tab = swap the big and the small
// picture, F11 = full screen, F12 = a snapshot for the log (a screenshot, the threads and the display
// registers), M = sound off and on, F10 = the settings panel (the 3D resolution from the DS's own up to 8
// times as large or "Auto" to fit the window, the layout, 16:9 or 4:3, the size of the small picture).
// Gamepads by position: right/bottom/top/left face button = A/B/X/Y, shoulders and triggers = L/R,
// Start/Back = Start/Select, D-pad and left stick = D-pad, right stick pressed = swap. Left mouse button
// on the touchscreen's picture = touch.
#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "lang.hpp"

namespace ds {

enum Button : uint8_t { kButtonA, kButtonB, kSelect, kStart, kRight, kLeft, kUp, kDown, kButtonR, kButtonL, kButtonX, kButtonY, kButtonCount };

struct InputState {
    std::array<bool, kButtonCount> held{};
    bool touching = false;
    int touch_x = 0, touch_y = 0;  // pixels on the lower screen
    // The gamepad's left stick (-1..1, y down) and the D-pad directions only it holds (kRight..kDown).
    float stick_x = 0, stick_y = 0;
    std::array<bool, 4> stick_dpad{};  // Right, Left, Up, Down
    float camera_x = 0;  // the right stick's x (-1..1, right positive): turns the camera (camera_stick.hpp)
    float camera_y = 0;  // ... and its y (-1..1, up positive): zooms
};

// Into the DS: KEYINPUT (active low), the ARM7's X/Y buttons and touch screen. Opposite directions held
// together (the D-pad cannot do that) count as neither; touch positions are clamped to the screen. The
// stick goes to the analog hooks (analog.hpp), the right stick to the camera's (camera_stick.hpp).
void apply_input(const InputState& s);

enum class Layout : uint8_t { Single, Dual };
// The gamepad's four buttons: Ds by their place as on the DS (right A, bottom B, top X, left Y), Xbox by
// their letters (A at the bottom is A, B right is B, X left is X, Y top is Y).
enum class PadLayout : uint8_t { Ds, Xbox };

struct FrontendOptions {
    // Window size: Single in multiples of 342x192 (16:9) or 256x192 (4:3), Dual of 256x384; 0: as large
    // as fits.
    int scale = 0;
    bool fullscreen = false;
    int volume = 100;  // sound in percent (0: no sound device opened)
    int resolution = 0;  // the 3D frame at 1-8 times the DS's resolution; 0: Auto, as large as the window shows it
    Layout layout = Layout::Single;
    bool widescreen = true;  // Single: the big picture 16:9; false: 4:3
    int map_size = 30;       // Single: the small picture's height, percent of the window's (kMapSizeMin-Max)
    PadLayout pad = PadLayout::Ds;
    // The left stick stepless, as the game's analog input in the courses (analog.hpp); false: eight
    // directions like the D-pad everywhere.
    bool analog = true;
    // The left stick tilted (almost) all the way also holds Y, the DS's run button; not in the scenes where
    // the touchscreen is big (menus, minigames), and not where the stick is the analog input.
    bool stick_run = true;
    // The right stick pushed right turns the view right; true: left.
    bool camera_invert = false;
    // Single: while the touchscreen is the small picture, it shows the 3D world from above around Mario
    // instead (top_view.hpp); V, R3 held or the panel switch it. How far it reaches: kTopZoom* (0 near,
    // 1 middle, 2 far); its up turns with the camera, or (top_turn false) stays fixed.
    bool top_view = false;
    int top_zoom = 1;
    bool top_turn = true;
    // The large 3D frames on the graphics card (OpenGL 3.3, render3d_gl.hpp) if it can; false, or if it
    // cannot: by the processor (render3d.cpp).
    bool gpu = true;
    // The program's language (lang.hpp) and the game's (the firmware's number): the one the game runs in
    // now. Another chosen in the panel starts the game again once the panel closes (frontend_restart_requested).
    UiLang ui_lang = UiLang::En;
    int game_language = 1;
    // Settings changed in the window are saved there (resolution, renderer, layout, aspect, map_size,
    // fullscreen, pad, analog, stick_run, camera_invert, top_view, top_zoom, top_turn, language,
    // game_language): into a .json file as config.json's values (config_json.hpp), into another as key=value
    // lines; empty: not saved.
    std::filesystem::path settings_file;
    // Shown in the window's hint at the start (config.json could not be read).
    std::string start_notice;
};
inline constexpr int kMapSizeMin = 15, kMapSizeMax = 50, kMapSizeStep = 5;

// "auto" -> 0, "1".."8" (also "4x") -> that; -1 if neither.
int parse_resolution(const std::string& text);
// "single" / "dual"; false if neither.
bool parse_layout(const std::string& text, Layout& layout);
// "16:9" -> true, "4:3" -> false; false if neither.
bool parse_aspect(const std::string& text, bool& widescreen);
// kMapSizeMin to kMapSizeMax ("30" or "30%"), rounded to kMapSizeStep; -1 if not a number in that range.
int parse_map_size(const std::string& text);
// "ds" / "xbox"; false if neither.
bool parse_pad(const std::string& text, PadLayout& pad);
// "nah" (also "near", "0") -> 0, "mittel" ("middle", "1") -> 1, "weit" ("far", "2") -> 2; -1 if none.
int parse_top_zoom(const std::string& text);
// "gpu" (also "grafikkarte", "opengl") -> true, "cpu" (also "prozessor", "software") -> false; false if none.
bool parse_renderer(const std::string& text, bool& gpu);
// "1", "on", "an", "ja", "yes", "true" / "0", "off", "aus", "nein", "no", "false"; false if none of them.
bool parse_on_off(const std::string& text, bool& on);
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
// The panel closed with another game language than the one running: true once, with that language (the
// firmware's number). The game is then started again in the same window: run_game ends with
// kGameRestart without closing it, and the next run_game's frontend_open takes it over as it is.
bool frontend_restart_requested(int& game_language);
// For tests: what the window shows (0xFFRRGGBB, row by row); empty without a window.
std::vector<uint32_t> frontend_capture(int& width, int& height);
// For tests: where the resolution slider is in the window (pixels: from x0 to x1 at height y) while the
// panel is open, and the resolution set (0 Auto, 1-8); false without a window or with the panel closed.
bool frontend_slider(float& x0, float& x1, float& y, int& resolution);
// For tests: where the window shows what (pixels of the window).
inline constexpr int kPanelRows = 15;
struct FrontendView {
    float big[4]{}, small[4]{};  // x, y, width, height: the big picture and the small one (Dual: upper, lower screen)
    float touch[4]{};            // the touchscreen's picture (4:3)
    bool touch_big = false;      // Single: the touchscreen is the big picture
    bool wide = false;           // the 3D frame is drawn 16:9 for the big picture
    Layout layout = Layout::Single;
    int map_size = 0;
    PadLayout pad = PadLayout::Ds;
    bool analog = false;
    bool stick_run = false;
    bool camera_invert = false;
    bool top_view = false;       // the setting: the small picture shows the top view (instead of the touchscreen)
    int top_zoom = 0;
    bool top_turn = false;
    bool top_shown = false;      // it shows the top view now (Single, touchscreen small, the game's camera seen)
    UiLang ui_lang = UiLang::En; // the program's language
    int game_language = 0;       // the game's, as chosen (the firmware's number)
    bool restart_pending = false; // chosen another than the running one: the game starts again as the panel closes
    bool gpu = false;            // the setting: the large 3D frames on the graphics card
    bool gpu_usable = false;     // the graphics card's context exists and has not failed
    bool fullscreen = false;     // asked for (F11, the panel or the setting)
    bool panel = false;          // the settings panel is open
    int row = 0;                 // the panel's chosen row
    std::string notice;          // the hint's message while it shows one
    // The panel's rows while it is open: resolution, renderer, layout, aspect, map size, fullscreen, pad,
    // stick, running, camera, small picture, top view's reach, its up, the program's language, the game's.
    float rows[kPanelRows][4]{};
};
bool frontend_view(FrontendView& view);

}  // namespace ds
