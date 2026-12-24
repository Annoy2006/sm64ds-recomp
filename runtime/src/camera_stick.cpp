#include "camera_stick.hpp"

#include "analog.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <algorithm>
#include <cmath>

namespace ds {

namespace {

float stick_x = 0, stick_y = 0;
bool invert = false;
CameraStats stats;

// Between the hooks of one CheckInput run.
bool marked = false;
uint16_t saved_mark_slot = 0;
// The bit the stick held in the last CheckInput run (for "pressed" when it starts), and this frame's turn:
// the bit and how far the stick is pushed (0..1), until the next CheckInput run.
uint16_t last_bit = 0;
uint16_t turn_bit = 0;
float turn_part = 0;
// Around one UpdateDefaultCamera run.
bool watching = false;
uint32_t cam = 0;
uint32_t flags_before = 0;
// The zoom: the stick is back in the middle (armed), the step it asked for in this frame's CheckInput run
// (until UpdateCameraMode takes it or the next run), and around one UpdateCameraMode run.
bool zoom_armed = true;
Zoom zoom_request = Zoom::None;
bool zoom_watching = false;
uint32_t zoom_ply = 0;
Zoom zoom_way = Zoom::None;
uint8_t zoom_far_before = 0, zoom_far_set = 0;
bool zoom_eyes_before = false;

constexpr uint32_t kTurnFlags = kCamFlagTurnLeft | kCamFlagTurnRight;

uint32_t record(uint32_t i) { return kInputRecords + i * 0x18; }

bool check(recomp::Cpu& cpu) {
    if (stats.checked) return stats.valid;
    stats.checked = true;
    bool mode8 = false, hold = false, records = false;
    for (uint32_t a = kUpdateDefaultCamera; a < kUpdateDefaultCamera + kUpdateDefaultCameraSize; a += 4) {
        if (!cpu_readable(a)) break;
        const uint32_t w = recomp::read32(cpu, a);
        mode8 = mode8 || w == kMode8Directions;
        hold = hold || w == kHoldMode;
        records = records || w == kInputRecords;
    }
    stats.valid = mode8 && hold && records;
    log(stats.valid ? "camera: UpdateDefaultCamera is as expected; the right stick turns the camera stepless"
                    : "camera: UpdateDefaultCamera is not as expected; the right stick turns the camera at the game's one speed");
    return stats.valid;
}

// UpdateCameraMode as the hooks know it: the active player's slot and the four states in its literal pool,
// and byte loads and stores of mUseFarCamera, mIsNoControl and mIsMega.
bool zoom_check(recomp::Cpu& cpu) {
    if (stats.zoom_checked) return stats.zoom_valid;
    stats.zoom_checked = true;
    bool slot = false, walk = false, wait = false, wall = false, eyes = false, far = false, control = false,
         mega = false;
    for (uint32_t a = kUpdateCameraMode; a < kUpdateCameraMode + kUpdateCameraModeSize; a += 4) {
        if (!cpu_readable(a)) break;
        const uint32_t w = recomp::read32(cpu, a);
        slot = slot || w == kActivePlayerSlot;
        walk = walk || w == kStWalk;
        wait = wait || w == kStWait;
        wall = wall || w == kStOnWall;
        eyes = eyes || w == kStCameraZoom;
        // ldrb/strb rd, [rn, #imm12], any condition and indexing.
        if ((w & 0x0E400FFFu) == (0x04400000u | kPlyFarCamera)) far = true;
        if ((w & 0x0E400FFFu) == (0x04400000u | kPlyNoControl)) control = true;
        if ((w & 0x0E400FFFu) == (0x04400000u | kPlyMega)) mega = true;
    }
    stats.zoom_valid = slot && walk && wait && wall && eyes && far && control && mega;
    log(stats.zoom_valid ? "camera: UpdateCameraMode is as expected; the right stick up and down zooms"
                         : "camera: UpdateCameraMode is not as expected; the right stick does not zoom");
    return stats.zoom_valid;
}

// The step the stick asks for in this CheckInput run (usable: not the cutscene path).
void zoom_track(bool usable) {
    const Zoom z = zoom_flick(stick_x, stick_y, zoom_armed);
    if (z == Zoom::None) return;
    ++stats.zoom_asked;
    if (usable)
        zoom_request = z;
    else
        ++stats.zoom_dropped;
}

}  // namespace

void set_camera_stick(float x) { stick_x = std::clamp(x, -1.0f, 1.0f); }
float camera_stick() { return stick_x; }
void set_camera_stick_y(float y) { stick_y = std::clamp(y, -1.0f, 1.0f); }
float camera_stick_y() { return stick_y; }

void set_camera_invert(bool on) { invert = on; }
bool camera_invert() { return invert; }

float camera_shape(float x) {
    const float a = std::fabs(x);
    if (!(a > kCamDead)) return 0;
    const float t = std::min(1.0f, (a - kCamDead) / (kCamFull - kCamDead));
    return x < 0 ? -t : t;
}

uint16_t camera_turn_bit(float shaped, bool inverted) {
    if (shaped == 0) return 0;
    // 0x200 turns the camera to its left around Mario, so the view turns right.
    const bool view_right = (shaped > 0) != inverted;
    return view_right ? kTurnLeft : kTurnRight;
}

Zoom zoom_flick(float x, float y, bool& armed) {
    const float ay = std::fabs(y);
    if (ay < kZoomOff) {
        armed = true;
        return Zoom::None;
    }
    if (!armed || ay < kZoomOn || ay <= std::fabs(x)) return Zoom::None;
    armed = false;
    return y > 0 ? Zoom::Closer : Zoom::Farther;
}

const CameraStats& camera_stats() { return stats; }

void camera_reset() {
    stick_x = stick_y = 0;
    stats = {};
    marked = watching = zoom_watching = false;
    zoom_armed = true;
    zoom_request = Zoom::None;
    last_bit = turn_bit = 0;
    turn_part = 0;
}

void camera_input_before(recomp::Cpu& cpu) {
    marked = false;
    if (camera_shape(stick_x) == 0 && !(std::fabs(stick_y) > kCamDead)) return;
    const uint32_t slot = record(kCamMarkRecord) + kInMag;
    saved_mark_slot = recomp::read16(cpu, slot);
    recomp::write16(cpu, slot, kCamMark);
    marked = true;
}

void camera_input_after(recomp::Cpu& cpu) {
    turn_bit = 0;
    turn_part = 0;
    if (zoom_request != Zoom::None) {  // last frame's step: no UpdateCameraMode ran to take it
        ++stats.zoom_dropped;
        zoom_request = Zoom::None;
    }
    if (!marked) {
        last_bit = 0;
        zoom_track(true);  // the stick is in the middle: arms it again
        return;
    }
    marked = false;
    const uint32_t slot = record(kCamMarkRecord) + kInMag;
    if (recomp::read16(cpu, slot) != kCamMark) {
        // CheckInput cleared the records (a cutscene, the intro): the camera is the game's.
        ++stats.cutscene;
        last_bit = 0;
        zoom_track(false);
        return;
    }
    recomp::write16(cpu, slot, saved_mark_slot);
    zoom_track(true);
    const float k = camera_shape(stick_x);
    const uint16_t bit = camera_turn_bit(k, invert);
    if (bit == 0) {
        last_bit = 0;
        return;
    }
    const uint32_t rec = record(0);
    recomp::write16(cpu, rec + 4, static_cast<uint16_t>(recomp::read16(cpu, rec + 4) | bit));  // held
    if (bit != last_bit)
        recomp::write16(cpu, rec + 6, static_cast<uint16_t>(recomp::read16(cpu, rec + 6) | bit));  // pressed
    last_bit = turn_bit = bit;
    turn_part = std::fabs(k);
    ++stats.held;
}

}  // namespace ds

