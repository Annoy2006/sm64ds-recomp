// Control-flow classification of single ARM and Thumb instructions. The analysis uses it to find a
// function's code, labels and literal pools; the translators use it to decide how a branch is emitted,
// so both always agree.
#pragma once

#include <cstdint>
#include <optional>

namespace rc {

enum class FlowKind {
    Normal,           // continues with the next instruction
    Branch,           // direct branch to `target`
    Call,             // direct call to `target`, continues afterwards
    Return,           // BX LR, MOV PC, LR, POP {..., PC}, LDR PC, [SP], #4
    LocalTable,       // computed jump within the function (ADD PC, PC, Rx / LDR PC, [PC, Rx])
    Indirect,         // jump to a register value that leaves the function
    IndirectCall,     // call through a register (BLX Rx, or MOV LR, PC; BX Rx), continues afterwards
    IndirectCallTo,   // jump through a register right after LR was set to a known address (LDR LR, =X;
                      // BX Rx): a call that continues at `target` (bit 0 set when it is Thumb code)
    ExceptionReturn,  // writes PC and restores CPSR from SPSR
    Undefined,        // cannot be translated
};

struct Flow {
    FlowKind kind = FlowKind::Normal;
    bool conditional = false;
    uint8_t size = 4;
    std::optional<uint32_t> target;   // Branch/Call target (bit 0 set when the target is Thumb code)
    std::optional<uint32_t> literal;  // address of a PC-relative load (literal pool entry)

