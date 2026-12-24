// The right stick up and down zooms the camera (runtime/src/camera_stick.hpp): the hooks around stand-ins
// for dScStage_c::CheckInput, daPly_c::UpdateCameraMode and the states that follow it, which do what the
// game's do with the zoom button's bit, mUseFarCamera and the state flag for Mario's eyes (after the sm64ds
// decompilation by tangosdev, MIT: src/game/player/d_a_ply_methods.cpp, src/engine/view/d_camera.cpp).
#include "analog.hpp"
#include "camera_stick.hpp"
#include "fixtures.hpp"
#include "hw.hpp"
#include "test.hpp"

#include <vector>

using namespace ds;

namespace {

constexpr uint32_t C = kInputRecords;
constexpr uint32_t kHeld = 0x04, kPressed = 0x06;
constexpr uint32_t kPly = 0x02210000;     // the player object
constexpr uint32_t kStJump = 0x02110100;  // a state in which Mario cannot look from his eyes

uint16_t pressed(recomp::Cpu& cpu) { return recomp::read16(cpu, C + kPressed); }
uint8_t far(recomp::Cpu& cpu) { return recomp::read8(cpu, kPly + kPlyFarCamera); }
uint16_t flags(recomp::Cpu& cpu) { return recomp::read16(cpu, kPly + kPlyStateFlags); }
uint32_t state(recomp::Cpu& cpu) { return recomp::read32(cpu, kPly + kPlyState); }
void set_state(recomp::Cpu& cpu, uint32_t s) { recomp::write32(cpu, kPly + kPlyState, s); }
void set_flags(recomp::Cpu& cpu, uint16_t f) { recomp::write16(cpu, kPly + kPlyStateFlags, f); }

struct Game {
    bool cutscene = false;      // CheckInput's zero path
    bool refuse_far = false;    // the area's camera mode has flag 1: ZoomOut refused
    bool intro_done = true;     // FILE_FLAGS2_INTRO_DONE
    bool player = true;         // the player's update runs (not in a menu)
    uint16_t pad = 0;           // pressed buttons, 1:1 into the record
    bool cam_far = false;       // dCamera_c's CAM_FLAG_ZOOMED_OUT
    std::vector<int> sounds;    // 7 far, 6 near, 0xe refused
};

void check_input(recomp::Cpu& cpu, const Game& g) {
    if (g.cutscene) {
        for (uint32_t i = 0; i < 4; ++i)
            for (uint32_t off : {kInMag, kInNx, kInNy, kInAng, kHeld, kPressed})
                recomp::write16(cpu, C + i * 0x18 + off, 0);
        return;
    }
    recomp::write16(cpu, C + kPressed, static_cast<uint16_t>(pressed(cpu) | g.pad));
}

bool zoom_out(Game& g) {
    if (g.refuse_far) return false;
    g.cam_far = true;
    g.sounds.push_back(7);
    return true;
}
void zoom_in(Game& g) {
    g.cam_far = false;
    g.sounds.push_back(6);
}

// daPly_c::UpdateCameraMode.
void update_camera_mode(recomp::Cpu& cpu, Game& g) {
    const uint32_t ply = cpu.r[0];
    if (recomp::read8(cpu, ply + kPlyNoControl) != 0) return;
    if (!g.intro_done) return;
    if (!(recomp::read16(cpu, C + recomp::read8(cpu, kActivePlayerSlot) * 0x18 + kPressed) & kZoomBit)) return;
    const uint8_t old = recomp::read8(cpu, ply + kPlyFarCamera);
    uint8_t f = static_cast<uint8_t>(old + 1);
    if (f > 2) f = 0;
    const uint32_t st = recomp::read32(cpu, ply + kPlyState);
    uint16_t fl = recomp::read16(cpu, ply + kPlyStateFlags);
    switch (f) {
        case 1:
            if (zoom_out(g)) break;
            f = 2;
            [[fallthrough]];
        case 2:
            if (recomp::read8(cpu, ply + kPlyMega) == 0 && (st == kStWalk || st == kStOnWall || st == kStWait)) {
                fl |= kPlyEyesFlag;
                break;
            }
            if (old == 0) {
                g.sounds.push_back(0xe);
                f = old;
                break;
            }
            f = 0;
            [[fallthrough]];
        case 0:
            zoom_in(g);
            if ((fl & kPlyEyesFlag) || st == kStCameraZoom) f = 2;
            break;
    }
    recomp::write8(cpu, ply + kPlyFarCamera, f);
    recomp::write16(cpu, ply + kPlyStateFlags, fl);
}

// The state's main after it: standing with the flag, TryEnterCameraZoomState enters ST_CAMERA_ZOOM (whose
// Init zooms in); there St_CameraZoom_Main leaves on a lost flag (Cleanup: flag and mUseFarCamera 0) and
// drops the flag on 0x8f03.
void state_main(recomp::Cpu& cpu, Game& g) {
    const uint32_t st = state(cpu);
    if (st == kStCameraZoom) {
        if (!(flags(cpu) & kPlyEyesFlag)) {
            set_state(cpu, kStWalk);
            set_flags(cpu, 0);
            recomp::write8(cpu, kPly + kPlyFarCamera, 0);
            return;
        }
        if (pressed(cpu) & 0x8f03) set_flags(cpu, static_cast<uint16_t>(flags(cpu) & ~kPlyEyesFlag));
    } else if ((st == kStWalk || st == kStWait || st == kStOnWall) && (flags(cpu) & kPlyEyesFlag)) {
        set_state(cpu, kStCameraZoom);
        zoom_in(g);
    }
}

void frame(recomp::Cpu& cpu, Game& g) {
    recomp::write16(cpu, C + kHeld, 0);
    recomp::write16(cpu, C + kPressed, 0);
    hle_input_before(cpu);
    check_input(cpu, g);
    hle_input_after(cpu);
    if (g.player) {
        cpu.r[0] = kPly;
        hle_zoom_before(cpu);
        update_camera_mode(cpu, g);
        hle_zoom_after(cpu);
        state_main(cpu, g);
    }
    ++display.frames;
}

// The stick pushed (up positive) for a frame, then let go for one.
void flick(recomp::Cpu& cpu, Game& g, float y) {
    set_camera_stick_y(y);
    frame(cpu, g);
    set_camera_stick_y(0);
    frame(cpu, g);
}

// CheckInput's pool and UpdateCameraMode's code and pool as in the EU ROM; Mario standing, near camera.
recomp::Cpu game_memory(bool mode_ok = true) {
    recomp::Cpu cpu = fixtures::fresh();
    analog_reset();
    camera_reset();
    set_analog_enabled(true);
    set_camera_invert(false);
    recomp::write32(cpu, kCheckInputPool, kInputRecords);
    recomp::write32(cpu, kCheckInputPool + 0xc, kPadWords);
    recomp::write32(cpu, kCheckInputPool + 0x10, kTouchInfo);
    for (uint32_t a = kUpdateCameraMode; a < kUpdateCameraMode + kUpdateCameraModeSize; a += 4) recomp::write32(cpu, a, 0);
    recomp::write32(cpu, kUpdateCameraMode + 0x08, 0xE5D01709);  // ldrb r1, [r0, #0x709]  mIsNoControl
    recomp::write32(cpu, kUpdateCameraMode + 0x40, 0xE5D41715);  // ldrb r1, [r4, #0x715]  mUseFarCamera
    recomp::write32(cpu, kUpdateCameraMode + 0x60, 0xE5C41715);  // strb r1, [r4, #0x715]
    recomp::write32(cpu, kUpdateCameraMode + 0x90, 0xE5D40703);  // ldrb r0, [r4, #0x703]  mIsMega
    const uint32_t pool = kUpdateCameraMode + kUpdateCameraModeSize - 0x20;
    recomp::write32(cpu, pool, kActivePlayerSlot);
    recomp::write32(cpu, pool + 4, mode_ok ? kStWalk : 0);
    recomp::write32(cpu, pool + 8, kStOnWall);
    recomp::write32(cpu, pool + 0xc, kStWait);
    recomp::write32(cpu, pool + 0x10, kStCameraZoom);
    for (uint32_t i = 0; i < 4 * 0x18; i += 4) recomp::write32(cpu, C + i, 0);
    recomp::write32(cpu, kTouchInfo, 0);
    recomp::write32(cpu, kPadWords, 0);
    recomp::write8(cpu, kActivePlayerSlot, 0);
    for (uint32_t i = 0; i < 0x800; i += 4) recomp::write32(cpu, kPly + i, 0);
    set_state(cpu, kStWait);
    return cpu;
}

}  // namespace

