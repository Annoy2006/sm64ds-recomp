// Input into the DS (KEYINPUT, the ARM7's X/Y and touch screen) and, in a build with SDL3, the window:
// opened on SDL's offscreen video driver, fed events as a user would make them, its picture read back.

#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <initializer_list>
#include <sstream>
#include <thread>

#include "analog.hpp"
#include "auto_scale.hpp"
#include "camera_stick.hpp"
#include "challenge.hpp"
#include "arm7.hpp"
#include "fixtures.hpp"
#include "config_json.hpp"
#include "frontend.hpp"
#include "game.hpp"
#include "gpu2d.hpp"
#include "gpu3d.hpp"
#include "hw.hpp"
#include "scene.hpp"
#include "test.hpp"
#include "top_view.hpp"

#ifdef RECOMP_HAVE_SDL3
#include <SDL3/SDL.h>
#endif

using namespace fixtures;

TEST(input_script) {
    std::string error;
    auto script = ds::parse_input_script("300+10=touch:128:96,600+5=a&Right&Y", error);
    CHECK(error.empty());
    CHECK_EQ(script.size(), 2u);
    CHECK_EQ(script[0].start, 300u);
    CHECK_EQ(script[0].frames, 10u);
    CHECK(script[0].touch);
    CHECK_EQ(script[0].x, 128);
    CHECK_EQ(script[0].y, 96);
    CHECK_EQ(script[0].buttons, 0u);
    CHECK_EQ(script[1].start, 600u);
    CHECK(!script[1].touch);
    CHECK_EQ(script[1].buttons, (1u << ds::kButtonA) | (1u << ds::kRight) | (1u << ds::kButtonY));
    CHECK(ds::parse_input_script("", error).empty() && error.empty());
    for (const char* bad : {"300=A", "300+0=A", "x+5=A", "300+5=JUMP", "300+5=touch:12", "300+5", "5=A+3"}) {
        error.clear();
        CHECK(ds::parse_input_script(bad, error).empty());
        CHECK(!error.empty());
    }
}

TEST(input_mapping) {
    recomp::Cpu cpu = fresh();
    ds::InputState s;
    s.held[ds::kButtonA] = s.held[ds::kStart] = s.held[ds::kButtonL] = s.held[ds::kButtonY] = true;
    ds::apply_input(s);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0001u & ~0x0008u & ~0x0200u);
    CHECK_EQ(recomp::read16(cpu, 0x04000130), ds::keypad.keyinput);
    CHECK(!ds::arm7_input.button_x);
    CHECK(ds::arm7_input.button_y);
    // Opposite directions together: neither; one alone: pressed.
    s = {};
    s.held[ds::kLeft] = s.held[ds::kRight] = s.held[ds::kUp] = true;
    ds::apply_input(s);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0040u);
    // Touch, clamped to the lower screen.
    s = {};
    s.touching = true;
    s.touch_x = 300;
    s.touch_y = -4;
    ds::apply_input(s);
    CHECK(ds::arm7_input.touching);
    CHECK_EQ(ds::arm7_input.touch_x, 255);
    CHECK_EQ(ds::arm7_input.touch_y, 0);
    ds::apply_input({});
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);
    CHECK(!ds::arm7_input.touching);
}


TEST(resolution_setting) {
    CHECK_EQ(ds::parse_resolution("auto"), 0);
    CHECK_EQ(ds::parse_resolution(" Auto "), 0);
    CHECK_EQ(ds::parse_resolution("1"), 1);
    CHECK_EQ(ds::parse_resolution("4x"), 4);
    CHECK_EQ(ds::parse_resolution("8"), 8);
    for (const char* bad : {"", "0", "9", "12", "x", "fast"}) CHECK_EQ(ds::parse_resolution(bad), -1);
    // The line is replaced where it is (Windows line ends kept), or added with its comment.
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_settings_test.txt";
    std::ofstream(file, std::ios::binary) << "# head\r\nscale=0\r\nresolution=2\r\nvolume=100\r\n";
    CHECK(ds::save_setting(file, "resolution", "auto"));
    auto read = [&] {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    };
    CHECK(read() == "# head\r\nscale=0\r\nresolution=auto\r\nvolume=100\r\n");
    std::ofstream(file, std::ios::binary) << "scale=0\nvolume=50\n";
    CHECK(ds::save_setting(file, "resolution", "6", "comment"));
    CHECK(read() == "scale=0\nvolume=50\n# comment\nresolution=6\n");
    std::filesystem::remove(file);
}

TEST(layout_settings) {
    ds::Layout l = ds::Layout::Dual;
    CHECK(ds::parse_layout("single", l) && l == ds::Layout::Single);
    CHECK(ds::parse_layout(" Dual", l) && l == ds::Layout::Dual);
    CHECK(!ds::parse_layout("both", l));
    bool wide = false;
    CHECK(ds::parse_aspect("16:9", wide) && wide);
    CHECK(ds::parse_aspect("4:3", wide) && !wide);
    CHECK(!ds::parse_aspect("21:9", wide));
    CHECK_EQ(ds::parse_map_size("30"), 30);
    CHECK_EQ(ds::parse_map_size("45%"), 45);
    CHECK_EQ(ds::parse_map_size("32"), 30);
    CHECK_EQ(ds::parse_map_size("33"), 35);
    CHECK_EQ(ds::parse_map_size("50"), 50);
    for (const char* bad : {"", "10", "51", "x", "-20", "3000"}) CHECK_EQ(ds::parse_map_size(bad), -1);
    // The touchscreen is big in the scenes of the list (a name ending in * for a prefix).
    CHECK(ds::scene_wants_touch("dScDSMT_c"));
    CHECK(ds::scene_wants_touch("dScMgCard_c"));
    CHECK(!ds::scene_wants_touch("Stage"));
    CHECK(!ds::scene_wants_touch(""));
    ds::set_touch_scenes("Stage, dScTitle*");
    CHECK(ds::scene_wants_touch("Stage"));
    CHECK(ds::scene_wants_touch("dScTitle_c"));
    CHECK(!ds::scene_wants_touch("dScDSMT_c"));
    ds::set_touch_scenes("");
    CHECK(ds::scene_wants_touch("dScDSMT_c"));
}

TEST(renderer_setting) {
    bool gpu = false;
    for (const char* g : {"gpu", " GPU ", "Grafikkarte", "opengl"}) {
        gpu = false;
        CHECK(ds::parse_renderer(g, gpu));
        CHECK(gpu);
    }
    for (const char* c : {"cpu", "Prozessor", "software"}) {
        gpu = true;
        CHECK(ds::parse_renderer(c, gpu));
        CHECK(!gpu);
    }
    gpu = true;
    CHECK(!ds::parse_renderer("vulkan", gpu));
    CHECK(gpu);
}

TEST(pad_settings) {
    ds::PadLayout pad = ds::PadLayout::Ds;
    CHECK(ds::parse_pad(" XBox ", pad));
    CHECK(pad == ds::PadLayout::Xbox);
    CHECK(ds::parse_pad("ds", pad));
    CHECK(pad == ds::PadLayout::Ds);
    CHECK(!ds::parse_pad("switch", pad));
    CHECK(pad == ds::PadLayout::Ds);
    bool on = false;
    for (const char* yes : {"1", "on", "An", "ja", "yes", "TRUE"}) {
        on = false;
        CHECK(ds::parse_on_off(yes, on));
        CHECK(on);
    }
    for (const char* no : {"0", "off", "aus", "Nein", "no", "false"}) {
        on = true;
        CHECK(ds::parse_on_off(no, on));
        CHECK(!on);
    }
    CHECK(!ds::parse_on_off("2", on));
    // A comment of two lines: each one a "# " line.
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_comment_test.txt";
    std::filesystem::remove(file);
    CHECK(ds::save_setting(file, "pad", "xbox", "first line\n# second line"));
    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    CHECK(ss.str() == "# first line\n# second line\npad=xbox\n");
    in.close();
    std::filesystem::remove(file);
}

