// Everything recompiled game code needs: the ARM9 register state, inline helpers for flags,
// shifts and saturation, and the entry points into the runtime (memory, dispatch, BIOS, CP15).
//
// The runtime (or a test harness) defines the functions declared at the bottom.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace recomp {

// ARM9 register state as seen by recompiled code.
struct Cpu {
    uint32_t r[16] = {};
    // Condition flags as separate 0/1 words: cheaper to set and test in generated code than CPSR bits.
    uint32_t n = 0, z = 0, c = 0, v = 0, q = 0;
    // CPSR control bits: mode [4:0], T [5], F [6], I [7]. The flags live in n/z/c/v/q above.
    uint32_t cpsr_ctrl = 0x1F;
    uint32_t spsr = 0;
    // Set by the runtime when an interrupt, a thread switch or the frame pacer needs the game thread.
    // Checked at backward branches (RECOMP_POLL) and in waits.
    uint32_t poll_pending = 0;
};

using GameFunction = void (*)(Cpu&);

// One entry point of a module's function table, sorted by address (generated per module). Overlays
// share addresses, so an overlay entry carries a check: the FNV-1a hash of the check_len bytes at addr
// as the overlay has them. The dispatcher takes the entry whose bytes are in memory right now.
// Resident modules have check_len 0.
struct FunctionEntry {
    uint32_t addr;
    GameFunction fn;
    uint32_t check_len;
    uint32_t check_hash;
};

enum class ModuleKind : uint32_t { Main, Itcm, Dtcm, Overlay, Other };

// A C++ class of the game with a vtable in a module (from the decomp's symbols): its objects point at `vptr`.
struct ClassEntry {
    uint32_t vptr;
    const char* name;
};

// A recompiled code module (generated, one per module).
struct ModuleInfo {
    const char* name;
    ModuleKind kind;
    int overlay_id;  // -1 unless kind == Overlay
    uint32_t base;
    uint32_t size;
    const FunctionEntry* functions;
    size_t function_count;
    const ClassEntry* classes = nullptr;  // sorted by vptr
    size_t class_count = 0;
};

// FNV-1a, 32 bit: the check hash of FunctionEntry.
constexpr uint32_t kFnvOffset = 0x811C9DC5u, kFnvPrime = 0x01000193u;
constexpr uint32_t fnv1a_step(uint32_t h, uint8_t byte) { return (h ^ byte) * kFnvPrime; }

// ---- Memory ----------------------------------------------------------------------------------------
// The runtime keeps page tables over the 4 GiB address space (16 KiB pages). A page that is plain memory
// for an access points at its bytes; everything else (I/O, unmapped space, VRAM pages two banks share) is
// null and goes to the runtime's slow path. Byte writes have their own table: the ARM9 ignores them to
// VRAM, palettes and OAM. Word and halfword accesses use the aligned address, as the ARM9 bus does.
static_assert(std::endian::native == std::endian::little, "the runtime assumes a little-endian host");
constexpr unsigned kPageShift = 14;
constexpr uint32_t kPageMask = (1u << kPageShift) - 1;
constexpr size_t kPageCount = size_t{1} << (32 - kPageShift);
extern uint8_t* page_read[kPageCount];
extern uint8_t* page_write[kPageCount];   // halfword and word writes
extern uint8_t* page_write8[kPageCount];  // byte writes

uint8_t read8_slow(Cpu& cpu, uint32_t addr);
uint16_t read16_slow(Cpu& cpu, uint32_t addr);
uint32_t read32_slow(Cpu& cpu, uint32_t addr);
void write8_slow(Cpu& cpu, uint32_t addr, uint8_t value);
void write16_slow(Cpu& cpu, uint32_t addr, uint16_t value);
void write32_slow(Cpu& cpu, uint32_t addr, uint32_t value);

