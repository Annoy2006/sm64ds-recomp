// The right stick turns the camera (runtime/src/camera_stick.hpp): the hooks around stand-ins for
// dScStage_c::CheckInput and dCamera_c::UpdateDefaultCamera that do what the game's do with the input
// record's turn bits and the camera's angle, flags and position (after the sm64ds decompilation by
// tangosdev, MIT: src/game/stages/d_s_stage_methods.cpp, src/engine/view/d_camera.cpp).
#include "analog.hpp"
#include "camera_stick.hpp"
#include "fixtures.hpp"
#include "hw.hpp"
#include "test.hpp"

#include <cmath>

using namespace ds;

namespace {

constexpr uint32_t C = kInputRecords;
constexpr uint32_t kHeld = 0x04, kPressed = 0x06;
constexpr uint32_t kCam = 0x02200000;  // the camera object
constexpr uint32_t kOtherMode = 0x020871ac;

int32_t r32s(recomp::Cpu& cpu, uint32_t a) { return static_cast<int32_t>(recomp::read32(cpu, a)); }
int16_t r16s(recomp::Cpu& cpu, uint32_t a) { return static_cast<int16_t>(recomp::read16(cpu, a)); }
void w16(recomp::Cpu& cpu, uint32_t a, int v) { recomp::write16(cpu, a, static_cast<uint16_t>(v)); }
void w32(recomp::Cpu& cpu, uint32_t a, int64_t v) { recomp::write32(cpu, a, static_cast<uint32_t>(v)); }

uint16_t held(recomp::Cpu& cpu) { return recomp::read16(cpu, C + kHeld); }
uint16_t pressed(recomp::Cpu& cpu) { return recomp::read16(cpu, C + kPressed); }

struct Game {
    bool cutscene = false;  // CheckInput's zero path: every record cleared
    bool mode8 = false;     // the eight-direction camera
    bool wall = false;      // the wall check pushed the camera back (and cleared the turn flags)
    bool behind = false;    // swinging round behind Mario (both turn flags)
    uint16_t pad = 0;       // buttons, 1:1 into the record
};

// CheckInput: the zero path clears all four records, otherwise the buttons go into record 0.
void check_input(recomp::Cpu& cpu, const Game& g) {
    if (g.cutscene) {
        for (uint32_t i = 0; i < 4; ++i)
            for (uint32_t off : {kInMag, kInNx, kInNy, kInAng, kHeld, kPressed}) w16(cpu, C + i * 0x18 + off, 0);
        return;
    }
    w16(cpu, C + kHeld, held(cpu) | g.pad);
}

int angle_of(double dx, double dz) {  // Vec3_HorzAngle: atan2(dx, dz), 0x10000 a turn
    return static_cast<int16_t>(static_cast<uint16_t>(std::lround(std::atan2(dx, dz) * 32768 / std::acos(-1.0)) & 0xFFFF));
}
double horz(recomp::Cpu& cpu) {  // the camera's angle around its look-at point, from the positions
    return std::atan2(static_cast<double>(r32s(cpu, kCam + kCamPos) - r32s(cpu, kCam + kCamLookAt)),
                      static_cast<double>(r32s(cpu, kCam + kCamPos + 8) - r32s(cpu, kCam + kCamLookAt + 8))) * 32768 /
           std::acos(-1.0);
}
double radius(recomp::Cpu& cpu) {
    return std::hypot(static_cast<double>(r32s(cpu, kCam + kCamPos) - r32s(cpu, kCam + kCamLookAt)),
                      static_cast<double>(r32s(cpu, kCam + kCamPos + 8) - r32s(cpu, kCam + kCamLookAt + 8)));
}

// UpdateDefaultCamera as far as the turn goes: a held (or pressed) turn bit turns the camera by 0x400
// around its look-at point and sets the turn flag for its way; returns 1 in r0.
void update_default_camera(recomp::Cpu& cpu, const Game& g) {
    const uint32_t cam = cpu.r[0];
    uint32_t flags = recomp::read32(cpu, cam + kCamFlags);
    const uint16_t turn = (pressed(cpu) | held(cpu)) & 0x300;
    if (g.mode8) {
        if (turn) flags |= (turn & kTurnLeft) ? kCamFlagTurnLeft : kCamFlagTurnRight;  // and steps 45 degrees elsewhere
    } else if (g.behind) {
        flags |= kCamFlagTurnLeft | kCamFlagTurnRight;
    } else if (turn) {
        const int32_t lx = r32s(cpu, cam + kCamLookAt), lz = r32s(cpu, cam + kCamLookAt + 8);
        const double r = radius(cpu);
        int angle = angle_of(r32s(cpu, cam + kCamPos) - lx, r32s(cpu, cam + kCamPos + 8) - lz);
        if (turn & kTurnLeft) {
            angle -= 0x400;
            flags |= kCamFlagTurnLeft;
        } else {
            angle += 0x400;
            flags |= kCamFlagTurnRight;
        }
        const double a = angle * std::acos(-1.0) / 32768;
        w32(cpu, cam + kCamPos, lx + std::llround(r * std::sin(a)));
        w32(cpu, cam + kCamPos + 8, lz + std::llround(r * std::cos(a)));
        if (g.wall) flags &= ~(kCamFlagTurnLeft | kCamFlagTurnRight);
    }
    recomp::write32(cpu, cam + kCamFlags, flags);
    w16(cpu, cam + kCamAngleY, angle_of(r32s(cpu, cam + kCamPos) - r32s(cpu, cam + kCamLookAt),
                                        r32s(cpu, cam + kCamPos + 8) - r32s(cpu, cam + kCamLookAt + 8)));
    cpu.r[0] = 1;
}

// A frame: CheckCameraInput clears the buttons, CheckInput with its hooks, then the camera's Behavior
// (clears the turn flags, except in the eight-direction camera) and UpdateDefaultCamera with its hooks.
void frame(recomp::Cpu& cpu, const Game& g = {}) {
    w16(cpu, C + kHeld, 0);
    w16(cpu, C + kPressed, 0);
    hle_input_before(cpu);
    check_input(cpu, g);
    hle_input_after(cpu);
    uint32_t flags = recomp::read32(cpu, kCam + kCamFlags);
    if (!g.mode8) flags &= ~(kCamFlagTurnLeft | kCamFlagTurnRight);
    recomp::write32(cpu, kCam + kCamFlags, flags);
    recomp::write32(cpu, kCam + kCamAreaMode, g.mode8 ? kMode8Directions : kOtherMode);
    cpu.r[0] = kCam;
    hle_camera_before(cpu);
    update_default_camera(cpu, g);
    hle_camera_after(cpu);
    ++display.frames;
}

// CheckInput's and UpdateDefaultCamera's literal pools as in the EU ROM; the camera behind Mario, at
// angle 0 around its look-at point.
recomp::Cpu game_memory(bool camera_pool = true) {
    recomp::Cpu cpu = fixtures::fresh();
    analog_reset();
    camera_reset();
    set_analog_enabled(true);
    set_camera_invert(false);
    recomp::write32(cpu, kCheckInputPool, kInputRecords);
    recomp::write32(cpu, kCheckInputPool + 0xc, kPadWords);
    recomp::write32(cpu, kCheckInputPool + 0x10, kTouchInfo);
    for (uint32_t a = kUpdateDefaultCamera; a < kUpdateDefaultCamera + kUpdateDefaultCameraSize; a += 4) recomp::write32(cpu, a, 0);
    if (camera_pool) {
        const uint32_t pool = kUpdateDefaultCamera + kUpdateDefaultCameraSize - 0x40;
        recomp::write32(cpu, pool, kInputRecords);
        recomp::write32(cpu, pool + 8, kMode8Directions);
        recomp::write32(cpu, pool + 0x14, kHoldMode);
    }
    for (uint32_t i = 0; i < 4 * 0x18; i += 4) recomp::write32(cpu, C + i, 0);
    recomp::write32(cpu, kTouchInfo, 0);
    recomp::write32(cpu, kPadWords, 0);
    for (uint32_t i = 0; i < 0x200; i += 4) recomp::write32(cpu, kCam + i, 0);
    w32(cpu, kCam + kCamLookAt, 0x10000);
    w32(cpu, kCam + kCamLookAt + 4, 0x5000);
    w32(cpu, kCam + kCamLookAt + 8, -0x20000);
    w32(cpu, kCam + kCamPos, 0x10000);
    w32(cpu, kCam + kCamPos + 4, 0x35000);
    w32(cpu, kCam + kCamPos + 8, -0x20000 + 0x500000);
    return cpu;
}

float pushed(float part) { return kCamDead + part * (kCamFull - kCamDead); }  // the stick for a shaped part

}  // namespace