TEST(top_view_settings) {
    CHECK_EQ(ds::parse_top_zoom("nah"), 0);
    CHECK_EQ(ds::parse_top_zoom(" Mittel "), 1);
    CHECK_EQ(ds::parse_top_zoom("far"), 2);
    CHECK_EQ(ds::parse_top_zoom("2"), 2);
    CHECK_EQ(ds::parse_top_zoom("3"), -1);
    CHECK_EQ(ds::parse_top_zoom("ganz weit"), -1);
    ds::UiLang lang = ds::UiLang::En;
    CHECK(ds::parse_ui_lang(" Deutsch ", lang) && lang == ds::UiLang::De);
    CHECK(ds::parse_ui_lang("EN", lang) && lang == ds::UiLang::En);
    CHECK(!ds::parse_ui_lang("fr", lang) && lang == ds::UiLang::En);
    CHECK_EQ(ds::parse_game_language("en"), 1);
    CHECK_EQ(ds::parse_game_language("Francais"), 2);
    CHECK_EQ(ds::parse_game_language("deutsch"), 3);
    CHECK_EQ(ds::parse_game_language("IT"), 4);
    CHECK_EQ(ds::parse_game_language("spanisch"), 5);
    CHECK_EQ(ds::parse_game_language("5"), 5);
    CHECK_EQ(ds::parse_game_language("ja"), -1);
    CHECK_EQ(ds::parse_game_language("0"), -1);
    CHECK(std::string(ds::game_language_key(3)) == std::string("de"));
    CHECK(std::string(ds::game_language_key(0)) == std::string("en"));
    CHECK(std::string(ds::game_language_name(5)) == std::string("Espanol"));
}

#ifdef RECOMP_HAVE_SDL3

namespace {

// Events are taken at most every 2 ms.
bool update() {
    std::this_thread::sleep_for(std::chrono::milliseconds(3));
    return ds::frontend_update();
}

void push_key(SDL_Scancode k, bool down) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.scancode = k;
    e.key.down = down;
    SDL_PushEvent(&e);
}

void push_mouse(SDL_EventType type, float x, float y) {
    int count = 0;
    SDL_Window** windows = SDL_GetWindows(&count);
    SDL_Event e{};
    e.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        e.motion.windowID = count ? SDL_GetWindowID(windows[0]) : 0;
        e.motion.x = x;
        e.motion.y = y;
    } else {
        e.button.windowID = count ? SDL_GetWindowID(windows[0]) : 0;
        e.button.button = SDL_BUTTON_LEFT;
        e.button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        e.button.x = x;
        e.button.y = y;
    }
    SDL_free(windows);
    SDL_PushEvent(&e);
}

}  // namespace

TEST(window_offscreen) {
    fresh();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    ds::FrontendOptions options;
    options.scale = 2;
    options.layout = ds::Layout::Dual;
    CHECK(ds::frontend_available());
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    // The picture: the top screen above the bottom one, each pixel doubled.
    ds::screens.top.fill(0xFFFB0000u);
    ds::screens.bottom.fill(0xFF0000FBu);
    ds::screens.bottom[10 * 256 + 20] = 0xFF00FB00u;
    ds::screens.frame = 7;
    CHECK(update());
    int w = 0, h = 0;
    const std::vector<uint32_t> px = ds::frontend_capture(w, h);
    CHECK_EQ(w, 512);
    CHECK_EQ(h, 768);
    if (w == 512 && h == 768) {
        CHECK_EQ(px[0], 0xFFFB0000u);
        CHECK_EQ(px[383 * 512 + 511], 0xFFFB0000u);
        CHECK_EQ(px[384 * 512], 0xFF0000FBu);
        CHECK_EQ(px[(384 + 20) * 512 + 40], 0xFF00FB00u);
        CHECK_EQ(px[(384 + 21) * 512 + 41], 0xFF00FB00u);
        CHECK_EQ(px[(384 + 22) * 512 + 42], 0xFF0000FBu);
    }

    // Keyboard: D is A, arrows the D-pad, W is X (an ARM7 button).
    push_key(SDL_SCANCODE_D, true);
    push_key(SDL_SCANCODE_LEFT, true);
    push_key(SDL_SCANCODE_W, true);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0001u & ~0x0020u);
    CHECK(ds::arm7_input.button_x);
    push_key(SDL_SCANCODE_D, false);
    push_key(SDL_SCANCODE_LEFT, false);
    push_key(SDL_SCANCODE_W, false);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);
    CHECK(!ds::arm7_input.button_x);

    // A gamepad: the right face button is A, the left stick pushed up is Up, the right trigger R.
    SDL_Event e{};
    e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN;
    e.gbutton.which = 42;
    e.gbutton.button = SDL_GAMEPAD_BUTTON_EAST;
    e.gbutton.down = true;
    SDL_PushEvent(&e);
    e = {};
    e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
    e.gaxis.which = 42;
    e.gaxis.axis = SDL_GAMEPAD_AXIS_LEFTY;
    e.gaxis.value = -30000;
    SDL_PushEvent(&e);
    e.gaxis.axis = SDL_GAMEPAD_AXIS_RIGHT_TRIGGER;
    e.gaxis.value = 20000;
    SDL_PushEvent(&e);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0001u & ~0x0040u & ~0x0100u);

    // Mouse: the left button on the lower screen is a touch there (window pixels / 2); on the upper none.
    push_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, 200, 384 + 100);
    CHECK(update());
    CHECK(ds::arm7_input.touching);
    CHECK_EQ(ds::arm7_input.touch_x, 100);
    CHECK_EQ(ds::arm7_input.touch_y, 50);
    push_mouse(SDL_EVENT_MOUSE_MOTION, 30, 384 + 300);
    CHECK(update());
    CHECK_EQ(ds::arm7_input.touch_x, 15);
    CHECK_EQ(ds::arm7_input.touch_y, 150);
    push_mouse(SDL_EVENT_MOUSE_MOTION, 30, 100);
    CHECK(update());
    CHECK(!ds::arm7_input.touching);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_UP, 30, 100);
    CHECK(update());
    CHECK(!ds::arm7_input.touching);

    // F12: a snapshot request, taken once; held down (key repeat) it is not asked again.
    CHECK(!ds::frontend_snapshot_requested());
    const uint16_t keys_before = ds::keypad.keyinput;  // F12 is no DS button
    push_key(SDL_SCANCODE_F12, true);
    CHECK(update());
    CHECK(ds::frontend_snapshot_requested());
    CHECK(!ds::frontend_snapshot_requested());
    e = {};
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.scancode = SDL_SCANCODE_F12;
    e.key.down = true;
    e.key.repeat = true;
    SDL_PushEvent(&e);
    CHECK(update());
    CHECK(!ds::frontend_snapshot_requested());
    push_key(SDL_SCANCODE_F12, false);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, keys_before);

    // Closing the window.
    e = {};
    e.type = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
    SDL_PushEvent(&e);
    CHECK(!update());
    ds::frontend_close();
    ds::apply_input({});
}