TEST(zoom_flick_needs_the_middle) {
    bool armed = true;
    CHECK(zoom_flick(0, 0.5f, armed) == Zoom::None);  // not far enough
    CHECK(armed);
    CHECK(zoom_flick(0, 0.7f, armed) == Zoom::Closer);
    CHECK(!armed);
    CHECK(zoom_flick(0, 1.0f, armed) == Zoom::None);  // held: once
    CHECK(zoom_flick(0, 0.5f, armed) == Zoom::None);  // not back far enough
    CHECK(zoom_flick(0, -0.9f, armed) == Zoom::None);  // through the middle without stopping there: no
    CHECK(zoom_flick(0, -0.2f, armed) == Zoom::None);
    CHECK(armed);
    CHECK(zoom_flick(0.1f, -0.8f, armed) == Zoom::Farther);
    armed = true;
    CHECK(zoom_flick(0.8f, 0.7f, armed) == Zoom::None);  // more sideways: a turn, not a zoom
    CHECK(armed);
    CHECK(zoom_flick(0.6f, 0.7f, armed) == Zoom::Closer);
}

TEST(zoom_ladder) {
    recomp::Cpu cpu = game_memory();
    Game g;
    // Down: far.
    flick(cpu, g, -1.0f);
    CHECK(camera_stats().zoom_valid);
    CHECK_EQ(far(cpu), 1);
    CHECK(g.cam_far);
    CHECK(g.sounds == std::vector<int>{7});
    // Down again at the far end, and held: one step asked, and nothing to do (the game's press would go
    // on to Mario's eyes).
    set_camera_stick_y(-1.0f);
    frame(cpu, g);
    frame(cpu, g);
    frame(cpu, g);
    set_camera_stick_y(0);
    frame(cpu, g);
    CHECK_EQ(far(cpu), 1);
    CHECK(g.cam_far);
    CHECK_EQ(state(cpu), kStWait);
    CHECK_EQ(g.sounds.size(), 1u);
    CHECK_EQ(camera_stats().zoom_end, 1u);
    CHECK_EQ(camera_stats().zoom_asked, 2u);
    // Up: near, though Mario stands (the game's press would go to his eyes).
    flick(cpu, g, 1.0f);
    CHECK_EQ(far(cpu), 0);
    CHECK(!g.cam_far);
    CHECK_EQ(state(cpu), kStWait);
    CHECK(g.sounds == (std::vector<int>{7, 6}));
    // Up: Mario's eyes.
    flick(cpu, g, 1.0f);
    CHECK_EQ(state(cpu), kStCameraZoom);
    CHECK_EQ(far(cpu), 2);
    CHECK(flags(cpu) & kPlyEyesFlag);
    CHECK_EQ(camera_stats().zoom_eyes, 1u);
    // Up: nothing, and the eyes stay.
    flick(cpu, g, 1.0f);
    flick(cpu, g, 1.0f);
    CHECK_EQ(state(cpu), kStCameraZoom);
    CHECK_EQ(camera_stats().zoom_end, 3u);
    // Down: near again.
    flick(cpu, g, -1.0f);
    CHECK_EQ(state(cpu), kStWalk);
    CHECK_EQ(far(cpu), 0);
    CHECK(!(flags(cpu) & kPlyEyesFlag));
    CHECK(!g.cam_far);
    // Down: far.
    flick(cpu, g, -0.8f);
    CHECK_EQ(far(cpu), 1);
    CHECK(g.cam_far);
    CHECK_EQ(camera_stats().zoom_asked, 8u);
    CHECK_EQ(camera_stats().zoom_closer, 2u);
    CHECK_EQ(camera_stats().zoom_farther, 3u);
    CHECK_EQ(camera_stats().zoom_dropped, 0u);
}

