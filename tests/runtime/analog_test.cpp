// The left stick as the game's analog input (runtime/src/analog.hpp): the hooks around a stand-in for
// dScStage_c::CheckInput that does for player 0 what the game's does (after the sm64ds decompilation by
// tangosdev, MIT: src/game/stages/d_s_stage_methods.cpp), and around a stand-in for the map's Behavior.
#include "analog.hpp"
#include "fixtures.hpp"
#include "frontend.hpp"
#include "hw.hpp"
#include "test.hpp"

#include <cmath>

using namespace ds;

namespace {

uint8_t r8(recomp::Cpu& cpu, uint32_t a) { return recomp::read8(cpu, a); }
int16_t r16s(recomp::Cpu& cpu, uint32_t a) { return static_cast<int16_t>(recomp::read16(cpu, a)); }
void w8(recomp::Cpu& cpu, uint32_t a, int v) { recomp::write8(cpu, a, static_cast<uint8_t>(v)); }
void w16(recomp::Cpu& cpu, uint32_t a, int v) { recomp::write16(cpu, a, static_cast<uint16_t>(v)); }

constexpr uint32_t C = kInputRecords;
constexpr uint32_t kHeld = 0x04, kPressed = 0x06, kDelay = 0x12, kCnt = 0x13;

// The game's state as far as the stand-in reads it.
struct Game {
    bool cutscene = false;  // the castle-fall cutscene, the intro or a script: input zeroed
};

uint8_t dec(recomp::Cpu& cpu, uint32_t a) {  // DecIfAbove0_Byte: the new value
    uint8_t v = r8(cpu, a);
    if (v != 0) w8(cpu, a, --v);
    return v;
}

// CheckInput for player 0.
void check_input(recomp::Cpu& cpu, const Game& g) {
    if (g.cutscene) {
        for (uint32_t off : {kInTouching, kDelay, kCnt}) w8(cpu, C + off, 0);
        for (uint32_t off : {kInMag, kInNx, kInNy, kInAng, kHeld, kPressed}) w16(cpu, C + off, 0);
        return;
    }
    const uint16_t held = recomp::read16(cpu, kPadWords), pressed = recomp::read16(cpu, kPadWords + 2);
    const uint8_t touched = r8(cpu, kTouchInfo), edge = r8(cpu, kTouchInfo + 1);
    const int x = r8(cpu, kTouchInfo + 2), y = r8(cpu, kTouchInfo + 3);
    const int mode = r8(cpu, C + kInMode);
    if (touched) {
        w8(cpu, C + kInTouching, 1);
        dec(cpu, C + kCnt);
        if (edge) {
            if (r8(cpu, C + kCnt) == 0) w8(cpu, C + kDelay, 5);
        }
        if (dec(cpu, C + kDelay) != 0) {
            w8(cpu, C + kInTx, x);
            w8(cpu, C + kInTy, y);
            for (uint32_t off : {kInMag, kInNx, kInNy, kInAng}) w16(cpu, C + off, 0);
        } else {
            int dx = x - r8(cpu, C + kInTx), dy = y - r8(cpu, C + kInTy);
            w16(cpu, C + kInDx, dx);
            w16(cpu, C + kInDy, dy);
            int dist = static_cast<int>(std::sqrt(static_cast<double>(dx * dx + dy * dy)));
            const int max = mode == 2 ? 0x30 : 0x24;
            if (dist > max) {
                const double scale = static_cast<double>(max) / dist;
                dx = static_cast<int>(dx * scale);
                dy = static_cast<int>(dy * scale);
                w8(cpu, C + kInTx, x - dx);
                w8(cpu, C + kInTy, y - dy);
                dist = max;
            } else if (dist < 4) {
                dist = 0;
            }
            w16(cpu, C + kInMag, (dist << 12) / max);
            w16(cpu, C + kInNx, (dx << 12) / max);
            w16(cpu, C + kInNy, (dy << 12) / max);
            w16(cpu, C + kInAng, static_cast<int>(std::lround(std::atan2(dx, dy) * 32768 / std::acos(-1.0))));
        }
    } else {
        w8(cpu, C + kInTouching, 0);
        dec(cpu, C + kCnt);
        const int dirs = mode == 0 ? held & 0xF0 : 0;
        // The table of angles for the D-pad bits: right 0x4000, left 0xc000, up 0x8000, down 0.
        int ang = 0;
        if (dirs & 0x10) ang = (dirs & 0x40) ? 0x6000 : (dirs & 0x80) ? 0x2000 : 0x4000;
        else if (dirs & 0x20) ang = (dirs & 0x40) ? 0xa000 : (dirs & 0x80) ? 0xe000 : 0xc000;
        else if (dirs & 0x40) ang = 0x8000;
        w16(cpu, C + kInAng, ang);
        const double a = ang * std::acos(-1.0) / 32768;
        w16(cpu, C + kInMag, dirs ? 0x1000 : 0);
        w16(cpu, C + kInNx, dirs ? static_cast<int>(std::lround(std::sin(a) * 4096)) : 0);
        w16(cpu, C + kInNy, dirs ? static_cast<int>(std::lround(std::cos(a) * 4096)) : 0);
    }
    // The buttons, 1:1 here (the game maps them per controller mode).
    w16(cpu, C + kHeld, recomp::read16(cpu, C + kHeld) | held);
    w16(cpu, C + kPressed, recomp::read16(cpu, C + kPressed) | pressed);
}

// A frame as the recompiled code runs it: the hooks around CheckInput; what the map saw.
struct Seen {
    uint16_t pad_held = 0;        // the pad word CheckInput read
    uint8_t touch_held = 0;       // the stylus CheckInput saw
    uint8_t map_touching = 0;     // the record's touching as the map read it
};
Seen frame(recomp::Cpu& cpu, const Game& g = {}) {
    Seen s;
    w16(cpu, C + kHeld, 0);  // the game clears the buttons each frame elsewhere
    w16(cpu, C + kPressed, 0);
    hle_input_before(cpu);
    s.pad_held = recomp::read16(cpu, kPadWords);
    s.touch_held = r8(cpu, kTouchInfo);
    check_input(cpu, g);
    hle_input_after(cpu);
    hle_map_before(cpu);
    s.map_touching = r8(cpu, C + kInTouching);
    hle_map_after(cpu);
    ++display.frames;
    return s;
}

// The pool of CheckInput as in the EU ROM, the records as ResetInput leaves them (delay 5).
recomp::Cpu game_memory() {
    recomp::Cpu cpu = fixtures::fresh();
    analog_reset();
    set_analog_enabled(true);
    recomp::write32(cpu, kCheckInputPool, kInputRecords);
    recomp::write32(cpu, kCheckInputPool + 0xc, kPadWords);
    recomp::write32(cpu, kCheckInputPool + 0x10, kTouchInfo);
    for (uint32_t i = 0; i < 0x18; ++i) w8(cpu, C + i, 0);
    w8(cpu, C + kDelay, 5);
    recomp::write32(cpu, kTouchInfo, 0);
    recomp::write32(cpu, kPadWords, 0);
    return cpu;
}

void push(float x, float y, uint16_t dpad = 0) {
    StickInput s;
    s.x = x;
    s.y = y;
    s.dpad_keys = dpad;
    set_stick(s);
}

int16_t angle_of(double x, double y) {  // as the game counts: 0 down, 0x4000 right
    return static_cast<int16_t>(static_cast<uint16_t>(std::lround(std::atan2(x, y) * 32768 / std::acos(-1.0)) & 0xFFFF));
}

}  // namespace