// The settings panel: F10 opens it over the upper screen, the arrow keys and the mouse on the slider
// change the 3D resolution (the game gets no arrow keys meanwhile), closing it saves the setting; Auto
// follows the window's size. The large picture of engine A is shown in its screen.
TEST(window_resolution_panel) {
    fresh();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_panel_test.txt";
    std::ofstream(file, std::ios::binary) << "scale=2\nresolution=auto\n";
    ds::FrontendOptions options;
    options.scale = 2;
    options.resolution = 0;
    options.layout = ds::Layout::Dual;
    options.settings_file = file;
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    CHECK_EQ(ds::gpu3d_hires_scale(), 2);  // Auto in a window of twice the size
    float x0 = 0, x1 = 0, y = 0;
    int resolution = -1;
    CHECK(!ds::frontend_slider(x0, x1, y, resolution));
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    CHECK(update());
    CHECK(ds::frontend_slider(x0, x1, y, resolution));
    CHECK_EQ(resolution, 0);
    push_key(SDL_SCANCODE_RIGHT, true);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // not the D-pad
    push_key(SDL_SCANCODE_RIGHT, false);
    push_key(SDL_SCANCODE_RIGHT, true);
    push_key(SDL_SCANCODE_RIGHT, false);
    push_key(SDL_SCANCODE_RIGHT, true);
    push_key(SDL_SCANCODE_RIGHT, false);
    CHECK(update());
    CHECK(ds::frontend_slider(x0, x1, y, resolution));
    CHECK_EQ(resolution, 3);
    CHECK_EQ(ds::gpu3d_hires_scale(), 3);
    CHECK(x0 > 0 && x1 > x0 && x1 < 512 && y > 0 && y < 384);
    // The mouse: pressed on the right end (8x), dragged to the third stop (2x), let go.
    push_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, x1, y);
    CHECK(update());
    CHECK(ds::frontend_slider(x0, x1, y, resolution));
    CHECK_EQ(resolution, 8);
    CHECK_EQ(ds::gpu3d_hires_scale(), 8);
    push_mouse(SDL_EVENT_MOUSE_MOTION, x0 + (x1 - x0) * 2 / 8 + 1, y + 1);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_UP, x0 + (x1 - x0) * 2 / 8 + 1, y + 1);
    CHECK(update());
    CHECK(ds::frontend_slider(x0, x1, y, resolution));
    CHECK_EQ(resolution, 2);
    CHECK(!ds::arm7_input.touching);
    push_key(SDL_SCANCODE_ESCAPE, true);
    push_key(SDL_SCANCODE_ESCAPE, false);
    CHECK(update());
    CHECK(!ds::frontend_slider(x0, x1, y, resolution));
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        CHECK(ss.str() == "scale=2\nresolution=2\n");
    }
    // Engine A's large picture goes into its screen (here the lower one), the other screen stays.
    ds::screens.top.fill(0xFFFB0000u);
    ds::screens.bottom.fill(0xFF0000FBu);
    ds::screens.frame = 20;
    ds::hires_screen.scale = 2;
    ds::hires_screen.top = false;
    ds::hires_screen.frame = 20;
    ds::hires_screen.pixels.assign(512 * 384, 0xFF00FB00u);
    ds::hires_screen.pixels[5 * 512 + 7] = 0xFFFFFFFFu;  // one pixel of the large picture
    CHECK(update());
    int w = 0, h = 0;
    const std::vector<uint32_t> px = ds::frontend_capture(w, h);
    CHECK_EQ(w, 512);
    CHECK_EQ(h, 768);
    if (w == 512 && h == 768) {
        CHECK_EQ(px[10 * 512 + 500], 0xFFFB0000u);         // upper screen: the DS picture
        CHECK_EQ(px[(384 + 100) * 512 + 300], 0xFF00FB00u);  // lower screen: the large one
        CHECK_EQ(px[(384 + 5) * 512 + 7], 0xFFFFFFFFu);      // at its own pixels
        CHECK_EQ(px[(384 + 5) * 512 + 8], 0xFF00FB00u);
    }
    ds::hires_screen.scale = 0;
    ds::frontend_close();
    CHECK_EQ(ds::gpu3d_hires_scale(), 1);
    std::filesystem::remove(file);
    ds::apply_input({});
}

// The single layout: the big 16:9 picture with the small one 1 cm from the bottom right corner. The
// scene decides which is big, Tab turns it round until the next scene; the mouse touches on whichever
// shows the touchscreen; the wide 3D picture fills the big one; the panel's rows change the layout.
TEST(window_single_layout) {
    recomp::Cpu cpu = fresh();
    ds::scene_reset();
    ds::set_touch_scenes("?00001234");  // scenes without a class table are named by their address
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_layout_test.txt";
    std::ofstream(file, std::ios::binary) << "scale=2\n";
    ds::FrontendOptions options;
    options.scale = 2;
    options.resolution = 1;
    options.settings_file = file;
    ds::screens.a_top = true;  // engine A (the 3D) on the upper screen, as in the courses
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    ds::FrontendView v;
    CHECK(ds::frontend_view(v));
    CHECK(v.layout == ds::Layout::Single);
    CHECK_EQ(v.big[2], 684.0f);  // 342 x 192 twice
    CHECK_EQ(v.big[3], 384.0f);
    const float cm = 96.0f / 2.54f * SDL_GetWindowDisplayScale(SDL_GetWindows(nullptr)[0]);
    const float sh = 384.0f * 0.3f, sw = sh * 4 / 3;
    CHECK(std::abs(v.small[3] - sh) < 0.01f && std::abs(v.small[2] - sw) < 0.01f);
    CHECK(std::abs(v.small[0] + v.small[2] + cm - 684) < 0.01f);  // 1 cm from the right edge
    CHECK(std::abs(v.small[1] + v.small[3] + cm - 384) < 0.01f);  // and from the bottom
    CHECK(!v.touch_big);
    CHECK(v.wide);
    CHECK(ds::gpu3d_wide());
    CHECK_EQ(v.touch[0], v.small[0]);

    // The upper screen big (4:3 in the middle while it has no wide picture), the lower one small.
    ds::screens.top.fill(0xFFFB0000u);
    ds::screens.bottom.fill(0xFF0000FBu);
    ds::screens.frame = 30;
    CHECK(update());
    int w = 0, h = 0;
    std::vector<uint32_t> px = ds::frontend_capture(w, h);
    CHECK_EQ(w, 684);
    CHECK_EQ(h, 384);
    const int sx = static_cast<int>(v.small[0] + v.small[2] / 2), sy = static_cast<int>(v.small[1] + v.small[3] / 2);
    if (w == 684 && h == 384) {
        CHECK_EQ(px[100 * 684 + 300], 0xFFFB0000u);
        CHECK_EQ(px[100 * 684 + 40], 0xFF000000u);  // beside the 4:3 picture
        CHECK_EQ(px[sy * 684 + sx], 0xFF0000FBu);
    }
    // A wide picture of engine A fills the big one, at its own pixels.
    ds::hires_screen.scale = 2;
    ds::hires_screen.width = ds::kWideWidth;
    ds::hires_screen.top = true;
    ds::hires_screen.frame = 31;
    ds::hires_screen.pixels.assign(static_cast<size_t>(684) * 384, 0xFF00FB00u);
    ds::hires_screen.pixels[7 * 684 + 5] = 0xFFFFFFFFu;
    ds::screens.frame = 31;
    CHECK(update());
    px = ds::frontend_capture(w, h);
    if (w == 684 && h == 384) {
        CHECK_EQ(px[7 * 684 + 5], 0xFFFFFFFFu);
        CHECK_EQ(px[7 * 684 + 6], 0xFF00FB00u);
        CHECK_EQ(px[100 * 684 + 40], 0xFF00FB00u);  // the 3D frame's side
        CHECK_EQ(px[sy * 684 + sx], 0xFF0000FBu);   // the small picture over it
    }

    // Touch: on the small picture, not on the big one.
    push_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, v.small[0] + v.small[2] * 128.5f / 256, v.small[1] + v.small[3] * 48.5f / 192);
    CHECK(update());
    CHECK(ds::arm7_input.touching);
    CHECK_EQ(ds::arm7_input.touch_x, 128);
    CHECK_EQ(ds::arm7_input.touch_y, 48);
    push_mouse(SDL_EVENT_MOUSE_MOTION, 0, 0);  // dragged off it: at its nearest edge
    CHECK(update());
    CHECK(ds::arm7_input.touching);
    CHECK_EQ(ds::arm7_input.touch_x, 0);
    CHECK_EQ(ds::arm7_input.touch_y, 0);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_UP, 0, 0);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, 300, 100);
    CHECK(update());
    CHECK(!ds::arm7_input.touching);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_UP, 300, 100);

    // Tab: the touchscreen big (4:3 in the middle), the upper screen small; no wide 3D then.
    push_key(SDL_SCANCODE_TAB, true);
    push_key(SDL_SCANCODE_TAB, false);
    ds::screens.frame = 32;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.touch_big);
    CHECK(!v.wide);
    CHECK(!ds::gpu3d_wide());
    CHECK_EQ(v.touch[0], 86.0f);
    CHECK_EQ(v.touch[2], 512.0f);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // Tab is no DS button
    px = ds::frontend_capture(w, h);
    if (w == 684 && h == 384) {
        CHECK_EQ(px[100 * 684 + 300], 0xFF0000FBu);
        CHECK_EQ(px[100 * 684 + 40], 0xFF000000u);
    }
    push_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, 86 + 200, 100);
    CHECK(update());
    CHECK(ds::arm7_input.touching);
    CHECK_EQ(ds::arm7_input.touch_x, 100);
    CHECK_EQ(ds::arm7_input.touch_y, 50);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_UP, 86 + 200, 100);
    CHECK(update());

    // A scene from the list: the touchscreen big; Tab turns it round, the next scene ends that.
    ds::scene_seen(cpu, 0x5678);
    ds::screens.frame = 33;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(!v.touch_big);
    ds::scene_seen(cpu, 0x1234);
    ds::screens.frame = 34;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.touch_big);
    push_key(SDL_SCANCODE_TAB, true);
    push_key(SDL_SCANCODE_TAB, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(!v.touch_big);
    ds::scene_seen(cpu, 0x5678);
    ds::scene_seen(cpu, 0x1234);
    ds::screens.frame = 35;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.touch_big);
    ds::scene_seen(cpu, 0x5678);
    ds::screens.frame = 36;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(!v.touch_big);
    CHECK(v.wide);

    // The panel: Down past the renderer to the layout (two screens and back), the aspect (4:3), the small
    // picture (35%).
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 0);
    push_key(SDL_SCANCODE_DOWN, true);
    push_key(SDL_SCANCODE_DOWN, false);
    push_key(SDL_SCANCODE_DOWN, true);
    push_key(SDL_SCANCODE_DOWN, false);
    push_key(SDL_SCANCODE_RIGHT, true);
    push_key(SDL_SCANCODE_RIGHT, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 2);
    CHECK(v.layout == ds::Layout::Dual);
    CHECK(!v.wide);
    CHECK_EQ(v.big[2], 256.0f);  // 684x384 holds both screens at 1x
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // the panel took the arrow keys
    push_key(SDL_SCANCODE_LEFT, true);
    push_key(SDL_SCANCODE_LEFT, false);
    push_key(SDL_SCANCODE_DOWN, true);
    push_key(SDL_SCANCODE_DOWN, false);
    push_key(SDL_SCANCODE_RIGHT, true);
    push_key(SDL_SCANCODE_RIGHT, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.layout == ds::Layout::Single);
    CHECK_EQ(v.row, 3);
    CHECK_EQ(v.big[0], 86.0f);  // 4:3: 512x384 in the middle
    CHECK_EQ(v.big[2], 512.0f);
    CHECK(!v.wide);
    // The small picture's slider with the mouse: its right end, 50%.
    const float* map_row = v.rows[4];
    CHECK(map_row[2] > 0);
    push_key(SDL_SCANCODE_DOWN, true);
    push_key(SDL_SCANCODE_DOWN, false);
    push_key(SDL_SCANCODE_RIGHT, true);
    push_key(SDL_SCANCODE_RIGHT, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 4);
    CHECK_EQ(v.map_size, 35);
    CHECK(std::abs(v.small[3] - 384.0f * 0.35f) < 0.01f);
    push_key(SDL_SCANCODE_ESCAPE, true);
    push_key(SDL_SCANCODE_ESCAPE, false);
    CHECK(update());
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();
        CHECK(text.find("\naspect=4:3\n") != std::string::npos);
        CHECK(text.find("\nmap_size=35\n") != std::string::npos);
        CHECK(text.find("\nlayout=single\n") != std::string::npos);
        CHECK(text.find("resolution=") == std::string::npos);  // not changed
    }
    ds::hires_screen.scale = 0;
    ds::frontend_close();
    CHECK(!ds::gpu3d_wide());
    ds::set_touch_scenes("");
    ds::scene_reset();
    std::filesystem::remove(file);
    ds::apply_input({});
}

