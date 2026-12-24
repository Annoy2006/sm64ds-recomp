// Fast reads of a VRAM view (memory.hpp) for the renderers. Slots backed by exactly one bank are read
// through a pointer; the others (none or several banks, ORed) take the slow path. The pointers are taken
// again when the VRAM mapping changed (mem.view_generation).
#pragma once

#include <array>
#include <cstdint>

#include "memory.hpp"

namespace ds {

struct ViewReader {
    View view = View::ABg;
    uint32_t mask = 0, size = 0;  // mask: size - 1 if the size is a power of two, else 0
    unsigned shift = 14;
    uint32_t generation = 0;
    bool loaded = false;
    std::array<const uint8_t*, 64> slots{};

    void load(View v) {
        if (loaded && view == v && generation == mem.view_generation) return;
        loaded = true;
        generation = mem.view_generation;
        view = v;
        const ViewInfo& info = view_info(v);
        size = info.size;
        mask = (size & (size - 1)) ? 0 : size - 1;
        shift = info.slot_shift;
        for (uint32_t i = 0; i < (info.size >> shift) && i < slots.size(); ++i) slots[i] = view_pointer(v, i << shift);
    }
    uint32_t wrap(uint32_t off) const { return mask ? off & mask : off % size; }
    uint8_t read8(uint32_t off) const {
        off = wrap(off);
        const uint8_t* p = slots[off >> shift];
        return p ? p[off & ((1u << shift) - 1)] : view_read8(view, off);
    }
    uint16_t read16(uint32_t off) const {
        off = wrap(off) & ~1u;
        const uint8_t* p = slots[off >> shift];
        if (!p) return view_read16(view, off);
        p += off & ((1u << shift) - 1);
        return static_cast<uint16_t>(p[0] | (p[1] << 8));
    }
    // The bytes at `off` through a pointer, when its slot is backed by one bank (else nullptr: read8). For
    // runs that do not cross a slot (8 KiB at least): a tile row, a palette.
    const uint8_t* span(uint32_t off) const {
        off = wrap(off);
        const uint8_t* p = slots[off >> shift];
        return p ? p + (off & ((1u << shift) - 1)) : nullptr;
    }
    uint32_t read32(uint32_t off) const {
        return read16(off & ~3u) | (static_cast<uint32_t>(read16((off & ~3u) + 2)) << 16);
    }
};

}  // namespace ds