    bool falls_through() const {
        if (conditional) return true;
        switch (kind) {
            case FlowKind::Normal:
            case FlowKind::Call:
            case FlowKind::IndirectCall: return true;
            default: return false;
        }
    }
};

constexpr uint32_t kArmMovLrPc = 0xE1A0E00F;  // mov lr, pc
constexpr uint16_t kThumbMovLrPc = 0x46FE;    // mov lr, pc

inline uint32_t arm_imm(uint32_t ins) {  // rotated 8-bit immediate of data processing
    const uint32_t imm = ins & 0xFF, rot = ((ins >> 8) & 0xF) * 2;
    return rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
}

inline int32_t sign_extend(uint32_t v, unsigned bits) {
    const uint32_t m = 1u << (bits - 1);
    return static_cast<int32_t>((v ^ m) - m);
}

// --- ARM -----------------------------------------------------------------------------------------------

inline bool arm_is_dp(uint32_t ins) {  // data processing, not multiply/extra load-store/misc space
    if ((ins & 0x0C000000) != 0) return false;
    if (!(ins & 0x02000000)) {
        if ((ins & 0x90) == 0x90) return false;                   // multiply, swap, extra load/store
        if ((ins & 0x01900000) == 0x01000000) return false;       // misc (MRS, MSR, BX, CLZ, QADD, SMLA)
    } else if ((ins & 0x01900000) == 0x01000000) {
        return false;                                              // MSR immediate / undefined
    }
    return true;
}

inline Flow arm_flow(uint32_t addr, uint32_t ins, uint32_t prev) {
    Flow f;
    const uint32_t cond = ins >> 28;
    f.conditional = cond < 0xE;
    const bool after_mov_lr_pc = prev == kArmMovLrPc;

    if (cond == 0xF) {
        f.conditional = false;
        if ((ins & 0x0E000000) == 0x0A000000) {  // BLX imm
            f.kind = FlowKind::Call;
            f.target = (addr + 8 + (sign_extend(ins & 0xFFFFFF, 24) << 2) + ((ins >> 23) & 2)) | 1u;
        } else if ((ins & 0x0D70F000) == 0x0550F000) {  // PLD
            f.kind = FlowKind::Normal;
        } else {
            f.kind = FlowKind::Undefined;
        }
        return f;
    }

    const uint32_t op = (ins >> 25) & 7;
    if (op == 5) {  // B, BL
        f.target = addr + 8 + (sign_extend(ins & 0xFFFFFF, 24) << 2);
        f.kind = (ins & 0x01000000) ? FlowKind::Call : FlowKind::Branch;
        return f;
    }
    if ((ins & 0x0FFFFFF0) == 0x012FFF10) {  // BX
        const uint32_t rm = ins & 0xF;
        f.kind = rm == 14 ? FlowKind::Return : after_mov_lr_pc ? FlowKind::IndirectCall : FlowKind::Indirect;
        return f;
    }
    if ((ins & 0x0FFFFFF0) == 0x012FFF30) {  // BLX reg
        f.kind = FlowKind::IndirectCall;
        return f;
    }
    if (arm_is_dp(ins)) {
        const uint32_t opcode = (ins >> 21) & 0xF, rd = (ins >> 12) & 0xF, rn = (ins >> 16) & 0xF;
        const bool test = opcode >= 8 && opcode <= 11;
        if (rd == 15 && !test) {
            if (ins & 0x00100000) f.kind = FlowKind::ExceptionReturn;
            else if (opcode == 13 && (ins & 0x02000FFF) == 0x0000000E) f.kind = FlowKind::Return;  // mov pc, lr
            else if (opcode != 13 && opcode != 15 && rn == 15) f.kind = FlowKind::LocalTable;
            else f.kind = after_mov_lr_pc ? FlowKind::IndirectCall : FlowKind::Indirect;
        }
        return f;
    }
    if (op == 2 || op == 3) {  // LDR/STR
        if ((ins & 0x02000010) == 0x02000010) {
            f.kind = FlowKind::Undefined;
            return f;
        }
        const bool load = ins & 0x00100000, reg_offset = ins & 0x02000000, pre = ins & 0x01000000;
        const bool writeback = ins & 0x00200000, up = ins & 0x00800000;
        const uint32_t rn = (ins >> 16) & 0xF, rd = (ins >> 12) & 0xF;
        if (load && rn == 15 && !reg_offset && pre && !writeback) {
            const uint32_t off = ins & 0xFFF;
            f.literal = up ? addr + 8 + off : addr + 8 - off;
        }
        if (load && rd == 15) {
            if (rn == 13 && !pre && up && !reg_offset && (ins & 0xFFF) == 4) f.kind = FlowKind::Return;
            else if (rn == 15 && reg_offset) f.kind = FlowKind::LocalTable;
            else f.kind = after_mov_lr_pc ? FlowKind::IndirectCall : FlowKind::Indirect;
        }
        return f;
    }
    if (op == 4) {  // LDM/STM
        const bool load = ins & 0x00100000;
        if (load && (ins & 0x8000)) {
            const uint32_t rn = (ins >> 16) & 0xF;
            if (ins & 0x00400000) f.kind = FlowKind::ExceptionReturn;
            else f.kind = rn == 13 ? FlowKind::Return : FlowKind::Indirect;
        }
        return f;
    }
    if (op == 6) {  // coprocessor load/store: none on the ARM9 of the DS
        f.kind = FlowKind::Undefined;
        return f;
    }
    if (op == 7) {
        if (ins & 0x01000000) return f;                                     // SWI
        if ((ins & 0x10) && ((ins >> 8) & 0xF) == 15) return f;             // MCR/MRC p15
        f.kind = FlowKind::Undefined;
        return f;
    }
    // Multiply, swap, extra load/store, misc: never change control flow (BX/BLX handled above),
    // except loads of PC through LDRD, which compiled code does not do.
    return f;
}

// --- Thumb ---------------------------------------------------------------------------------------------

inline bool thumb_is_bl_prefix(uint16_t ins) { return (ins & 0xF800) == 0xF000; }
inline bool thumb_is_bl_suffix(uint16_t ins) { return (ins & 0xF800) == 0xF800 || (ins & 0xF801) == 0xE800; }

// `next` is the following halfword, needed for the two-halfword BL/BLX; has_next is false at the end of
// the function.
inline Flow thumb_flow(uint32_t addr, uint16_t ins, uint16_t next, bool has_next, uint16_t prev) {
    Flow f;
    f.size = 2;
    const bool after_mov_lr_pc = prev == kThumbMovLrPc;

    if (thumb_is_bl_prefix(ins) && has_next && thumb_is_bl_suffix(next)) {
        f.size = 4;
        f.kind = FlowKind::Call;
        const uint32_t base = addr + 4 + (sign_extend(ins & 0x7FF, 11) << 12);
        const uint32_t t = base + ((next & 0x7FF) << 1);
        f.target = (next & 0xF800) == 0xF800 ? (t | 1u) : (t & ~3u);  // BL stays Thumb, BLX goes to ARM
        return f;
    }
    if (thumb_is_bl_prefix(ins)) return f;  // lone prefix: only sets LR
    if ((ins & 0xF800) == 0xF800 || (ins & 0xF800) == 0xE800) {
        f.kind = (ins & 0xF801) == 0xE801 ? FlowKind::Undefined : FlowKind::IndirectCall;  // lone suffix
        return f;
    }
    if ((ins & 0xF800) == 0xE000) {  // B
        f.kind = FlowKind::Branch;
        f.target = (addr + 4 + (sign_extend(ins & 0x7FF, 11) << 1)) | 1u;
        return f;
    }
    if ((ins & 0xF000) == 0xD000) {
        const uint32_t cond = (ins >> 8) & 0xF;
        if (cond == 0xF) return f;  // SWI
        if (cond == 0xE) {
            f.kind = FlowKind::Undefined;
            return f;
        }
        f.kind = FlowKind::Branch;
        f.conditional = true;
        f.target = (addr + 4 + (sign_extend(ins & 0xFF, 8) << 1)) | 1u;
        return f;
    }
    if ((ins & 0xFC00) == 0x4400) {  // hi register operations
        const uint32_t op = (ins >> 8) & 3;
        const uint32_t rs = ((ins >> 3) & 7) | ((ins >> 3) & 8), rd = (ins & 7) | ((ins >> 4) & 8);
        if (op == 3) {
            if (ins & 0x80) f.kind = FlowKind::IndirectCall;  // BLX
            else f.kind = rs == 14 ? FlowKind::Return : after_mov_lr_pc ? FlowKind::IndirectCall : FlowKind::Indirect;
        } else if (rd == 15 && op == 0) {
            f.kind = FlowKind::LocalTable;  // add pc, rX
        } else if (rd == 15 && op == 2) {
            f.kind = rs == 14 ? FlowKind::Return : after_mov_lr_pc ? FlowKind::IndirectCall : FlowKind::Indirect;
        }
        return f;
    }
    if ((ins & 0xF800) == 0x4800) {  // LDR Rd, [PC, #imm]
        f.literal = ((addr + 4) & ~3u) + ((ins & 0xFF) << 2);
        return f;
    }
    if ((ins & 0xFF00) == 0xBD00) {  // POP {..., PC}
        f.kind = FlowKind::Return;
        return f;
    }
    if ((ins & 0xF000) == 0xB000) {
        const uint32_t sub = (ins >> 8) & 0xF;
        if (sub == 0x0 || sub == 0x4 || sub == 0x5 || sub == 0xC || sub == 0xD) return f;
        f.kind = FlowKind::Undefined;  // includes BKPT (0xBE)
        return f;
    }
    return f;
}

}  // namespace rc