// A gamepad as on a ROG Ally (SDL's virtual one): its buttons by place (ds) or by letters (xbox), the stick in
// eight directions and running all the way out, the sticks' buttons for the panel and the swap, the panel
// worked with the gamepad alone, the settings saved.
namespace {

// The events SDL sends for a gamepad (the SDL3 used for the tests has no virtual joysticks): it comes in, its
// buttons, its left stick.
struct VirtualPad {
    static constexpr SDL_JoystickID kId = 4711;
    SDL_JoystickID id = kId;
    bool ok = true;
    VirtualPad() {
        SDL_Event e{};
        e.type = SDL_EVENT_GAMEPAD_ADDED;
        e.gdevice.which = kId;
        SDL_PushEvent(&e);
    }
    ~VirtualPad() {
        SDL_Event e{};
        e.type = SDL_EVENT_GAMEPAD_REMOVED;
        e.gdevice.which = kId;
        SDL_PushEvent(&e);
        ds::frontend_update();
    }
    void button(SDL_GamepadButton b, bool down) {
        SDL_Event e{};
        e.type = down ? SDL_EVENT_GAMEPAD_BUTTON_DOWN : SDL_EVENT_GAMEPAD_BUTTON_UP;
        e.gbutton.which = kId;
        e.gbutton.button = static_cast<Uint8>(b);
        e.gbutton.down = down;
        SDL_PushEvent(&e);
    }
    void press(SDL_GamepadButton b) {  // down, a frame, up
        button(b, true);
        update();
        button(b, false);
        update();
    }
    void axis(SDL_GamepadAxis a, int value) {
        SDL_Event e{};
        e.type = SDL_EVENT_GAMEPAD_AXIS_MOTION;
        e.gaxis.which = kId;
        e.gaxis.axis = static_cast<Uint8>(a);
        e.gaxis.value = static_cast<Sint16>(value);
        SDL_PushEvent(&e);
    }
    void stick(int x, int y) {
        axis(SDL_GAMEPAD_AXIS_LEFTX, x);
        axis(SDL_GAMEPAD_AXIS_LEFTY, y);
    }
};

// What the DS sees: its pressed buttons (KEYINPUT active low, X and Y from the ARM7).
bool ds_held(int button) {
    if (button == ds::kButtonX) return ds::arm7_input.button_x;
    if (button == ds::kButtonY) return ds::arm7_input.button_y;
    return !(ds::keypad.keyinput & (1u << button));
}

}  // namespace

namespace {
void gx3(recomp::Cpu& cpu, uint8_t cmd, std::initializer_list<uint32_t> params = {}) {
    const uint32_t port = 0x04000400 + cmd * 4u;
    if (params.size() == 0) write32(cpu, port, 0);
    for (uint32_t p : params) write32(cpu, port, p);
}

// The upper screen: a blue backdrop and a red 3D square in its middle (128x96 pixels).
void red_square(recomp::Cpu& cpu) {
    write32(cpu, 0x04000304, 0x820F);
    write32(cpu, 0x04000060, 0);
    write32(cpu, 0x04000350, 0);
    write16(cpu, 0x04000354, 0x7FFF);
    write16(cpu, 0x05000000, 0x7C00);
    write32(cpu, 0x04000000, 0x00010108);
    gx3(cpu, 0x10, {0});
    gx3(cpu, 0x15);
    gx3(cpu, 0x10, {2});
    gx3(cpu, 0x15);
    gx3(cpu, 0x60, {0xBFFF0000});
    auto v = [](int32_t x, int32_t y) { return (static_cast<uint32_t>(x) & 0xFFFF) | (static_cast<uint32_t>(y) << 16); };
    gx3(cpu, 0x29, {(31u << 16) | 0xC0});
    gx3(cpu, 0x40, {1});
    gx3(cpu, 0x20, {31});
    gx3(cpu, 0x23, {v(-0x800, -0x800), 0});
    gx3(cpu, 0x23, {v(0x800, -0x800), 0});
    gx3(cpu, 0x23, {v(0x800, 0x800), 0});
    gx3(cpu, 0x23, {v(-0x800, 0x800), 0});
    gx3(cpu, 0x41);
    gx3(cpu, 0x50, {0});
}
}  // namespace