TEST(analog_shape_and_values) {
    float x, y;
    stick_shape(0.1f, 0.0f, x, y);  // in the dead zone
    CHECK(x == 0 && y == 0);
    stick_shape(0.0f, -1.0f, x, y);  // all the way up
    CHECK(x == 0 && std::fabs(y + 1.0f) < 1e-6f);
    stick_shape(0.6f, 0.6f, x, y);  // a diagonal at 0.85: almost all the way
    CHECK(std::fabs(std::hypot(x, y) - (0.8485f - kStickDead) / (kStickFull - kStickDead)) < 1e-3f);
    CHECK(std::fabs(x - y) < 1e-6f);
    stick_shape(0.3f, 0.0f, x, y);  // a quarter of the way after the dead zone
    CHECK(std::fabs(x - (0.3f - kStickDead) / (kStickFull - kStickDead)) < 1e-5f);

    StickValues v = stick_values(0, 1);  // down
    CHECK_EQ(v.mag, 0x1000);
    CHECK_EQ(v.ang, 0);
    CHECK_EQ(v.ny, 0x1000);
    v = stick_values(1, 0);  // right
    CHECK_EQ(v.ang, 0x4000);
    CHECK_EQ(v.nx, 0x1000);
    v = stick_values(0, -0.5f);  // half up
    CHECK_EQ(static_cast<uint16_t>(v.ang), 0x8000u);
    CHECK_EQ(v.mag, 0x800);
    CHECK_EQ(static_cast<uint16_t>(v.ny), static_cast<uint16_t>(-0x800));
    v = stick_values(-1, 0);  // left
    CHECK_EQ(static_cast<uint16_t>(v.ang), 0xC000u);
    // An angle the D-pad and the game's 36-pixel touch stick do not have.
    v = stick_values(std::sin(0.3f), std::cos(0.3f));
    CHECK_EQ(v.ang, angle_of(std::sin(0.3), std::cos(0.3)));
    CHECK_EQ(v.mag, 0x1000);
}