TEST(camera_shape_and_way) {
    CHECK(camera_shape(0.1f) == 0);
    CHECK(camera_shape(-kCamDead) == 0);
    CHECK(std::fabs(camera_shape(pushed(0.5f)) - 0.5f) < 1e-5f);
    CHECK(std::fabs(camera_shape(-pushed(0.25f)) + 0.25f) < 1e-5f);
    CHECK(camera_shape(0.95f) == 1.0f);
    CHECK(camera_shape(-1.0f) == -1.0f);
    // Pushed right the view turns right: the camera goes to its left around Mario (0x200).
    CHECK_EQ(camera_turn_bit(0.5f, false), kTurnLeft);
    CHECK_EQ(camera_turn_bit(-0.5f, false), kTurnRight);
    CHECK_EQ(camera_turn_bit(0.5f, true), kTurnRight);
    CHECK_EQ(camera_turn_bit(-0.5f, true), kTurnLeft);
    CHECK_EQ(camera_turn_bit(0.0f, false), 0);
}

TEST(camera_stick_holds_the_turn_bits) {
    recomp::Cpu cpu = game_memory();
    w16(cpu, C + 3 * 0x18 + kInMag, 0x1234);  // what record 3 held before: back after each run
    set_camera_stick(0.1f);  // in the dead zone
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, 0);
    set_camera_stick(1.0f);
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, kTurnLeft);
    CHECK_EQ(pressed(cpu) & 0x300, kTurnLeft);  // pressed when it starts
    CHECK_EQ(recomp::read16(cpu, C + 3 * 0x18 + kInMag), 0x1234u);
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, kTurnLeft);
    CHECK_EQ(pressed(cpu) & 0x300, 0);  // then held only
    set_camera_stick(-0.6f);  // the other way: pressed again
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, kTurnRight);
    CHECK_EQ(pressed(cpu) & 0x300, kTurnRight);
    set_camera_stick(0);
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, 0);
    set_camera_stick(-0.6f);  // let go and pushed again: pressed again
    frame(cpu);
    CHECK_EQ(pressed(cpu) & 0x300, kTurnRight);
    // The game's own buttons stay.
    Game g;
    g.pad = 0x0001;
    frame(cpu, g);
    CHECK_EQ(held(cpu), kTurnRight | 0x0001);
    CHECK_EQ(camera_stats().held, 5u);
    CHECK_EQ(recomp::read16(cpu, C + 3 * 0x18 + kInMag), 0x1234u);

    // Inverted: pushed right, the camera goes to its right.
    set_camera_invert(true);
    set_camera_stick(1.0f);
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, kTurnRight);
    set_camera_invert(false);

    // With the left stick in eight directions (analog=0) the right one still turns the camera.
    set_analog_enabled(false);
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, kTurnLeft);
    set_analog_enabled(true);
}