// The large 3D frames on the graphics card when SDL has OpenGL (SDL's offscreen driver on EGL), else by
// the processor: the same picture either way; the setting in the panel; the window closed and opened
// again sets the graphics card up anew.
TEST(window_graphics_card) {
    recomp::Cpu cpu = fresh();
    const auto file = std::filesystem::temp_directory_path() / "sm64ds_gpu_settings.txt";
    std::filesystem::remove(file);
    ds::FrontendOptions options;
    options.scale = 1;
    options.layout = ds::Layout::Dual;
    options.resolution = 2;
    options.volume = 0;
    options.settings_file = file;
    for (int round = 0; round < 2; ++round) {
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");  // SDL_Quit forgot it
        if (!ds::frontend_open(options)) {
            CHECK(false);
            return;
        }
        ds::FrontendView v;
        CHECK(ds::frontend_view(v));
        CHECK(v.gpu);
        std::printf("    graphics card usable: %s\n", v.gpu_usable ? "yes" : "no");
        CHECK(update());  // the resolution: 2x
        const ds::HiresStats before = ds::gpu3d_hires_stats();
        for (int i = 0; i < 4; ++i) {
            red_square(cpu);
            ds::advance(cpu, ds::kFrameCycles);
            CHECK(update());
        }
        const ds::HiresStats st = ds::gpu3d_hires_stats();
        CHECK(st.frames > before.frames);
        if (v.gpu_usable) CHECK(st.gpu_frames > before.gpu_frames);
        else CHECK_EQ(st.gpu_frames, before.gpu_frames);
        CHECK_EQ(ds::hires_screen.scale, 2);
        if (ds::hires_screen.pixels.size() == static_cast<size_t>(512 * 384)) {
            const auto at = [](int x, int y) { return ds::hires_screen.pixels[static_cast<size_t>(y) * 512 + x]; };
            CHECK_EQ(at(256, 192), 0xFFFB0000u);  // the 3D square
            CHECK_EQ(at(128, 96), 0xFFFB0000u);   // its corner
            CHECK_EQ(at(127, 96), 0xFF0000FBu);   // the backdrop next to it
            CHECK_EQ(at(0, 0), 0xFF0000FBu);
        }
        if (round == 0) {
            // The panel: the second row; right is the processor (only where the graphics card can be used).
            push_key(SDL_SCANCODE_F10, true);
            push_key(SDL_SCANCODE_F10, false);
            push_key(SDL_SCANCODE_DOWN, true);
            push_key(SDL_SCANCODE_DOWN, false);
            push_key(SDL_SCANCODE_RIGHT, true);
            push_key(SDL_SCANCODE_RIGHT, false);
            CHECK(update());
            CHECK(ds::frontend_view(v));
            CHECK_EQ(v.row, 1);
            CHECK(v.gpu == !v.gpu_usable);
            push_key(SDL_SCANCODE_F10, true);
            push_key(SDL_SCANCODE_F10, false);
            CHECK(update());
            const ds::HiresStats st2 = ds::gpu3d_hires_stats();
            for (int i = 0; i < 3; ++i) {
                red_square(cpu);
                ds::advance(cpu, ds::kFrameCycles);
                CHECK(update());
            }
            const ds::HiresStats st3 = ds::gpu3d_hires_stats();
            CHECK(st3.frames > st2.frames);
            CHECK_EQ(st3.gpu_frames, st2.gpu_frames);  // the processor draws now
            std::ifstream in(file, std::ios::binary);
            std::stringstream ss;
            ss << in.rdbuf();
            CHECK_EQ(ss.str().find("\nrenderer=cpu\n") != std::string::npos, v.gpu_usable);
        }
        ds::frontend_close();
        options.gpu = true;  // the second time: the graphics card again
    }
    std::filesystem::remove(file);
    ds::apply_input({});
}

