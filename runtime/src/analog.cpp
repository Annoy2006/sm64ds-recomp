#include "analog.hpp"

#include "camera_stick.hpp"

#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ds {

namespace {

StickInput current;
bool enabled = true;
AnalogStats stats;

// Between the hooks of one CheckInput run.
bool injecting = false;
uint32_t saved_touch = 0;
uint16_t saved_held = 0, saved_pressed = 0;
// For the map: the record's touch came from the stick (until the next CheckInput run says otherwise).
bool hide_from_map = false;
bool map_restore = false;
uint8_t map_saved_touching = 0;

bool check(recomp::Cpu& cpu) {
    if (stats.checked) return stats.valid;
    stats.checked = true;
    stats.valid = cpu_readable(kCheckInputPool) && recomp::read32(cpu, kCheckInputPool) == kInputRecords &&
                  recomp::read32(cpu, kCheckInputPool + 0xc) == kPadWords &&
                  recomp::read32(cpu, kCheckInputPool + 0x10) == kTouchInfo;
    if (stats.valid) {
        log(enabled ? "analog: CheckInput uses the expected input records; the left stick steers stepless, the right turns the camera"
                    : "analog: CheckInput uses the expected input records; the right stick turns the camera");
    } else {
        char buf[96];
        std::snprintf(buf, sizeof buf, "analog: CheckInput's literal pool is not as expected (%08x); the stick stays the D-pad",
                      cpu_readable(kCheckInputPool) ? recomp::read32(cpu, kCheckInputPool) : 0u);
        log(buf);
    }
    return stats.valid;
}

int16_t fx12(float v) { return static_cast<int16_t>(std::lround(std::clamp(v, -1.0f, 1.0f) * 4096.0f)); }

}  // namespace

void set_stick(const StickInput& s) { current = s; }
const StickInput& stick() { return current; }

void set_analog_enabled(bool on) { enabled = on; }
bool analog_enabled() { return enabled; }

void stick_shape(float x, float y, float& out_x, float& out_y) {
    out_x = out_y = 0;
    const float r = std::hypot(x, y);
    if (!(r > kStickDead)) return;
    const float t = std::min(1.0f, (r - kStickDead) / (kStickFull - kStickDead));
    out_x = x / r * t;
    out_y = y / r * t;
}

StickValues stick_values(float x, float y) {
    StickValues v;
    const float r = std::min(1.0f, std::hypot(x, y));
    v.mag = fx12(r);
    v.nx = fx12(x);
    v.ny = fx12(y);
    if (r > 0) {
        const double a = std::atan2(static_cast<double>(x), static_cast<double>(y)) * 32768.0 / std::acos(-1.0);
        v.ang = static_cast<int16_t>(static_cast<uint16_t>(static_cast<int32_t>(std::lround(a)) & 0xFFFF));
    }
    return v;
}

const AnalogStats& analog_stats() { return stats; }

bool analog_live() { return enabled && stats.valid && stats.calls > 0 && display.frames - stats.last_call_frame <= 2; }

void analog_reset() {
    current = {};
    stats = {};
    injecting = hide_from_map = map_restore = false;
}

}  // namespace ds

using namespace ds;

void hle_input_before(recomp::Cpu& cpu) {
    injecting = false;
    if (!check(cpu)) return;
    camera_input_before(cpu);  // the right stick (camera_stick.hpp), whatever the left does
    if (!enabled) return;
    ++stats.calls;
    stats.last_call_frame = display.frames;
    float x, y;
    stick_shape(current.x, current.y, x, y);
    if (x == 0 && y == 0) return;
    if (recomp::read8(cpu, kTouchInfo) != 0) return;  // the stylus is down: it steers
    saved_touch = recomp::read32(cpu, kTouchInfo);
    saved_held = recomp::read16(cpu, kPadWords);
    saved_pressed = recomp::read16(cpu, kPadWords + 2);
    const uint16_t hide = current.dpad_keys & 0xF0;
    recomp::write16(cpu, kPadWords, saved_held & static_cast<uint16_t>(~hide));
    recomp::write16(cpu, kPadWords + 2, saved_pressed & static_cast<uint16_t>(~hide));
    // The touch stick: its centre where the hooks keep it, the stylus where the stick points.
    const int radius = stick_radius(recomp::read8(cpu, kInputRecords + kInMode));
    recomp::write8(cpu, kInputRecords + kInTx, kStickCentreX);
    recomp::write8(cpu, kInputRecords + kInTy, kStickCentreY);
    const int px = kStickCentreX + static_cast<int>(std::lround(x * radius));
    const int py = kStickCentreY + static_cast<int>(std::lround(y * radius));
    recomp::write8(cpu, kTouchInfo + 0, 1);  // held
    recomp::write8(cpu, kTouchInfo + 1, 0);  // edge: not just put down (no start delay of its own)
    recomp::write8(cpu, kTouchInfo + 2, static_cast<uint8_t>(px));
    recomp::write8(cpu, kTouchInfo + 3, static_cast<uint8_t>(py));
    injecting = true;
}

void hle_input_after(recomp::Cpu& cpu) {
    if (stats.valid) camera_input_after(cpu);
    if (!injecting) {
        // CheckInput ran without the stick: whatever the record says now is the game's own.
        if (stats.valid) hide_from_map = false;
        return;
    }
    injecting = false;
    recomp::write32(cpu, kTouchInfo, saved_touch);
    recomp::write16(cpu, kPadWords, saved_held);
    recomp::write16(cpu, kPadWords + 2, saved_pressed);
    hide_from_map = recomp::read8(cpu, kInputRecords + kInTouching) != 0;
    if (!hide_from_map) return;  // the game did not take touch input now (a cutscene, a script)
    ++stats.frames;
    // The game's own stick math ran when the centre is still where the hooks put it; in its start delay
    // the centre follows the stylus and the strength stays 0.
    if (recomp::read8(cpu, kInputRecords + kInTx) != kStickCentreX || recomp::read8(cpu, kInputRecords + kInTy) != kStickCentreY)
        return;
    float x, y;
    stick_shape(current.x, current.y, x, y);
    const StickValues v = stick_values(x, y);
    recomp::write16(cpu, kInputRecords + kInMag, static_cast<uint16_t>(v.mag));
    recomp::write16(cpu, kInputRecords + kInNx, static_cast<uint16_t>(v.nx));
    recomp::write16(cpu, kInputRecords + kInNy, static_cast<uint16_t>(v.ny));
    recomp::write16(cpu, kInputRecords + kInAng, static_cast<uint16_t>(v.ang));
    ++stats.precise;
}

void hle_map_before(recomp::Cpu& cpu) {
    map_restore = false;
    if (!hide_from_map) return;
    map_saved_touching = recomp::read8(cpu, kInputRecords + kInTouching);
    if (map_saved_touching == 0) return;
    recomp::write8(cpu, kInputRecords + kInTouching, 0);
    map_restore = true;
    ++stats.map_hidden;
}

void hle_map_after(recomp::Cpu& cpu) {
    if (!map_restore) return;
    map_restore = false;
    recomp::write8(cpu, kInputRecords + kInTouching, map_saved_touching);
}
