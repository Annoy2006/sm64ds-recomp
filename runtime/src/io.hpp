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

// Registers kept as written (2D engines, POWCNT1, ...), by offset from 0x04000000: for the renderer.
uint16_t reg16(uint32_t off);
uint32_t reg32(uint32_t off);
// Changes such a register as the hardware does on its own (display capture clears its enable bit).
void set_reg32(uint32_t off, uint32_t value);

}  // namespace ds::io