TEST(window_gamepad) {
    fresh();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_pad_test.txt";
    std::ofstream(file, std::ios::binary) << "scale=1\n";
    ds::FrontendOptions options;
    options.scale = 1;
    options.settings_file = file;
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    ds::FrontendView v;
    {
    VirtualPad pad;
    CHECK(update());  // the gamepad comes in

    // ds: by place. Bottom is B, right is A, top is X, left is Y.
    pad.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    pad.button(SDL_GAMEPAD_BUTTON_NORTH, true);
    CHECK(update());
    CHECK(ds_held(ds::kButtonB));
    CHECK(!ds_held(ds::kButtonA));
    CHECK(ds_held(ds::kButtonX));
    CHECK(!ds_held(ds::kButtonY));
    pad.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    pad.button(SDL_GAMEPAD_BUTTON_NORTH, false);
    pad.button(SDL_GAMEPAD_BUTTON_EAST, true);
    pad.button(SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK(update());
    CHECK(ds_held(ds::kButtonA));
    CHECK(ds_held(ds::kButtonY));
    pad.button(SDL_GAMEPAD_BUTTON_EAST, false);
    pad.button(SDL_GAMEPAD_BUTTON_WEST, false);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);

    // The stick: half way right is Right alone (walking), all the way also Y (running); up-right both
    // directions; a little nothing.
    pad.stick(16000, 0);
    CHECK(update());
    CHECK(ds_held(ds::kRight));
    CHECK(!ds_held(ds::kButtonY));
    // The stick itself goes to the analog hooks, with the D-pad direction only it holds.
    CHECK(std::fabs(ds::stick().x - 16000.0f / 32767) < 1e-4f);
    CHECK(ds::stick().y == 0);
    CHECK_EQ(ds::stick().dpad_keys, 0x0010u);
    pad.stick(32767, 0);
    CHECK(update());
    CHECK(ds_held(ds::kRight));
    CHECK(ds_held(ds::kButtonY));
    pad.stick(23170, -23170);
    CHECK(update());
    CHECK(ds_held(ds::kRight));
    CHECK(ds_held(ds::kUp));
    CHECK(!ds_held(ds::kLeft) && !ds_held(ds::kDown));
    pad.stick(32767, -9000);  // 15 degrees up: still right only
    CHECK(update());
    CHECK(ds_held(ds::kRight));
    CHECK(!ds_held(ds::kUp));
    pad.stick(6000, 4000);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);
    CHECK(!ds_held(ds::kButtonY));
    // In a menu or minigame (here: every scene) the stick does not run.
    ds::set_touch_scenes("*");
    pad.stick(-32767, 0);
    CHECK(update());
    CHECK(ds_held(ds::kLeft));
    CHECK(!ds_held(ds::kButtonY));
    ds::set_touch_scenes("");
    pad.stick(0, 0);
    CHECK(update());

    // The right stick goes to the camera hooks: its x, right positive, and its y, up positive (SDL's is
    // down positive).
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTX, -20000);
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTY, 30000);  // pulled down
    CHECK(update());
    CHECK(std::fabs(ds::camera_stick() + 20000.0f / 32767) < 1e-4f);
    CHECK(std::fabs(ds::camera_stick_y() + 30000.0f / 32767) < 1e-4f);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // no buttons from it
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTX, 0);
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTY, -25000);  // pushed up
    CHECK(update());
    CHECK(ds::camera_stick() == 0);
    CHECK(std::fabs(ds::camera_stick_y() - 25000.0f / 32767) < 1e-4f);
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTY, 0);
    CHECK(update());
    CHECK(ds::camera_stick_y() == 0);

    // The left stick's button opens the panel; the D-pad there chooses, the game gets nothing.
    pad.press(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    CHECK(ds::frontend_view(v));
    CHECK(v.panel);
    for (int i = 0; i < 6; ++i) pad.press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);  // to the gamepad's row
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 6);
    pad.button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // not to the game
    pad.button(SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.pad == ds::PadLayout::Xbox);
    // The stick down a row (the stick), right: eight directions; down again (running), right: off.
    for (int i = 0; i < 2; ++i) {
        pad.stick(0, 30000);
        CHECK(update());
        pad.stick(0, 0);
        CHECK(update());
        pad.stick(30000, 0);
        CHECK(update());
        pad.stick(0, 0);
        CHECK(update());
    }
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 8);
    CHECK(!v.analog);
    CHECK(!ds::analog_enabled());
    CHECK(!v.stick_run);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);
    // Down once more: the camera; right: the other way round. The right stick does not turn it meanwhile.
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTX, 30000);
    pad.press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    pad.press(SDL_GAMEPAD_BUTTON_DPAD_RIGHT);
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 9);
    CHECK(v.camera_invert);
    CHECK(ds::camera_invert());
    CHECK(ds::camera_stick() == 0);  // the panel has the gamepad
    pad.axis(SDL_GAMEPAD_AXIS_RIGHTX, 0);
    // B (right, either way) closes; the settings are saved.
    pad.press(SDL_GAMEPAD_BUTTON_EAST);
    CHECK(ds::frontend_view(v));
    CHECK(!v.panel);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // the B that closed it did not reach the game
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();
        CHECK(text.find("\npad=xbox\n") != std::string::npos);
        CHECK(text.find("\nstick_run=0\n") != std::string::npos);
        CHECK(text.find("\nanalog=0\n") != std::string::npos);
        CHECK(text.find("\ncamera_invert=1\n") != std::string::npos);
        CHECK(text.find("# (by their letters") != std::string::npos);
    }

    // xbox: by the letters. Bottom is A, right is B, left is X, top is Y.
    pad.button(SDL_GAMEPAD_BUTTON_SOUTH, true);
    pad.button(SDL_GAMEPAD_BUTTON_WEST, true);
    CHECK(update());
    CHECK(ds_held(ds::kButtonA));
    CHECK(!ds_held(ds::kButtonB));
    CHECK(ds_held(ds::kButtonX));
    CHECK(!ds_held(ds::kButtonY));
    pad.button(SDL_GAMEPAD_BUTTON_SOUTH, false);
    pad.button(SDL_GAMEPAD_BUTTON_WEST, false);
    pad.button(SDL_GAMEPAD_BUTTON_EAST, true);
    pad.button(SDL_GAMEPAD_BUTTON_NORTH, true);
    CHECK(update());
    CHECK(ds_held(ds::kButtonB));
    CHECK(ds_held(ds::kButtonY));
    pad.button(SDL_GAMEPAD_BUTTON_EAST, false);
    pad.button(SDL_GAMEPAD_BUTTON_NORTH, false);
    // Running with the stick is off now.
    pad.stick(32767, 0);
    CHECK(update());
    CHECK(ds_held(ds::kRight));
    CHECK(!ds_held(ds::kButtonY));
    pad.stick(0, 0);
    CHECK(update());

    // Fullscreen from the panel, with the gamepad: it opens on the row chosen last (the camera), four up is
    // fullscreen; left is "an".
    pad.press(SDL_GAMEPAD_BUTTON_LEFT_STICK);
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 9);
    for (int i = 0; i < 4; ++i) pad.press(SDL_GAMEPAD_BUTTON_DPAD_UP);
    pad.press(SDL_GAMEPAD_BUTTON_DPAD_LEFT);
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 5);
    CHECK(v.fullscreen);
    pad.press(SDL_GAMEPAD_BUTTON_LEFT_STICK);  // closes too
    CHECK(ds::frontend_view(v));
    CHECK(!v.panel);
    // The right stick's button swaps the pictures.
    CHECK(!v.touch_big);
    pad.press(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    CHECK(ds::frontend_view(v));
    CHECK(v.touch_big);
    pad.press(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
    }
    ds::frontend_close();
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        CHECK(ss.str().find("\nfullscreen=1\n") != std::string::npos);
    }
    std::filesystem::remove(file);
    ds::apply_input({});    ds::set_camera_invert(false);
}

// The top view in the small picture: V switches it, the touchscreen stays until the game's camera was
// seen, then the top view's picture shows there and the mouse touches nothing on it; the panel's three
// rows (what the small picture shows, how far, its up), R3 held (briefly it swaps as before); the
// settings saved.
TEST(window_top_view) {
    recomp::Cpu cpu = fresh();
    ds::scene_reset();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_top_view_test.txt";
    std::ofstream(file, std::ios::binary) << "scale=2\n";
    ds::FrontendOptions options;
    options.scale = 2;
    options.resolution = 1;
    options.settings_file = file;
    ds::screens.a_top = true;
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    ds::FrontendView v;
    CHECK(ds::frontend_view(v));
    CHECK(!v.top_view && !v.top_shown);
    CHECK(!ds::gpu3d_top_view());
    CHECK_EQ(v.top_zoom, 1);
    CHECK(v.top_turn);
    push_key(SDL_SCANCODE_V, true);
    push_key(SDL_SCANCODE_V, false);
    ds::screens.bottom.fill(0xFF0000FBu);
    ds::screens.frame = 40;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.top_view);
    CHECK(ds::gpu3d_top_view());
    CHECK(!v.top_shown);  // the game's camera not seen yet: the touchscreen
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // V is no DS button
    const int sx = static_cast<int>(v.small[0] + v.small[2] / 2), sy = static_cast<int>(v.small[1] + v.small[3] / 2);
    int w = 0, h = 0;
    std::vector<uint32_t> px = ds::frontend_capture(w, h);
    if (w == 684 && h == 384) CHECK_EQ(px[sy * 684 + sx], 0xFF0000FBu);

    // The game's camera (Camera::Render, then its view matrix installed) and the top view's picture.
    constexpr uint32_t kCam = 0x02200000;
    const int32_t view[12] = {0x1000, 0, 0, 0, 0x1000, 0, 0, 0, 0x1000, 0, 0, 0};
    for (uint32_t i = 0; i < 12; ++i) recomp::write32(cpu, kCam + 0x50 + 4 * i, static_cast<uint32_t>(view[i]));
    recomp::write32(cpu, kCam + 0x80 + 8, static_cast<uint32_t>(-0x100000));  // looking down -Z
    cpu.r[0] = kCam;
    hle_top_camera(cpu);
    cpu.r[0] = kCam + 0x50;
    hle_top_view_matrix(cpu);
    CHECK(ds::top_view_ready());
    ds::top_screen.pixels.assign(256 * 192, 0xFF00FB00u);
    ds::top_screen.scale = 1;  // the small picture is 115 pixels high: 1x
    ds::screens.frame = ds::top_screen.frame = 41;
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.top_shown);
    px = ds::frontend_capture(w, h);
    if (w == 684 && h == 384) CHECK_EQ(px[sy * 684 + sx], 0xFF00FB00u);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_DOWN, static_cast<float>(sx), static_cast<float>(sy));
    CHECK(update());
    CHECK(!ds::arm7_input.touching);
    push_mouse(SDL_EVENT_MOUSE_BUTTON_UP, static_cast<float>(sx), static_cast<float>(sy));
    CHECK(update());

    // The panel: three up from the first row (past the two languages) is the top view's up (fixed), then
    // its reach (far), then the small picture (the touchscreen again).
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.panel);
    CHECK(v.rows[14][1] + v.rows[14][3] < v.big[1] + v.big[3]);  // the last row in the picture
    for (SDL_Scancode k : {SDL_SCANCODE_UP, SDL_SCANCODE_UP, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT,
                           SDL_SCANCODE_RIGHT}) {
        push_key(k, true);
        push_key(k, false);
    }
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 11);
    CHECK(!v.top_turn);
    CHECK_EQ(v.top_zoom, 2);
    push_key(SDL_SCANCODE_UP, true);
    push_key(SDL_SCANCODE_UP, false);
    push_key(SDL_SCANCODE_LEFT, true);
    push_key(SDL_SCANCODE_LEFT, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 10);
    CHECK(!v.top_view && !v.top_shown);
    CHECK(!ds::gpu3d_top_view());
    push_key(SDL_SCANCODE_ESCAPE, true);
    push_key(SDL_SCANCODE_ESCAPE, false);
    CHECK(update());
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();
        CHECK(text.find("\ntop_view=0\n") != std::string::npos);
        CHECK(text.find("\ntop_zoom=far\n") != std::string::npos);
        CHECK(text.find("\ntop_turn=0\n") != std::string::npos);
    }

    // The gamepad: R3 held switches it on, briefly it swaps the pictures (the top view waits meanwhile).
    {
        VirtualPad pad;
        CHECK(update());
        pad.button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, true);
        CHECK(update());
        std::this_thread::sleep_for(std::chrono::milliseconds(550));
        CHECK(update());
        CHECK(ds::frontend_view(v));
        CHECK(v.top_view);
        pad.button(SDL_GAMEPAD_BUTTON_RIGHT_STICK, false);
        CHECK(update());
        CHECK(ds::frontend_view(v));
        CHECK(!v.touch_big);  // held: no swap
        CHECK(ds::gpu3d_top_view());
        pad.press(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
        CHECK(ds::frontend_view(v));
        CHECK(v.touch_big);
        CHECK(!v.top_shown);
        CHECK(!ds::gpu3d_top_view());
        pad.press(SDL_GAMEPAD_BUTTON_RIGHT_STICK);
        CHECK(ds::frontend_view(v));
        CHECK(!v.touch_big);
        CHECK(ds::gpu3d_top_view());
    }
    ds::frontend_close();
    CHECK(!ds::gpu3d_top_view());
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        CHECK(ss.str().find("\ntop_view=1\n") != std::string::npos);
    }
    std::filesystem::remove(file);
    ds::top_screen.scale = 0;
    ds::apply_input({});
    ds::scene_reset();
}

