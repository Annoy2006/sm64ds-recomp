// The four ARM9 DMA channels (DMAxSAD/DAD/CNT) and the DMA fill registers. Transfers take no time.

#include "card.hpp"
#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"

namespace ds {

std::array<DmaChannel, 4> dma;
std::array<uint32_t, 4> dma_fill;

namespace {

DmaStart start_of(uint32_t control) { return static_cast<DmaStart>((control >> 27) & 7); }

uint32_t count_of(uint32_t control) {
    const uint32_t n = control & 0x1FFFFF;
    return n ? n : 0x200000;
}

void run(recomp::Cpu& cpu, int n) {
    DmaChannel& ch = dma[n];
    const bool word = ch.control & (1u << 26);
    const int unit = word ? 4 : 2;
    const uint32_t dst_ctl = (ch.control >> 21) & 3, src_ctl = (ch.control >> 23) & 3;
    const int src_step = src_ctl == 0 ? unit : src_ctl == 1 ? -unit : 0;
    const int dst_step = (dst_ctl == 0 || dst_ctl == 3) ? unit : dst_ctl == 1 ? -unit : 0;
    for (uint32_t i = 0; i < ch.count; ++i) {
        if (word) bus_write32(cpu, ch.cur_dst, bus_read32(cpu, ch.cur_src));
        else bus_write16(cpu, ch.cur_dst, bus_read16(cpu, ch.cur_src));
        ch.cur_src += src_step;
        ch.cur_dst += dst_step;
    }
    const DmaStart start = start_of(ch.control);
    if ((ch.control & (1u << 25)) && start != kDmaImmediate) {  // repeat
        ch.count = count_of(ch.control);
        if (dst_ctl == 3) ch.cur_dst = ch.dst;
    } else {
        ch.control &= ~(1u << 31);
    }
    if (ch.control & (1u << 30)) raise_irq(cpu, kIrqDma0 << n);
}

}  // namespace

void dma_reset() {
    dma = {};
    dma_fill = {};
}

void dma_write_control(recomp::Cpu& cpu, int n, uint32_t value) {
    DmaChannel& ch = dma[n];
    const bool enable = !(ch.control & (1u << 31)) && (value & (1u << 31));
    ch.control = value;
    if (!enable) return;
    ch.cur_src = ch.src & ~1u;
    ch.cur_dst = ch.dst & ~1u;
    ch.count = count_of(value);
    switch (start_of(value)) {
        case kDmaImmediate: run(cpu, n); break;
        case kDmaGxFifo: run(cpu, n); break;  // until there is a geometry engine: all at once
        case kDmaCard: card_dma_armed(cpu); break;
        case kDmaDisplayStart:
        case kDmaMainDisplay:
        case kDmaGbaCart: log_once("DMA start mode not supported", (value >> 27) & 7); break;
        default: break;
    }
}

void dma_trigger(recomp::Cpu& cpu, DmaStart start) {
    for (int n = 0; n < 4; ++n)
        if ((dma[n].control & (1u << 31)) && start_of(dma[n].control) == start) run(cpu, n);
}

}  // namespace ds