inline uint8_t read8(Cpu& cpu, uint32_t addr) {
    if (const uint8_t* p = page_read[addr >> kPageShift]) return p[addr & kPageMask];
    return read8_slow(cpu, addr);
}
inline uint16_t read16(Cpu& cpu, uint32_t addr) {
    addr &= ~1u;
    if (const uint8_t* p = page_read[addr >> kPageShift]) {
        uint16_t v;
        std::memcpy(&v, p + (addr & kPageMask), 2);
        return v;
    }
    return read16_slow(cpu, addr);
}
inline uint32_t read32(Cpu& cpu, uint32_t addr) {
    addr &= ~3u;
    if (const uint8_t* p = page_read[addr >> kPageShift]) {
        uint32_t v;
        std::memcpy(&v, p + (addr & kPageMask), 4);
        return v;
    }
    return read32_slow(cpu, addr);
}
inline void write8(Cpu& cpu, uint32_t addr, uint8_t value) {
    if (uint8_t* p = page_write8[addr >> kPageShift]) p[addr & kPageMask] = value;
    else write8_slow(cpu, addr, value);
}
inline void write16(Cpu& cpu, uint32_t addr, uint16_t value) {
    addr &= ~1u;
    if (uint8_t* p = page_write[addr >> kPageShift]) std::memcpy(p + (addr & kPageMask), &value, 2);
    else write16_slow(cpu, addr, value);
}
inline void write32(Cpu& cpu, uint32_t addr, uint32_t value) {
    addr &= ~3u;
    if (uint8_t* p = page_write[addr >> kPageShift]) std::memcpy(p + (addr & kPageMask), &value, 4);
    else write32_slow(cpu, addr, value);
}

// ---- Control flow that leaves the statically known call graph --------------------------------------
// Indirect call (BLX reg, function pointers). Bit 0 of target selects Thumb.
void call(Cpu& cpu, uint32_t target);
// Indirect jump that leaves the current function (BX reg to a non-return, tail calls through pointers).
// The generated code returns right after it.
void jump(Cpu& cpu, uint32_t target);
// Data processing with S and PC as destination (SUBS PC, LR, #4), or LDM {..., PC}^.
void exception_return(Cpu& cpu, uint32_t target);
void poll(Cpu& cpu);
void swi(Cpu& cpu, uint32_t number);
// An instruction the recompiler could not translate. Does not return.
[[noreturn]] void undefined(Cpu& cpu, uint32_t addr, uint32_t instr);

// ---- Status registers and CP15 -----------------------------------------------------------------------
// r13/r14 of the user/system bank (LDM/STM with ^), whatever the current mode.
uint32_t user_reg(Cpu& cpu, unsigned r);
void set_user_reg(Cpu& cpu, unsigned r, uint32_t value);
uint32_t read_cpsr(Cpu& cpu);
void write_cpsr(Cpu& cpu, uint32_t value, uint32_t mask);
uint32_t read_spsr(Cpu& cpu);
void write_spsr(Cpu& cpu, uint32_t value, uint32_t mask);
uint32_t cp15_read(Cpu& cpu, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2);
void cp15_write(Cpu& cpu, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2, uint32_t value);

// ---- Inline helpers used by generated code -------------------------------------------------------------

// ARMv5 LDR from an unaligned address returns the aligned word rotated right by 8 * (addr & 3).
inline uint32_t ldr_rot(Cpu& cpu, uint32_t addr) {
    return std::rotr(read32(cpu, addr & ~3u), static_cast<int>((addr & 3u) * 8));
}

inline void set_nz(Cpu& cpu, uint32_t result) {
    cpu.n = result >> 31;
    cpu.z = result == 0;
}

inline uint32_t adds(Cpu& cpu, uint32_t a, uint32_t b) {
    const uint32_t r = a + b;
    cpu.c = r < a;
    cpu.v = ((a ^ r) & (b ^ r)) >> 31;
    set_nz(cpu, r);
    return r;
}

inline uint32_t adcs(Cpu& cpu, uint32_t a, uint32_t b) {
    const uint64_t sum = uint64_t{a} + b + cpu.c;
    const uint32_t r = static_cast<uint32_t>(sum);
    cpu.c = static_cast<uint32_t>(sum >> 32);
    cpu.v = ((a ^ r) & (b ^ r)) >> 31;
    set_nz(cpu, r);
    return r;
}

inline uint32_t subs(Cpu& cpu, uint32_t a, uint32_t b) {
    const uint32_t r = a - b;
    cpu.c = a >= b;
    cpu.v = ((a ^ b) & (a ^ r)) >> 31;
    set_nz(cpu, r);
    return r;
}

inline uint32_t sbcs(Cpu& cpu, uint32_t a, uint32_t b) {
    const uint32_t borrow = cpu.c ^ 1u;
    const uint32_t r = a - b - borrow;
    cpu.c = uint64_t{a} >= uint64_t{b} + borrow;
    cpu.v = ((a ^ b) & (a ^ r)) >> 31;
    set_nz(cpu, r);
    return r;
}

