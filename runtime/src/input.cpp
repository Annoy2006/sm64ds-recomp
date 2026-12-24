#include <algorithm>

#include "analog.hpp"
#include "arm7.hpp"
#include "camera_stick.hpp"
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
    StickInput st;
    st.x = std::clamp(s.stick_x, -1.0f, 1.0f);
    st.y = std::clamp(s.stick_y, -1.0f, 1.0f);
    for (int i = 0; i < 4; ++i)
        if (s.stick_dpad[i] && held[kRight + i]) st.dpad_keys |= static_cast<uint16_t>(1u << (kRight + i));
    set_stick(st);
    set_camera_stick(s.camera_x);
    set_camera_stick_y(s.camera_y);
}

}  // namespace ds