TEST(analog_stick_steers_through_the_touch_path) {
    recomp::Cpu cpu = game_memory();
    // The stick right and a bit up; the stick alone holds the D-pad's Right (for menus).
    w16(cpu, kPadWords, 0x0010);
    w16(cpu, kPadWords + 2, 0x0010);
    push(0.8f, -0.3f, 0x0010);
    // The game's start delay (ResetInput's 5): four frames without strength, the stick's centre follows
    // the stylus; the D-pad bit does not reach CheckInput, and comes back afterwards.
    for (int i = 0; i < 4; ++i) {
        const Seen s = frame(cpu);
        CHECK_EQ(s.pad_held, 0u);
        CHECK_EQ(s.touch_held, 1);
        CHECK_EQ(r8(cpu, C + kInTouching), 1);
        CHECK_EQ(r16s(cpu, C + kInMag), 0);
        CHECK_EQ(s.map_touching, 0);  // the map sees no touch: no circle
    }
    CHECK_EQ(recomp::read16(cpu, kPadWords), 0x0010u);
    CHECK_EQ(recomp::read16(cpu, kPadWords + 2), 0x0010u);
    CHECK_EQ(r8(cpu, kTouchInfo), 0);  // the stylus is up again for everyone else
    CHECK_EQ(analog_stats().precise, 0u);
    // Then the game's touch stick, at full precision: strength, vector and angle of the stick.
    const Seen s = frame(cpu);
    float x, y;
    stick_shape(0.8f, -0.3f, x, y);
    const StickValues want = stick_values(x, y);
    CHECK_EQ(r8(cpu, C + kInTouching), 1);
    CHECK_EQ(r16s(cpu, C + kInMag), want.mag);
    CHECK_EQ(r16s(cpu, C + kInNx), want.nx);
    CHECK_EQ(r16s(cpu, C + kInNy), want.ny);
    CHECK_EQ(r16s(cpu, C + kInAng), want.ang);
    CHECK(std::abs(r16s(cpu, C + kInAng) - angle_of(0.8, -0.3)) < 2);
    CHECK_EQ(recomp::read16(cpu, C + kHeld), 0u);  // the stick's Right is no button for the game here
    CHECK_EQ(s.map_touching, 0);
    CHECK_EQ(r8(cpu, C + kInTouching), 1);  // back after the map: the player reads it
    CHECK_EQ(analog_stats().precise, 1u);
    CHECK(analog_live());
    // A gentle push: walking speed, the same direction.
    push(0.3f, 0.0f, 0);
    frame(cpu);
    CHECK(r16s(cpu, C + kInMag) > 0x300 && r16s(cpu, C + kInMag) < 0x500);
    CHECK_EQ(r16s(cpu, C + kInAng), 0x4000);
    // Let go: the D-pad path, nothing held.
    push(0, 0);
    w16(cpu, kPadWords, 0);
    w16(cpu, kPadWords + 2, 0);
    const Seen idle = frame(cpu);
    CHECK_EQ(r8(cpu, C + kInTouching), 0);
    CHECK_EQ(r16s(cpu, C + kInMag), 0);
    CHECK_EQ(idle.touch_held, 0);
    CHECK_EQ(idle.map_touching, 0);
    CHECK(analog_live());  // CheckInput still runs: the stick would be taken
}

