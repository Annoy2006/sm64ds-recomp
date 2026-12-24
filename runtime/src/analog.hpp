// The gamepad's left stick as Super Mario 64 DS's analog input, stepless in direction and strength.
//
// The game has two ways to steer Mario (dScStage_c::CheckInput, 0x0202c2ac in the decomp; its input record
// for each player at 0x0209f498, 0x18 bytes): the D-pad, eight directions at full strength with the run
// button Y for running, and the touchscreen as a stick, where the stylus's distance from where it went
// down gives the strength (0..0x1000) and its direction the angle. With the touch stick the record's
// "touching" byte is 1 and Mario's speed follows the strength (daPly_c::ScaleByStickMag and others).
//
// The hooks (config/overrides.txt) make the left stick that touch stick:
// - before CheckInput: the stylus is put down where the stick points (gTouchInfo at 0x020a0de8), the
//   touch stick's centre at (128, 96), and the D-pad bits that only the stick pressed are hidden (the
//   pad words at 0x020a0e58), so the game takes its own touch path with its own checks (cutscenes,
//   scripts, the delay after a message, the controller mode);
// - after CheckInput: the stylus and the pad words are back as they were; where the game took the touch
//   stick, strength, direction and angle are set again from the stick at full precision (the game works
//   in whole pixels of a 36-pixel circle);
// - around the map's Behavior (Minimap::Behavior, ov002): the map sees no touch, so it draws no touch
//   circle on the lower screen.
// The same hooks let the right stick turn the camera (camera_stick.hpp), with analog= on or off.
// A real touch (mouse, touchscreen) goes first: then the stick does nothing here. Before the first use the
// hooks check that CheckInput's literal pool holds the three addresses (the EU ROM the decomp config
// fits); otherwise the stick stays the D-pad the window makes of it.
#pragma once

#include "recomp/ops.hpp"

#include <cstdint>

namespace ds {

// The left stick, from the window every frame.
struct StickInput {
    float x = 0, y = 0;         // -1..1 each, x right, y down (as gamepads report it)
    uint16_t dpad_keys = 0;     // KEYINPUT bits 4-7 (Right Left Up Down) that only the stick pressed
};
void set_stick(const StickInput& s);
const StickInput& stick();

// The setting (analog=): on, the stick is the touch stick where the game takes it; off, only the D-pad.
void set_analog_enabled(bool on);
bool analog_enabled();

// The stick after the dead zone: length 0 inside it, 1 from kStickFull out, in between linear.
inline constexpr float kStickDead = 0.12f, kStickFull = 0.90f;
void stick_shape(float x, float y, float& out_x, float& out_y);

// What the game's record gets from a shaped stick (x, y): strength, the vector, the angle (0x10000 a turn,
// 0 down, 0x4000 right, as the game's cstd::atan2(dx, dy)).
struct StickValues {
    int16_t mag = 0, nx = 0, ny = 0;
    int16_t ang = 0;
};
StickValues stick_values(float x, float y);

struct AnalogStats {
    bool checked = false;      // the literal pool was looked at
    bool valid = false;        // it holds the expected addresses
    uint64_t calls = 0;        // CheckInput runs seen
    uint64_t frames = 0;       // runs in which the game took the stick as its touch stick
    uint64_t precise = 0;      // ... and its values were set at full precision (not in the game's start delay)
    uint64_t map_hidden = 0;   // map runs that saw no touch because of it
    uint64_t last_call_frame = 0;  // display frame of the last CheckInput run
};
const AnalogStats& analog_stats();
// Whether CheckInput ran in the last frames with the hooks working: then the game takes the stick as its
// analog input, and the window does not add the run button at the stick's edge.
bool analog_live();
// Clears the stick, the counts and the hooks' state (not the setting).
void analog_reset();

// The addresses (EU, the decomp config's).
inline constexpr uint32_t kInputRecords = 0x0209f498;  // ControllerInput[4], 0x18 bytes each
inline constexpr uint32_t kPadWords = 0x020a0e58;      // PadData[4]: held, pressed
inline constexpr uint32_t kTouchInfo = 0x020a0de8;     // TouchInfo[4]: held, edge, x, y
inline constexpr uint32_t kCheckInputPool = 0x0202c810;  // its literal pool: records; +0xc pad words; +0x10 touch
// Offsets in a ControllerInput.
inline constexpr uint32_t kInDx = 0x00, kInDy = 0x02, kInMag = 0x08, kInNx = 0x0a, kInNy = 0x0c, kInAng = 0x0e,
                          kInTx = 0x10, kInTy = 0x11, kInTouching = 0x14, kInMode = 0x16;
// The touch stick's centre the hooks use, and its radius in pixels (0x30 in the "dual hand" mode 2).
inline constexpr int kStickCentreX = 128, kStickCentreY = 96;
inline int stick_radius(int mode) { return mode == 2 ? 0x30 : 0x24; }

}  // namespace ds

// config/overrides.txt
void hle_input_before(recomp::Cpu& cpu);  // dScStage_c::CheckInput, entry
void hle_input_after(recomp::Cpu& cpu);   // dScStage_c::CheckInput, return
void hle_map_before(recomp::Cpu& cpu);    // Minimap::Behavior, entry
void hle_map_after(recomp::Cpu& cpu);     // Minimap::Behavior, return
