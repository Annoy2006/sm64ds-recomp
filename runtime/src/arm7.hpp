// The ARM7, replaced by the runtime (high-level emulation). A NitroSDK game's ARM7 program is Nintendo's
// standard component: it serves the ARM9's requests over PXI (the IPC FIFO) for the touch screen, the
// clock, sound, the save chip and power management, and keeps a few values in shared main RAM up to date.
// Protocol: NitroSDK as seen from the ARM9 (PXI_fifo.c, CARD_request.c, SND_command.c, RTC_internal.c
// in the pokediamond decompilation) and Egg of Time's runtime/pxi.c and snd.c (MIT).
//
// A FIFO word: bits 0-4 tag (subsystem), bit 5 error/flag, bits 6-31 data.
#pragma once

#include <array>
#include <cstdint>
#include <string>

#include "recomp/ops.hpp"

namespace ds {

// What the ARM7 reads from its own hardware: touch screen, the X and Y buttons, the lid.
struct Arm7Input {
    bool touching = false;
    int touch_x = 0, touch_y = 0;  // pixels on the lower screen
    bool button_x = false, button_y = false;
    bool lid_closed = false;
};
extern Arm7Input arm7_input;

// After firmware_boot: the PXI handshake starts, and the ARM7's callbacks count as ready.
void arm7_reset(recomp::Cpu& cpu);
// Each VBlank: the VBlank counter and the X/Y buttons in shared RAM.
void arm7_vblank(recomp::Cpu& cpu);
// Scheduler event kEventArm7: sound alarms.
void arm7_event(recomp::Cpu& cpu);

struct Arm7Stats {
    std::array<uint64_t, 32> words_by_tag{};
    std::array<uint64_t, 64> sound_commands{};
    uint64_t sound_lists = 0, alarm_messages = 0, replies = 0;
};
extern Arm7Stats arm7_stats;
// A few lines on what the game asked the ARM7 for (for the run log).
std::string arm7_summary();

// PXI tag names (NitroSDK PXI_FIFO_TAG_*).
const char* pxi_tag_name(uint32_t tag);

}  // namespace ds