TEST(analog_respects_the_game) {
    recomp::Cpu cpu = game_memory();
    w8(cpu, C + kDelay, 0);
    // A cutscene: CheckInput zeroes the record; the stick changes nothing, the map is left alone.
    push(1, 0, 0x0010);
    Game cutscene;
    cutscene.cutscene = true;
    Seen s = frame(cpu, cutscene);
    CHECK_EQ(r8(cpu, C + kInTouching), 0);
    CHECK_EQ(r16s(cpu, C + kInMag), 0);
    CHECK_EQ(analog_stats().frames, 0u);
    CHECK_EQ(r8(cpu, kTouchInfo), 0);
    // The real stylus goes first: the touch stick follows it, the stick does nothing, the map sees it.
    w8(cpu, C + kInTx, 100);
    w8(cpu, C + kInTy, 100);
    recomp::write32(cpu, kTouchInfo, 0x64700001u);  // held, x 0x70, y 0x64: 12 pixels right of the centre
    s = frame(cpu);
    CHECK_EQ(s.touch_held, 1);
    CHECK_EQ(r16s(cpu, C + kInMag), (12 << 12) / 0x24);
    CHECK_EQ(r16s(cpu, C + kInAng), 0x4000);
    CHECK_EQ(s.map_touching, 1);
    CHECK_EQ(analog_stats().frames, 0u);
    recomp::write32(cpu, kTouchInfo, 0);
    // The D-pad itself (not the stick): it reaches CheckInput; with the stick centred the D-pad path runs.
    push(0, 0);
    w16(cpu, kPadWords, 0x0020);
    s = frame(cpu);
    CHECK_EQ(s.pad_held, 0x0020u);
    CHECK_EQ(r16s(cpu, C + kInMag), 0x1000);
    CHECK_EQ(static_cast<uint16_t>(r16s(cpu, C + kInAng)), 0xC000u);
    // The "dual hand" mode: a 48-pixel touch stick; the stick all the way is still full strength.
    w16(cpu, kPadWords, 0);
    w8(cpu, C + kInMode, 2);
    push(0, 1);
    frame(cpu);
    CHECK_EQ(r16s(cpu, C + kInMag), 0x1000);
    CHECK_EQ(r16s(cpu, C + kInAng), 0);
    // Off (analog=0): the hooks do nothing.
    set_analog_enabled(false);
    push(1, 0, 0x0010);
    w8(cpu, C + kInMode, 0);
    w16(cpu, kPadWords, 0x0010);
    s = frame(cpu);
    CHECK_EQ(s.pad_held, 0x0010u);
    CHECK_EQ(s.touch_held, 0);
    CHECK_EQ(r8(cpu, C + kInTouching), 0);
    CHECK_EQ(r16s(cpu, C + kInMag), 0x1000);  // the D-pad's eight directions
    CHECK(!analog_live());
    set_analog_enabled(true);
    analog_reset();
}

TEST(analog_checks_the_rom) {
    recomp::Cpu cpu = game_memory();
    w8(cpu, C + kDelay, 0);
    recomp::write32(cpu, kCheckInputPool + 0x10, 0x020a0df0);  // another ROM: another address there
    push(1, 0, 0x0010);
    w16(cpu, kPadWords, 0x0010);
    const Seen s = frame(cpu);
    CHECK(analog_stats().checked);
    CHECK(!analog_stats().valid);
    CHECK_EQ(s.pad_held, 0x0010u);
    CHECK_EQ(s.touch_held, 0);
    CHECK_EQ(r16s(cpu, C + kInMag), 0x1000);  // the D-pad the window makes of the stick
    CHECK(!analog_live());
    analog_reset();
}

TEST(analog_from_the_input_state) {
    game_memory();
    // The window's input: the stick right, which also holds the D-pad's Right; the keyboard holds Up.
    InputState in;
    in.stick_x = 0.9f;
    in.stick_y = 0.1f;
    in.held[kRight] = true;
    in.stick_dpad[0] = true;
    in.held[kUp] = true;
    apply_input(in);
    CHECK_EQ(stick().dpad_keys, 0x0010u);  // only Right came from the stick alone
    CHECK(std::fabs(stick().x - 0.9f) < 1e-6f);
    // Left and right together are neither, so the stick's Right is no bit then.
    in.held[kLeft] = true;
    apply_input(in);
    CHECK_EQ(stick().dpad_keys, 0u);
    apply_input({});
    CHECK_EQ(stick().dpad_keys, 0u);
    CHECK(stick().x == 0);
    analog_reset();
}
