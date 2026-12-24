// The gamepad's right stick turns Super Mario 64 DS's camera, at a speed that follows how far it is pushed.
//
// The game turns its camera with two bits of the player's input record (0x0209f498, see analog.hpp):
// 0x100 and 0x200, which the touchscreen's camera buttons set (dScStage_c::CheckCameraInput) and which
// only the camera (dCamera_c::UpdateDefaultCamera, Mode8DirectionsCamera) and the buttons' pictures on
// the lower screen (dMeter_c::RenderCameraButtons) read, by the tangosdev decomp. In the usual follow
// camera a held bit turns it by 0x400 a frame (0x10000 a turn): 0x100 adds to its angle, which moves the
// camera to its right around Mario, so the view turns left; 0x200 the other way. In the eight-direction
// camera of some rooms a bit steps 45 degrees, again every 20 frames while held.
//
// - In the CheckInput hooks (analog.cpp): with the right stick out of its dead zone the bit for its way
//   is held in record 0 (and pressed when it starts), unless CheckInput took its path for cutscenes,
//   which zeroes every record: before CheckInput the hooks put a mark into the strength of record 3 (no
//   player's outside the four-player game, which the zero path clears, too), after it the mark tells.
// - Around UpdateDefaultCamera (0x02009e70, func_02009e70 in the decomp config): when this frame's turn
//   was the stick's (the turn flag for its way set in the camera's flags, which the camera's Behavior
//   clears every frame, not set before, and not the eight-direction camera), the camera is turned back
//   around its look-at point by the part of the 0x400 step the stick is not pushed: half way, half the
//   speed. The game has checked the walls for the full step; the camera stays between where it was and
//   there. Before the first use the hooks check UpdateDefaultCamera's literal pool for three of its
//   addresses; without them the stick turns at the game's one speed.
//
// Pushed up or down, the right stick moves the camera closer or farther, with the game's own zoom: a
// press of bit 0x8000 (the touchscreen's zoom button, dScStage_c::CheckCameraInput) makes
// daPly_c::UpdateCameraMode step mUseFarCamera (0x715) round near (0), far (1, dCamera_c::ZoomOut,
// refused in some areas) and the view from Mario's eyes (2: the state flag 4, from which
// TryEnterCameraZoomState enters ST_CAMERA_ZOOM; only standing, walking or on a wall, not mega), and
// back to near. The stick makes it a ladder: up is eyes <- near <- far, down is eyes -> near -> far.
// - In the CheckInput hooks: the stick pushed out (more up or down than sideways) asks for one step;
//   it asks again only after it came back to the middle. Not while CheckInput takes its cutscene path.
// - Before UpdateCameraMode (0x020ca940, func_ov002_020ca940 in the decomp config, which runs in the
//   player's update before its state's): the step the player can take is a press of 0x8000, with
//   mUseFarCamera set so that the game's step goes the stick's way (2 for far to near, 1 for near to
//   the eyes). From the eyes, down is the game's own press (ST_CAMERA_ZOOM leaves on it), up nothing;
//   at the far end down is nothing.
// - After it: if the game did not take the press (it returns early before the intro is done or while
//   Mario is not under control), mUseFarCamera goes back. If ZoomOut was refused and the game went to
//   Mario's eyes instead, that is taken back, too: down never goes nearer.
//   Before the first use the hooks check UpdateCameraMode for its literals and its byte fields;
//   without them the stick does not zoom.
#pragma once

#include "recomp/ops.hpp"

#include <cstdint>

