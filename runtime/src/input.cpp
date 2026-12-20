#include <algorithm>

#include "arm7.hpp"
#include "frontend.hpp"
#include "gpu2d.hpp"
#include "hw.hpp"

namespace ds {

void apply_input(const InputState& s) {
    std::array<bool, kButtonCount> held = s.held;
    if (held[kLeft] && held[kRight]) held[kLeft] = held[kRight] = false;
    if (held[kUp] && held[kDown]) held[kUp] = held[kDown] = false;
    // KEYINPUT bits 0-9 are the buttons in enum order (A B Select Start Right Left Up Down R L), 0 = pressed.
    uint16_t keys = 0x03FF;
    for (int b = kButtonA; b <= kButtonL; ++b)
        if (held[b]) keys &= static_cast<uint16_t>(~(1u << b));
    keypad.keyinput = keys;
    arm7_input.button_x = held[kButtonX];
    arm7_input.button_y = held[kButtonY];
    arm7_input.touching = s.touching;
    arm7_input.touch_x = std::clamp(s.touch_x, 0, kScreenWidth - 1);
    arm7_input.touch_y = std::clamp(s.touch_y, 0, kScreenHeight - 1);
}

}  // namespace ds
