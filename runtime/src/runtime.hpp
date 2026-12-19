// Runtime-wide pieces: errors that stop the game, and resetting everything.
#pragma once

#include <stdexcept>

#include "hw.hpp"

namespace ds {

// Something the game cannot continue after (an untranslated instruction, a halt nothing can end).
struct Fatal : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void cp15_reset();
// CP15 wait for interrupt / BIOS Halt: waits until IE & IF, then takes the interrupt if allowed.
void halt(recomp::Cpu& cpu);

// Memory, hardware, CPU state: as after power-on and the firmware.
void runtime_reset(recomp::Cpu& cpu, ClockMode mode);

}  // namespace ds