namespace ds {

// The right stick's x (-1..1, right positive), from the window every frame.
void set_camera_stick(float x);
float camera_stick();

// The right stick's y (-1..1, up positive), from the window every frame.
void set_camera_stick_y(float y);
float camera_stick_y();

// camera_invert=: off, the stick pushed right turns the view right; on, the other way.
void set_camera_invert(bool on);
bool camera_invert();

// The stick after its dead zone: 0 inside it, +-1 from kCamFull out, in between linear, signed.
inline constexpr float kCamDead = 0.20f, kCamFull = 0.90f;
float camera_shape(float x);

// The input-record bit the stick holds for a shaped x (0 if none).
uint16_t camera_turn_bit(float shaped, bool invert);

// A zoom step: the stick pushed past kZoomOn, more up or down than sideways, after it was back inside
// kZoomOff (armed). Clears armed when it asks.
enum class Zoom : uint8_t { None, Closer, Farther };
inline constexpr float kZoomOn = 0.65f, kZoomOff = 0.35f;
Zoom zoom_flick(float x, float y, bool& armed);

struct CameraStats {
    bool checked = false;  // UpdateDefaultCamera's literal pool was looked at
    bool valid = false;    // ... and holds the expected addresses
    uint64_t held = 0;     // CheckInput runs in which the stick held a turn bit
    uint64_t cutscene = 0; // ... in which it did not, because CheckInput cleared the records
    uint64_t scaled = 0;   // camera turns slowed to the stick
    uint64_t full = 0;     // camera turns at full speed (the stick all the way out)
    bool zoom_checked = false;  // UpdateCameraMode was looked at
    bool zoom_valid = false;    // ... and is as expected
    uint64_t zoom_asked = 0;    // steps the stick asked for
    uint64_t zoom_closer = 0;   // ... taken: closer (far to near, near to Mario's eyes)
    uint64_t zoom_farther = 0;  // ... taken: farther (eyes to near, near to far)
    uint64_t zoom_eyes = 0;     // ... of them into Mario's eyes
    uint64_t zoom_end = 0;      // not taken: already at that end, or Mario cannot look from his eyes now
    uint64_t zoom_refused = 0;  // far refused in this area (and the eyes it went to taken back)
    uint64_t zoom_dropped = 0;  // not taken: a cutscene, Mario not under control, no UpdateCameraMode run
};
const CameraStats& camera_stats();

// Clears the stick, the counts and the hooks' state (not the setting).
void camera_reset();

// From the CheckInput hooks (analog.cpp), once their literal pool check has passed.
void camera_input_before(recomp::Cpu& cpu);
void camera_input_after(recomp::Cpu& cpu);

// The game's values (EU, the decomp config's).
inline constexpr uint16_t kTurnRight = 0x100, kTurnLeft = 0x200;  // input-record bits: camera to its right / left
inline constexpr uint32_t kCamFlagTurnLeft = 0x20, kCamFlagTurnRight = 0x40;  // dCamera_c::mFlags
inline constexpr int kCamTurnStep = 0x400;                                   // per frame, held
inline constexpr uint32_t kCamLookAt = 0x80, kCamPos = 0x8c, kCamAreaMode = 0x140, kCamFlags = 0x154,
                          kCamAngleY = 0x17c;  // offsets in dCamera_c
inline constexpr uint32_t kUpdateDefaultCamera = 0x02009e70, kUpdateDefaultCameraSize = 0x109c;
inline constexpr uint32_t kMode8Directions = 0x0208733c;  // the eight-direction camera's mode record
inline constexpr uint32_t kHoldMode = 0x0208747c;         // another mode record in its pool
inline constexpr uint32_t kCamMarkRecord = 3;             // the record that carries the mark
inline constexpr uint16_t kCamMark = 0x7ec5;              // no strength the game writes (0..0x1000)
// The zoom.
inline constexpr uint16_t kZoomBit = 0x8000;                // input-record bit: the zoom button
inline constexpr uint32_t kUpdateCameraMode = 0x020ca940, kUpdateCameraModeSize = 0x2a0;  // ov002
inline constexpr uint32_t kPlyState = 0x370, kPlyStateFlags = 0x6ce, kPlyMega = 0x703, kPlyNoControl = 0x709,
                          kPlyFarCamera = 0x715;  // offsets in daPly_c
inline constexpr uint16_t kPlyEyesFlag = 4;          // mStateFlags: look from Mario's eyes
inline constexpr uint32_t kStWalk = 0x0211013c, kStWait = 0x02110154, kStOnWall = 0x0211043c,
                          kStCameraZoom = 0x0211064c;  // daPly_c's states (ov002)
inline constexpr uint32_t kActivePlayerSlot = 0x020a0e40;  // u8: whose input record the player reads

}  // namespace ds

// config/overrides.txt
void hle_camera_before(recomp::Cpu& cpu);  // dCamera_c::UpdateDefaultCamera, entry
void hle_camera_after(recomp::Cpu& cpu);   // dCamera_c::UpdateDefaultCamera, return
void hle_zoom_before(recomp::Cpu& cpu);    // daPly_c::UpdateCameraMode, entry
void hle_zoom_after(recomp::Cpu& cpu);     // daPly_c::UpdateCameraMode, return