TEST(camera_respects_the_cutscenes) {
    recomp::Cpu cpu = game_memory();
    w16(cpu, C + 3 * 0x18 + kInMag, 0x1234);
    set_camera_stick(1.0f);
    Game g;
    g.cutscene = true;
    frame(cpu, g);
    CHECK_EQ(held(cpu), 0);
    CHECK_EQ(pressed(cpu), 0);
    CHECK_EQ(recomp::read16(cpu, C + 3 * 0x18 + kInMag), 0u);  // as the game cleared it
    CHECK_EQ(camera_stats().cutscene, 1u);
    CHECK_EQ(camera_stats().held, 0u);
    CHECK(std::fabs(horz(cpu)) < 1);  // not turned
    frame(cpu);  // the cutscene over: pressed as it starts
    CHECK_EQ(pressed(cpu) & 0x300, kTurnLeft);
}

TEST(camera_turn_follows_the_stick) {
    recomp::Cpu cpu = game_memory();
    const double r0 = radius(cpu);
    const int32_t y0 = r32s(cpu, kCam + kCamPos + 4);
    // All the way: the game's own speed, 0x400 a frame.
    set_camera_stick(1.0f);
    frame(cpu);
    CHECK(std::fabs(horz(cpu) + 0x400) < 2);
    CHECK_EQ(camera_stats().full, 1u);
    CHECK_EQ(camera_stats().scaled, 0u);
    // Half way: half the speed, the distance and the height as they were.
    cpu = game_memory();
    set_camera_stick(pushed(0.5f));
    frame(cpu);
    CHECK(std::fabs(horz(cpu) + 0x200) < 2);
    CHECK(std::fabs(r16s(cpu, kCam + kCamAngleY) + 0x200) <= 2);
    CHECK(std::fabs(radius(cpu) - r0) < 3);
    CHECK_EQ(r32s(cpu, kCam + kCamPos + 4), y0);
    CHECK_EQ(camera_stats().scaled, 1u);
    for (int i = 0; i < 3; ++i) frame(cpu);
    CHECK(std::fabs(horz(cpu) + 0x800) < 4);  // four frames at half speed: two of the game's steps
    CHECK(std::fabs(radius(cpu) - r0) < 6);
    // A quarter, the other way.
    cpu = game_memory();
    set_camera_stick(-pushed(0.25f));
    frame(cpu);
    CHECK(std::fabs(horz(cpu) - 0x100) < 2);
    CHECK(std::fabs(r16s(cpu, kCam + kCamAngleY) - 0x100) <= 2);
}

