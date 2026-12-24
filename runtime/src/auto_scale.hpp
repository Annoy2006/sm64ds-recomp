// Auto resolution on a device too slow for the scale the window size asks for.
//
// Auto draws the 3D frame at the scale nearest to how large the window shows it (frontend_sdl.cpp,
// scale_for). A higher scale costs the game time in two places: it waits at the VBlank for the large
// frame being drawn (HiresStats::wait_ms), and it mixes that frame with the 2D picture
// (gpu2d_hires_compose_ms). Once a second the window gives this what it measured over that second, and
// it keeps a limit for Auto's scale:
// - lowered by one step while the game runs too slowly (under 55 frames a second) and the scale took a
//   noticeable part of its time (over 2 ms a frame): on a slow CPU or graphics card the picture gets
//   coarser and the game keeps its speed;
// - raised by one step again after a calm while (10 seconds at full speed) when the next scale is
//   expected to fit (the time to draw a frame and to mix it grow with the number of pixels). If the game
//   slows down again soon after (within 15 seconds), the next try waits three times as long (up to five
//   minutes): a device at its limit does not keep switching back and forth.
// A slow second not caused by the scale (the game's own code, a window being moved) changes nothing,
// and the first seconds (the graphics card preparing its programs, the game loading) count for nothing.
#pragma once

#include <algorithm>

namespace ds {

struct AutoScaleSample {
    double fps = 60;          // frames shown in that second
    double wait_ms = 0;       // per frame: the game waiting for the large 3D frame
    double compose_ms = 0;    // per frame: mixing it with the 2D picture
    double draw_ms = 0;       // per large frame: drawing it (0: none drawn)
    int scale = 1;            // the scale the frames were drawn at
    int wanted = 1;           // the scale the window size asks for
};

struct AutoScale {
    static constexpr int kMaxLimit = 8;
    int limit = kMaxLimit;  // the largest scale Auto may use now
    int calm = 0;           // seconds since the limit changed
    int wait = 10;          // seconds of calm before a higher one is tried
    bool raised = false;    // the last change was a try upwards
    int seconds = 0;        // samples seen
    static constexpr int kWarmUp = 3;

    void reset() { *this = AutoScale{}; }

    // One second's sample; returns +1 or -1 if the limit changed, else 0.
    int step(const AutoScaleSample& s) {
        if (++seconds <= kWarmUp) return 0;
        ++calm;
        const double cost = s.wait_ms + s.compose_ms;
        if (s.fps < 55 && cost > 2 && s.scale > 1) {
            if (raised && calm <= 15) wait = std::min(wait * 3, 300);
            limit = s.scale - 1;
            calm = 0;
            raised = false;
            return -1;
        }
        if (limit < std::min(s.wanted, kMaxLimit) && s.scale >= limit && calm >= wait && s.fps >= 58) {
            const double grow = static_cast<double>((s.scale + 1) * (s.scale + 1)) / (s.scale * s.scale);
            if (s.draw_ms * grow < 11 && s.compose_ms * grow < 4) {
                ++limit;
                calm = 0;
                raised = true;
                return 1;
            }
        }
        return 0;
    }
};

}  // namespace ds