using namespace ds;

void hle_camera_before(recomp::Cpu& cpu) {
    watching = false;
    if (turn_bit == 0 || !check(cpu)) return;
    cam = cpu.r[0];
    if (!cpu_readable(cam) || !cpu_readable(cam + kCamAngleY)) return;
    flags_before = recomp::read32(cpu, cam + kCamFlags);
    watching = true;
}

void hle_camera_after(recomp::Cpu& cpu) {
    if (!watching) return;
    watching = false;
    // This frame's turn was the stick's: the camera's Behavior cleared the turn flags before, the turn set
    // the one for the stick's way (not both, as swinging round behind Mario does), and it is not the
    // eight-direction camera, which keeps its flags and steps by 45 degrees.
    const uint32_t expected = turn_bit == kTurnRight ? kCamFlagTurnRight : kCamFlagTurnLeft;
    if ((flags_before & kTurnFlags) != 0) return;
    if ((recomp::read32(cpu, cam + kCamFlags) & kTurnFlags) != expected) return;
    if (recomp::read32(cpu, cam + kCamAreaMode) == kMode8Directions) return;
    if (turn_part >= 1.0f) {
        ++stats.full;
        return;
    }
    // Back by the part of the step the stick is not pushed, around the look-at point, height unchanged.
    const double sign = turn_bit == kTurnRight ? 1.0 : -1.0;
    const double delta = sign * (static_cast<double>(turn_part) - 1.0) * kCamTurnStep;  // 0x10000 a turn
    const double a = delta * 2.0 * std::acos(-1.0) / 65536.0;
    const int32_t lx = static_cast<int32_t>(recomp::read32(cpu, cam + kCamLookAt));
    const int32_t lz = static_cast<int32_t>(recomp::read32(cpu, cam + kCamLookAt + 8));
    const double dx = static_cast<double>(static_cast<int32_t>(recomp::read32(cpu, cam + kCamPos))) - lx;
    const double dz = static_cast<double>(static_cast<int32_t>(recomp::read32(cpu, cam + kCamPos + 8))) - lz;
    // The game's angles: atan2(dx, dz), 0 along +z, 0x4000 along +x.
    const double nx = dx * std::cos(a) + dz * std::sin(a);
    const double nz = dz * std::cos(a) - dx * std::sin(a);
    recomp::write32(cpu, cam + kCamPos, static_cast<uint32_t>(static_cast<int32_t>(lx + std::llround(nx))));
    recomp::write32(cpu, cam + kCamPos + 8, static_cast<uint32_t>(static_cast<int32_t>(lz + std::llround(nz))));
    const int32_t angle = static_cast<int16_t>(recomp::read16(cpu, cam + kCamAngleY)) + static_cast<int32_t>(std::lround(delta));
    recomp::write16(cpu, cam + kCamAngleY, static_cast<uint16_t>(angle & 0xFFFF));
    ++stats.scaled;
}

