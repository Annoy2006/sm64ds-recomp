#include "camera_stick.hpp"

#include "analog.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <algorithm>
#include <cmath>

namespace ds {

namespace {

float stick_x = 0;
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

}  // namespace

void set_camera_stick(float x) { stick_x = std::clamp(x, -1.0f, 1.0f); }
float camera_stick() { return stick_x; }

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

const CameraStats& camera_stats() { return stats; }

void camera_reset() {
    stick_x = 0;
    stats = {};
    marked = watching = false;
    last_bit = turn_bit = 0;
    turn_part = 0;
}

void camera_input_before(recomp::Cpu& cpu) {
    marked = false;
    if (camera_shape(stick_x) == 0) return;
    const uint32_t slot = record(kCamMarkRecord) + kInMag;
    saved_mark_slot = recomp::read16(cpu, slot);
    recomp::write16(cpu, slot, kCamMark);
    marked = true;
}

void camera_input_after(recomp::Cpu& cpu) {
    turn_bit = 0;
    turn_part = 0;
    if (!marked) {
        last_bit = 0;
        return;
    }
    marked = false;
    const uint32_t slot = record(kCamMarkRecord) + kInMag;
    if (recomp::read16(cpu, slot) != kCamMark) {
        // CheckInput cleared the records (a cutscene, the intro): the camera is the game's.
        ++stats.cutscene;
        last_bit = 0;
        return;
    }
    recomp::write16(cpu, slot, saved_mark_slot);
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