TEST(zoom_eyes_only_where_mario_can) {
    // Jumping, or mega: up from near does nothing, without a sound.
    recomp::Cpu cpu = game_memory();
    Game g;
    set_state(cpu, kStJump);
    flick(cpu, g, 1.0f);
    CHECK_EQ(far(cpu), 0);
    CHECK(!(flags(cpu) & kPlyEyesFlag));
    CHECK(g.sounds.empty());
    set_state(cpu, kStWalk);
    recomp::write8(cpu, kPly + kPlyMega, 1);
    flick(cpu, g, 1.0f);
    CHECK_EQ(state(cpu), kStWalk);
    CHECK(g.sounds.empty());
    CHECK_EQ(camera_stats().zoom_end, 2u);
    // On a wall it can.
    recomp::write8(cpu, kPly + kPlyMega, 0);
    set_state(cpu, kStOnWall);
    flick(cpu, g, 1.0f);
    CHECK_EQ(state(cpu), kStCameraZoom);
}

TEST(zoom_far_refused_never_goes_nearer) {
    // Where the area refuses the far camera the game's press goes on to Mario's eyes: taken back.
    recomp::Cpu cpu = game_memory();
    Game g;
    g.refuse_far = true;
    flick(cpu, g, -1.0f);
    CHECK_EQ(far(cpu), 0);
    CHECK(!(flags(cpu) & kPlyEyesFlag));
    CHECK_EQ(state(cpu), kStWait);
    CHECK(!g.cam_far);
    CHECK(g.sounds.empty());
    CHECK_EQ(camera_stats().zoom_refused, 1u);
    // Not standing: the game buzzes and stays near.
    set_state(cpu, kStJump);
    flick(cpu, g, -1.0f);
    CHECK_EQ(far(cpu), 0);
    CHECK(g.sounds == std::vector<int>{0xe});
    CHECK_EQ(camera_stats().zoom_refused, 2u);
    // Up still goes to the eyes there.
    set_state(cpu, kStWait);
    flick(cpu, g, 1.0f);
    CHECK_EQ(state(cpu), kStCameraZoom);
}

