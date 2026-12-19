#include "pxi.hpp"

#include "hw.hpp"

namespace ds {

Pxi pxi;

namespace {

constexpr size_t kFifoSize = 16;
constexpr uint16_t kSendEmptyIrq = 1u << 2, kRecvIrq = 1u << 10, kError = 1u << 14, kEnable = 1u << 15;

}  // namespace

void pxi_reset() {
    auto receive = pxi.arm7_receive;
    auto sync = pxi.arm7_sync;
    pxi = {};
    pxi.arm7_receive = receive;
    pxi.arm7_sync = sync;
}

uint16_t pxi_read_sync() {
    return static_cast<uint16_t>((pxi.sync_in & 0xF) | ((pxi.sync_out & 0xF) << 8) | (pxi.sync_irq ? 0x4000 : 0));
}

void pxi_write_sync(recomp::Cpu& cpu, uint16_t value) {
    pxi.sync_out = (value >> 8) & 0xF;
    pxi.sync_irq = value & 0x4000;
    if (pxi.arm7_sync) pxi.arm7_sync(cpu, pxi.sync_out, (value & 0x2000) != 0);
}

uint16_t pxi_read_cnt() {
    uint16_t v = pxi.fifocnt & (kSendEmptyIrq | kRecvIrq | kError | kEnable);
    if (pxi.send.empty()) v |= 1u << 0;
    if (pxi.send.size() >= kFifoSize) v |= 1u << 1;
    if (pxi.recv.empty()) v |= 1u << 8;
    if (pxi.recv.size() >= kFifoSize) v |= 1u << 9;
    return v;
}

void pxi_write_cnt(recomp::Cpu& cpu, uint16_t value) {
    const uint16_t old = pxi.fifocnt;
    if (value & (1u << 3)) pxi.send.clear();
    pxi.fifocnt = static_cast<uint16_t>((value & (kSendEmptyIrq | kRecvIrq | kEnable)) |
                                        ((value & kError) ? 0 : (old & kError)));  // writing 1 acknowledges
    // Enabling an IRQ whose condition already holds raises it.
    if (!(old & kSendEmptyIrq) && (value & kSendEmptyIrq) && pxi.send.empty()) raise_irq(cpu, kIrqIpcSendEmpty);
    if (!(old & kRecvIrq) && (value & kRecvIrq) && !pxi.recv.empty()) raise_irq(cpu, kIrqIpcRecvNotEmpty);
}

void pxi_write_send(recomp::Cpu& cpu, uint32_t value) {
    if (!(pxi.fifocnt & kEnable)) return;
    if (pxi.send.size() >= kFifoSize) {
        pxi.fifocnt |= kError;
        return;
    }
    pxi.send.push_back(value);
    // The ARM7 side takes words as they come.
    while (!pxi.send.empty() && pxi.arm7_receive) {
        const uint32_t w = pxi.send.front();
        pxi.send.pop_front();
        pxi.arm7_receive(cpu, w);
    }
    if (pxi.send.empty() && (pxi.fifocnt & kSendEmptyIrq)) raise_irq(cpu, kIrqIpcSendEmpty);
}

uint32_t pxi_read_recv(recomp::Cpu& cpu) {
    (void)cpu;
    if (!(pxi.fifocnt & kEnable)) return pxi.recv.empty() ? pxi.last_recv : pxi.recv.front();
    if (pxi.recv.empty()) {
        pxi.fifocnt |= kError;
        return pxi.last_recv;
    }
    pxi.last_recv = pxi.recv.front();
    pxi.recv.pop_front();
    return pxi.last_recv;
}

void pxi_arm7_set_sync(recomp::Cpu& cpu, uint8_t bits, bool irq) {
    pxi.sync_in = bits & 0xF;
    if (irq && pxi.sync_irq) raise_irq(cpu, kIrqIpcSync);
}

void pxi_arm7_send(recomp::Cpu& cpu, uint32_t value) {
    if (pxi.recv.size() >= kFifoSize) return;  // the ARM7 would see "full" and wait
    const bool was_empty = pxi.recv.empty();
    pxi.recv.push_back(value);
    if (was_empty && (pxi.fifocnt & kRecvIrq)) raise_irq(cpu, kIrqIpcRecvNotEmpty);
}

}  // namespace ds