// Shifts by a register amount (already masked to 0..255), without carry out.
inline uint32_t lsl_reg(uint32_t v, uint32_t a) { return a >= 32 ? 0 : v << a; }
inline uint32_t lsr_reg(uint32_t v, uint32_t a) { return a >= 32 ? 0 : v >> a; }
inline uint32_t asr_reg(uint32_t v, uint32_t a) {
    return static_cast<uint32_t>(static_cast<int32_t>(v) >> (a >= 32 ? 31 : a));
}
inline uint32_t ror_reg(uint32_t v, uint32_t a) { return std::rotr(v, static_cast<int>(a & 31)); }

// The same with carry out into cpu.c; an amount of 0 leaves the carry unchanged.
inline uint32_t lsl_reg_c(Cpu& cpu, uint32_t v, uint32_t a) {
    if (a == 0) return v;
    if (a < 32) {
        cpu.c = (v >> (32 - a)) & 1u;
        return v << a;
    }
    cpu.c = a == 32 ? (v & 1u) : 0u;
    return 0;
}
inline uint32_t lsr_reg_c(Cpu& cpu, uint32_t v, uint32_t a) {
    if (a == 0) return v;
    if (a < 32) {
        cpu.c = (v >> (a - 1)) & 1u;
        return v >> a;
    }
    cpu.c = a == 32 ? (v >> 31) : 0u;
    return 0;
}
inline uint32_t asr_reg_c(Cpu& cpu, uint32_t v, uint32_t a) {
    if (a == 0) return v;
    if (a < 32) {
        cpu.c = (v >> (a - 1)) & 1u;
        return static_cast<uint32_t>(static_cast<int32_t>(v) >> a);
    }
    cpu.c = v >> 31;
    return static_cast<uint32_t>(static_cast<int32_t>(v) >> 31);
}
inline uint32_t ror_reg_c(Cpu& cpu, uint32_t v, uint32_t a) {
    if (a == 0) return v;
    a &= 31;
    if (a == 0) {
        cpu.c = v >> 31;
        return v;
    }
    cpu.c = (v >> (a - 1)) & 1u;
    return std::rotr(v, static_cast<int>(a));
}

// Saturating arithmetic (QADD family); sets Q on saturation.
inline uint32_t sat_add(Cpu& cpu, uint32_t a, uint32_t b) {
    const int64_t s = int64_t{static_cast<int32_t>(a)} + static_cast<int32_t>(b);
    if (s > INT32_MAX) { cpu.q = 1; return 0x7FFFFFFFu; }
    if (s < INT32_MIN) { cpu.q = 1; return 0x80000000u; }
    return static_cast<uint32_t>(s);
}
inline uint32_t sat_sub(Cpu& cpu, uint32_t a, uint32_t b) {
    const int64_t s = int64_t{static_cast<int32_t>(a)} - static_cast<int32_t>(b);
    if (s > INT32_MAX) { cpu.q = 1; return 0x7FFFFFFFu; }
    if (s < INT32_MIN) { cpu.q = 1; return 0x80000000u; }
    return static_cast<uint32_t>(s);
}
// Plain addition that sets Q on signed overflow (SMLAxy, SMLAWy).
inline uint32_t add_q(Cpu& cpu, uint32_t a, uint32_t b) {
    const uint32_t r = a + b;
    if (((a ^ r) & (b ^ r)) >> 31) cpu.q = 1;
    return r;
}

inline int32_t half_lo(uint32_t v) { return static_cast<int16_t>(v & 0xFFFF); }
inline int32_t half_hi(uint32_t v) { return static_cast<int16_t>(v >> 16); }

// ---- Trace -------------------------------------------------------------------------------------------
// The last game functions entered (a ring), for the report when the game stops or fails: which code ran.
struct TraceEntry {
    const char* module;
    uint32_t addr;
};
constexpr uint32_t kTraceSize = 64;
inline TraceEntry trace_ring[kTraceSize];
inline uint32_t trace_pos = 0;

}  // namespace recomp

#define RECOMP_ENTER(module_name, addr) (recomp::trace_ring[recomp::trace_pos++ % recomp::kTraceSize] = {module_name, addr})

// poll_pending is also set from the runtime's timer thread, hence the atomic (relaxed: a plain load).
#define RECOMP_POLL(cpu)                                                                                 \
    do {                                                                                                 \
        if (std::atomic_ref<uint32_t>((cpu).poll_pending).load(std::memory_order_relaxed)) recomp::poll(cpu); \
    } while (0)