TEST(zoom_left_to_the_game) {
    // Mario not under control: nothing asked of the game.
    recomp::Cpu cpu = game_memory();
    Game g;
    recomp::write8(cpu, kPly + kPlyNoControl, 1);
    flick(cpu, g, -1.0f);
    CHECK_EQ(far(cpu), 0);
    CHECK(g.sounds.empty());
    CHECK_EQ(camera_stats().zoom_dropped, 1u);
    recomp::write8(cpu, kPly + kPlyNoControl, 0);

    // Before the intro is done the game does not take the press: mUseFarCamera goes back.
    recomp::write8(cpu, kPly + kPlyFarCamera, 1);
    g.intro_done = false;
    flick(cpu, g, 1.0f);
    CHECK_EQ(far(cpu), 1);
    CHECK(g.sounds.empty());
    CHECK_EQ(camera_stats().zoom_dropped, 2u);
    g.intro_done = true;

    // A cutscene: nothing, also not afterwards while the stick is still held.
    Game cut;
    cut.cutscene = true;
    set_camera_stick_y(-1.0f);
    frame(cpu, cut);
    frame(cpu, g);
    frame(cpu, g);
    CHECK_EQ(far(cpu), 1);
    CHECK(g.sounds.empty());
    CHECK_EQ(camera_stats().zoom_dropped, 3u);
    set_camera_stick_y(0);
    frame(cpu, g);

    // No player update in that frame (a menu): the step is not kept for later.
    Game menu;
    menu.player = false;
    set_camera_stick_y(1.0f);
    frame(cpu, menu);
    frame(cpu, g);
    CHECK_EQ(far(cpu), 1);
    CHECK_EQ(camera_stats().zoom_dropped, 4u);
    set_camera_stick_y(0);
    frame(cpu, g);

    // Turning, more sideways than up: no zoom.
    set_camera_stick(0.9f);
    set_camera_stick_y(0.7f);
    frame(cpu, g);
    CHECK_EQ(far(cpu), 1);
    CHECK_EQ(pressed(cpu) & kZoomBit, 0);
    set_camera_stick(0);
    set_camera_stick_y(0);
    frame(cpu, g);

    // The game's own zoom button (the touchscreen's) as before: its cycle, near to far to the eyes.
    Game button;
    button.pad = kZoomBit;
    recomp::write8(cpu, kPly + kPlyFarCamera, 0);
    frame(cpu, button);
    CHECK_EQ(far(cpu), 1);
    frame(cpu, button);
    CHECK_EQ(state(cpu), kStCameraZoom);
}

TEST(zoom_needs_update_camera_mode) {
    // UpdateCameraMode not as expected: the stick does not zoom.
    recomp::Cpu cpu = game_memory(false);
    Game g;
    flick(cpu, g, -1.0f);
    CHECK(camera_stats().zoom_checked);
    CHECK(!camera_stats().zoom_valid);
    CHECK_EQ(far(cpu), 0);
    CHECK(g.sounds.empty());
    analog_reset();
    camera_reset();
}
