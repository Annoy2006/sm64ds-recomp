// I/O registers of the ARM9 (0x04000000 and up). Accesses are routed to the hardware units.
#pragma once

#include <cstdint>

#include "recomp/ops.hpp"

namespace ds::io {

void reset();

// `addr` is aligned to the access size.
uint8_t read8(recomp::Cpu& cpu, uint32_t addr);
uint16_t read16(recomp::Cpu& cpu, uint32_t addr);
uint32_t read32(recomp::Cpu& cpu, uint32_t addr);
void write8(recomp::Cpu& cpu, uint32_t addr, uint8_t value);
void write16(recomp::Cpu& cpu, uint32_t addr, uint16_t value);
void write32(recomp::Cpu& cpu, uint32_t addr, uint32_t value);

}  // namespace ds::io