void hle_zoom_before(recomp::Cpu& cpu) {
    zoom_watching = false;
    if (zoom_request == Zoom::None) return;
    const Zoom way = zoom_request;
    zoom_request = Zoom::None;
    const uint32_t ply = cpu.r[0];
    const uint8_t slot = recomp::read8(cpu, kActivePlayerSlot);
    if (!zoom_check(cpu) || !cpu_readable(ply) || !cpu_readable(ply + kPlyFarCamera) || slot >= 4 ||
        recomp::read8(cpu, ply + kPlyNoControl) != 0) {
        ++stats.zoom_dropped;
        return;
    }
    const uint8_t far = recomp::read8(cpu, ply + kPlyFarCamera);
    const uint32_t state = recomp::read32(cpu, ply + kPlyState);
    const bool eyes = (recomp::read16(cpu, ply + kPlyStateFlags) & kPlyEyesFlag) != 0 || state == kStCameraZoom;
    uint8_t set = far;
    bool press = false;
    if (way == Zoom::Closer) {
        if (eyes) {
            // as near as it goes
        } else if (far != 0) {
            set = 2;  // the game's step from 2 is to near
            press = true;
        } else if ((state == kStWalk || state == kStWait || state == kStOnWall) &&
                   recomp::read8(cpu, ply + kPlyMega) == 0) {
            set = 1;  // ... from 1 to the eyes, where Mario can look from them
            press = true;
        }
    } else {
        if (eyes) {
            press = true;  // the game's own press: back to near
        } else if (far != 1) {
            set = 0;  // the game's step from 0 is to far
            press = true;
        }
    }
    if (!press) {
        ++stats.zoom_end;
        return;
    }
    recomp::write8(cpu, ply + kPlyFarCamera, set);
    const uint32_t rec = record(slot);
    recomp::write16(cpu, rec + 6, static_cast<uint16_t>(recomp::read16(cpu, rec + 6) | kZoomBit));  // pressed
    zoom_watching = true;
    zoom_ply = ply;
    zoom_way = way;
    zoom_far_before = far;
    zoom_far_set = set;
    zoom_eyes_before = eyes;
}

void hle_zoom_after(recomp::Cpu& cpu) {
    if (!zoom_watching) return;
    zoom_watching = false;
    const uint32_t ply = zoom_ply;
    const uint8_t now = recomp::read8(cpu, ply + kPlyFarCamera);
    if (zoom_far_set != zoom_far_before && now == zoom_far_set) {
        // The game returned before its step: mUseFarCamera as it was.
        recomp::write8(cpu, ply + kPlyFarCamera, zoom_far_before);
        ++stats.zoom_dropped;
        return;
    }
    const uint16_t flags = recomp::read16(cpu, ply + kPlyStateFlags);
    const bool eyes = (flags & kPlyEyesFlag) != 0;
    if (zoom_way == Zoom::Farther && !zoom_eyes_before) {
        if (eyes) {
            // ZoomOut refused here, and the game went on to Mario's eyes: not for down.
            recomp::write16(cpu, ply + kPlyStateFlags, static_cast<uint16_t>(flags & ~kPlyEyesFlag));
            recomp::write8(cpu, ply + kPlyFarCamera, 0);
            ++stats.zoom_refused;
            return;
        }
        if (now != 1) {  // refused, and the game could not go to the eyes either (it buzzes)
            ++stats.zoom_refused;
            return;
        }
    }
    if (zoom_way == Zoom::Closer) {
        ++stats.zoom_closer;
        if (eyes && !zoom_eyes_before) ++stats.zoom_eyes;
    } else {
        ++stats.zoom_farther;
    }
}
