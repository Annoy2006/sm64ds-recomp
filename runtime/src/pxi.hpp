// IPC between the ARM9 and the ARM7 (IPCSYNC, IPCFIFOCNT, IPCFIFOSEND, IPCFIFORECV). The ARM7 side is
// the runtime's ARM7 emulation, connected through the callbacks.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>

#include "recomp/ops.hpp"

namespace ds {

struct Pxi {
    uint8_t sync_out = 0;  // ARM9 -> ARM7 (IPCSYNC bits 8-11)
    uint8_t sync_in = 0;   // ARM7 -> ARM9 (bits 0-3)
    bool sync_irq = false; // bit 14: IRQ when the ARM7 requests one
    uint16_t fifocnt = 0;  // bits 2, 10, 14, 15 (the rest is computed)
    std::deque<uint32_t> send, recv;
    uint32_t last_recv = 0;

    // ARM7 side: a word the ARM9 sent; IPCSYNC written (bits, IRQ requested).
    std::function<void(recomp::Cpu&, uint32_t)> arm7_receive;
    std::function<void(recomp::Cpu&, uint8_t, bool)> arm7_sync;
};
extern Pxi pxi;

void pxi_reset();
uint16_t pxi_read_sync();
void pxi_write_sync(recomp::Cpu& cpu, uint16_t value);
uint16_t pxi_read_cnt();
void pxi_write_cnt(recomp::Cpu& cpu, uint16_t value);
void pxi_write_send(recomp::Cpu& cpu, uint32_t value);
uint32_t pxi_read_recv(recomp::Cpu& cpu);

// Used by the ARM7 side.
void pxi_arm7_set_sync(recomp::Cpu& cpu, uint8_t bits, bool irq);
void pxi_arm7_send(recomp::Cpu& cpu, uint32_t value);

}  // namespace ds