TEST(camera_leaves_other_turns_alone) {
    // The eight-direction camera, a wall, swinging round behind Mario, flags left from before, the pool
    // not as expected: the hooks do not move the camera.
    auto turned_by_hooks = [](const Game& g, bool stale_flags, bool camera_pool) {
        recomp::Cpu cpu = game_memory(camera_pool);
        set_camera_stick(pushed(0.5f));
        if (stale_flags) {
            // A turn flag set before UpdateDefaultCamera (as the eight-direction camera keeps them), in a
            // camera that is not that one: the flag check alone.
            recomp::write32(cpu, kCam + kCamFlags, kCamFlagTurnLeft);
            w16(cpu, C + kHeld, 0);
            hle_input_before(cpu);
            check_input(cpu, g);
            hle_input_after(cpu);
            recomp::write32(cpu, kCam + kCamAreaMode, kOtherMode);
            cpu.r[0] = kCam;
            hle_camera_before(cpu);
            update_default_camera(cpu, Game{});
            hle_camera_after(cpu);
        } else {
            frame(cpu, g);
        }
        return camera_stats().scaled;
    };
    Game mode8;
    mode8.mode8 = true;
    CHECK_EQ(turned_by_hooks(mode8, false, true), 0u);
    Game wall;
    wall.wall = true;
    CHECK_EQ(turned_by_hooks(wall, false, true), 0u);
    Game behind;
    behind.behind = true;
    CHECK_EQ(turned_by_hooks(behind, false, true), 0u);
    CHECK_EQ(turned_by_hooks(Game{}, true, true), 0u);
    CHECK_EQ(turned_by_hooks(Game{}, false, false), 0u);
    CHECK(camera_stats().checked);
    CHECK(!camera_stats().valid);
    CHECK_EQ(turned_by_hooks(Game{}, false, true), 1u);  // and the plain turn is slowed

    // Without the stick the hooks leave the camera to the game.
    recomp::Cpu cpu = game_memory();
    set_camera_stick(0);
    Game pad;
    pad.pad = kTurnRight;  // the touchscreen's camera button
    frame(cpu, pad);
    CHECK(std::fabs(horz(cpu) - 0x400) < 2);
    CHECK_EQ(camera_stats().scaled + camera_stats().full, 0u);
}

TEST(camera_needs_checkinput) {
    // CheckInput's pool not as expected: the stick holds nothing.
    recomp::Cpu cpu = game_memory();
    recomp::write32(cpu, kCheckInputPool, 0);
    set_camera_stick(1.0f);
    frame(cpu);
    CHECK_EQ(held(cpu) & 0x300, 0);
    CHECK(std::fabs(horz(cpu)) < 1);
    analog_reset();
    camera_reset();
}
