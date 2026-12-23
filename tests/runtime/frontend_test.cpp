// Input into the DS (KEYINPUT, the ARM7's X/Y and touch screen) and, in a build with SDL3, the window:
// opened on SDL's offscreen video driver, fed events as a user would make them, its picture read back.

#include <chrono>
#include <thread>

#include "arm7.hpp"
#include "fixtures.hpp"
#include "frontend.hpp"
#include "game.hpp"
#include "gpu2d.hpp"
#include "hw.hpp"
#include "test.hpp"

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

#endif