// The two languages in the panel: the program's at once (and saved), the game's once the panel closes,
// and then the window stays for the game started again.
TEST(window_languages) {
    [[maybe_unused]] recomp::Cpu cpu = fresh();
    ds::scene_reset();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_languages_test.txt";
    std::ofstream(file, std::ios::binary) << "scale=2\n";
    ds::FrontendOptions options;
    options.scale = 2;
    options.resolution = 1;
    options.settings_file = file;
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    ds::FrontendView v;
    CHECK(ds::frontend_view(v));
    CHECK(v.ui_lang == ds::UiLang::En);  // the defaults: English, the game in English
    CHECK_EQ(v.game_language, 1);
    CHECK(!v.restart_pending);
    CHECK(std::string(ds::tr("Settings", "Einstellungen")) == std::string("Settings"));
    int language = 0;
    CHECK(!ds::frontend_restart_requested(language));

    // The last row (up from the first): the game's language, German two to the right. Not while the panel is open.
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    for (SDL_Scancode k : {SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT, SDL_SCANCODE_RIGHT}) {
        push_key(k, true);
        push_key(k, false);
    }
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.panel);
    CHECK_EQ(v.row, 14);
    CHECK_EQ(v.game_language, 3);
    CHECK(v.restart_pending);
    CHECK(!ds::frontend_restart_requested(language));
    CHECK(v.rows[14][1] + v.rows[14][3] < v.big[1] + v.big[3]);
    // Back to English and on to Italian: still another one.
    for (SDL_Scancode k : {SDL_SCANCODE_LEFT, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_RIGHT}) {
        push_key(k, true);
        push_key(k, false);
    }
    // The row above: the program's language, German at once.
    for (SDL_Scancode k : {SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT}) {
        push_key(k, true);
        push_key(k, false);
    }
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.row, 13);
    CHECK(v.ui_lang == ds::UiLang::De);
    CHECK_EQ(v.game_language, 4);
    CHECK(std::string(ds::tr("Settings", "Einstellungen")) == std::string("Einstellungen"));
    push_key(SDL_SCANCODE_ESCAPE, true);
    push_key(SDL_SCANCODE_ESCAPE, false);
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(!v.panel);
    CHECK(ds::frontend_restart_requested(language));
    CHECK_EQ(language, 4);
    CHECK(!ds::frontend_restart_requested(language));  // once
    {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        const std::string text = ss.str();
        CHECK(text.find("\nlanguage=de\n") != std::string::npos);
        CHECK(text.find("\ngame_language=it\n") != std::string::npos);
        CHECK(text.find("# Sprache des Programms") != std::string::npos);  // the comments in the language chosen
    }

    // The game started again: frontend_open keeps the window as it is, now with Italian running.
    options.game_language = 4;
    options.ui_lang = ds::UiLang::En;  // what the window chose stays
    CHECK(ds::frontend_open(options));
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK_EQ(v.game_language, 4);
    CHECK(!v.restart_pending);
    CHECK(v.ui_lang == ds::UiLang::De);
    CHECK(!ds::frontend_restart_requested(language));
    // The same language chosen again before closing: no restart.
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    for (SDL_Scancode k : {SDL_SCANCODE_UP, SDL_SCANCODE_LEFT, SDL_SCANCODE_RIGHT, SDL_SCANCODE_ESCAPE}) {
        push_key(k, true);
        push_key(k, false);
    }
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(!v.panel);
    CHECK(!ds::frontend_restart_requested(language));
    ds::frontend_close();
    std::filesystem::remove(file);
    ds::set_ui_lang(ds::UiLang::En);
    ds::apply_input({});
    ds::scene_reset();
}

// F10 into config.json: the values that change in place, the others after the last one; the player's
// comments, layout and paths with single backslashes stay. A file with an error stays as it is, with a
// notice in the window, as one at the start (config.json could not be read).
TEST(window_saves_into_config_json) {
    ds::scene_reset();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_window_config.json";
    const std::string mine = "{\n  // mine\n  \"rom\": \"C:\\Spiele\\Mario.nds\",\n  \"volume\": 80,\n  \"top_zoom\": \"nah\"\n}\n";
    std::ofstream(file, std::ios::binary) << mine;
    ds::FrontendOptions options;
    options.scale = 2;
    options.resolution = 1;
    options.settings_file = file;
    options.start_notice = "config.json: test";
    options.top_view = true;  // its rows only change with it on
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    ds::FrontendView v;
    CHECK(ds::frontend_view(v));
    CHECK(v.notice == "config.json: test");
    // Up from the first row: the program's language (German), the top view's up (fixed), its reach (far).
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    for (SDL_Scancode k : {SDL_SCANCODE_UP, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT, SDL_SCANCODE_UP, SDL_SCANCODE_RIGHT, SDL_SCANCODE_UP,
                           SDL_SCANCODE_RIGHT, SDL_SCANCODE_ESCAPE}) {
        push_key(k, true);
        push_key(k, false);
    }
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(!v.panel);
    CHECK(v.ui_lang == ds::UiLang::De);
    auto read = [&] {
        std::ifstream in(file, std::ios::binary);
        std::stringstream ss;
        ss << in.rdbuf();
        return ss.str();
    };
    std::string text = read();
    CHECK(text.find("  // mine\n  \"rom\": \"C:\\Spiele\\Mario.nds\",\n  \"volume\": 80,\n  \"top_zoom\": \"far\",\n") != std::string::npos);
    std::vector<ds::ConfigValue> values;
    ds::ConfigError error;
    CHECK(ds::parse_config(text, values, error));
    std::map<std::string, std::string> got;
    for (const ds::ConfigValue& m : values) got[m.key] = m.text;
    CHECK(got["rom"] == "C:\\Spiele\\Mario.nds");
    CHECK(got["language"] == "de");
    CHECK(got["top_turn"] == "0");
    CHECK(got["top_zoom"] == "far");
    CHECK(got["volume"] == "80");
    CHECK(text.find("\"top_turn\": false") != std::string::npos);  // as JSON's true/false

    // Broken by hand (the comma after 80 is missing): nothing is written, the window says so. The panel
    // opens on the row it closed on (the reach): two down is the program's language, English again.
    const std::string broken = "{\n  \"volume\": 80\n  \"pad\": \"ds\"\n}\n";
    std::ofstream(file, std::ios::binary) << broken;
    push_key(SDL_SCANCODE_F10, true);
    push_key(SDL_SCANCODE_F10, false);
    for (SDL_Scancode k : {SDL_SCANCODE_DOWN, SDL_SCANCODE_DOWN, SDL_SCANCODE_LEFT, SDL_SCANCODE_ESCAPE}) {
        push_key(k, true);
        push_key(k, false);
    }
    CHECK(update());
    CHECK(ds::frontend_view(v));
    CHECK(v.ui_lang == ds::UiLang::En);
    CHECK(read() == broken);
    CHECK(v.notice.find("config.json has an error in line 3") != std::string::npos);
    ds::frontend_close();
    std::filesystem::remove(file);
    ds::set_ui_lang(ds::UiLang::En);
    ds::apply_input({});
    ds::scene_reset();
}

#endif

// Auto on a slow device: lowered while the scale holds the game up, tried higher after a calm while,
// with longer waits when a try fails soon; slow seconds the scale did not cause change nothing.
#ifdef RECOMP_HAVE_SDL3
// The figure's challenge (challenge.hpp): its text box over the big picture; A (D) and B (S) answer it, pressed
// after both were up once; the game sees no input meanwhile, nor the answer's press, nor any during the level
// change.
TEST(window_challenge_box) {
    [[maybe_unused]] recomp::Cpu cpu = fresh();
    ds::scene_reset();
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    const std::filesystem::path file = std::filesystem::temp_directory_path() / "sm64ds_challenge_window.txt";
    std::ofstream(file, std::ios::binary) << "scale=2\n";
    const std::filesystem::path stars = std::filesystem::temp_directory_path() / "sm64ds_challenge_window_stars.txt";
    std::filesystem::remove(stars);
    ds::FrontendOptions options;
    options.scale = 2;
    options.resolution = 1;
    options.settings_file = file;
    ds::screens.a_top = true;
    if (!ds::frontend_open(options)) {
        CHECK(false);
        return;
    }
    ds::screens.top.fill(0xFF808080u);
    ds::screens.bottom.fill(0xFF808080u);
    ++ds::screens.frame;
    CHECK(update());
    auto greenish = [] {
        int w = 0, h = 0;
        int n = 0;
        for (uint32_t p : ds::frontend_capture(w, h)) {
            const int r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF;
            n += g > r + 12;
        }
        return n;
    };
    CHECK_EQ(greenish(), 0);
    ds::Challenge& ch = ds::challenge();
    ch.open(stars);
    const std::array<int32_t, 3> pos{};

    // The box opens while A is still held (the press that ended the game's own message): no answer yet.
    push_key(SDL_SCANCODE_D, true);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0001u);
    ch.talk_ended(ds::Challenge::kMainHall, pos, 0);
    CHECK(update());
    CHECK(ch.box().open);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // the game sees nothing
    CHECK(greenish() > 1000);              // the box
    push_key(SDL_SCANCODE_W, true);           // X: hidden as well
    CHECK(update());
    CHECK(!ds::arm7_input.button_x);
    push_key(SDL_SCANCODE_W, false);
    push_key(SDL_SCANCODE_D, false);
    CHECK(update());
    CHECK(ch.box().open);
    // B: no.
    push_key(SDL_SCANCODE_S, true);
    CHECK(update());
    CHECK(!ch.box().open);
    CHECK(ch.pending() == ds::ChallengeAction::None);
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);  // the answer's press is no B for the game
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);
    push_key(SDL_SCANCODE_S, false);
    CHECK(update());
    CHECK_EQ(greenish(), 0);
    push_key(SDL_SCANCODE_S, true);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0002u);  // B again: the game's
    push_key(SDL_SCANCODE_S, false);
    CHECK(update());

    // A: yes; during the level change no input, then the notice once the course is there.
    ch.talk_ended(ds::Challenge::kMainHall, pos, 0);
    CHECK(update());
    push_key(SDL_SCANCODE_D, true);
    CHECK(update());
    CHECK(ch.pending() == ds::ChallengeAction::StartLevel);
    ch.level_started(true);
    push_key(SDL_SCANCODE_D, false);
    push_key(SDL_SCANCODE_LEFT, true);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu);
    ch.frame(ds::Challenge::kBobomb);
    CHECK(update());
    CHECK_EQ(ds::keypad.keyinput, 0x03FFu & ~0x0020u);
    push_key(SDL_SCANCODE_LEFT, false);
    CHECK(update());
    ch.close();
    ds::frontend_close();
    ds::apply_input({});
    std::filesystem::remove(file);
    std::filesystem::remove(stars);
}
#endif

TEST(auto_scale_follows_the_device) {
    ds::AutoScale a;
    ds::AutoScaleSample s;
    s.wanted = 5;
    s.scale = 5;
    s.fps = 60;
    s.draw_ms = 9;
    s.compose_ms = 2;
    s.fps = 20;
    s.wait_ms = 30;
    for (int i = 0; i < 3; ++i) CHECK_EQ(a.step(s), 0);  // the first seconds count for nothing
    s.fps = 60;
    s.wait_ms = 0;
    for (int i = 0; i < 30; ++i) CHECK_EQ(a.step(s), 0);  // at full speed: stays
    CHECK_EQ(a.limit, 8);
    // Slow, but not from the scale (the game's code): stays.
    s.fps = 40;
    s.wait_ms = 0.5;
    s.compose_ms = 1;
    CHECK_EQ(a.step(s), 0);
    // Slow and waiting for the large frames: one step down each second it lasts.
    s.wait_ms = 6;
    CHECK_EQ(a.step(s), -1);
    CHECK_EQ(a.limit, 4);
    s.scale = 4;
    CHECK_EQ(a.step(s), -1);
    CHECK_EQ(a.limit, 3);
    // At full speed again: after 10 calm seconds one step up, if the next scale is expected to fit.
    s.scale = 3;
    s.fps = 60;
    s.wait_ms = 0;
    s.draw_ms = 5;  // 5 * 16/9 = 8.9 ms at 4x
    s.compose_ms = 1;
    for (int i = 0; i < 9; ++i) CHECK_EQ(a.step(s), 0);
    CHECK_EQ(a.step(s), 1);
    CHECK_EQ(a.limit, 4);
    // Slow again soon after: down, and the next try waits three times as long.
    s.scale = 4;
    s.fps = 45;
    s.wait_ms = 5;
    CHECK_EQ(a.step(s), -1);
    CHECK_EQ(a.limit, 3);
    CHECK_EQ(a.wait, 30);
    s.scale = 3;
    s.fps = 60;
    s.wait_ms = 0;
    for (int i = 0; i < 29; ++i) CHECK_EQ(a.step(s), 0);
    CHECK_EQ(a.step(s), 1);
    // A next scale not expected to fit is not tried.
    s.scale = 4;
    s.draw_ms = 8;  // 8 * 25/16 = 12.5 ms at 5x
    for (int i = 0; i < 400; ++i) CHECK_EQ(a.step(s), 0);
    CHECK_EQ(a.limit, 4);
    // Nothing above what the window asks for; at 1x nothing lower.
    s.draw_ms = 1;
    s.compose_ms = 0.2;
    s.wanted = 4;
    for (int i = 0; i < 400; ++i) CHECK_EQ(a.step(s), 0);
    a.reset();
    a.seconds = ds::AutoScale::kWarmUp;
    s.scale = 1;
    s.fps = 30;
    s.wait_ms = 10;
    CHECK_EQ(a.step(s), 0);
    CHECK_EQ(a.limit, 8);
}
