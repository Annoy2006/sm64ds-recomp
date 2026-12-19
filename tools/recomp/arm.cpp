// ARM (32-bit) instructions of the ARM946E-S (ARMv5TE) to C++.
//
// Temporaries: t0 result / base, t1 operand / address, t2 loaded value / carry, t3 offset, t4 second word,
// u0 64-bit products.

#include <bit>

#include "emitter.hpp"

namespace rc {

namespace {

using E = Emitter;

const char* const kShiftReg[4] = {"lsl_reg", "lsr_reg", "asr_reg", "ror_reg"};

// Operand 2 of data processing. With want_carry the expression of the shifter carry is returned, or "*"
// when the helper writes cpu.c itself (register-specified shifts).
Shifted operand2(uint32_t addr, uint32_t ins, bool want_carry) {
    if (ins & (1u << 25)) {
        const uint32_t v = arm_imm(ins);
        const bool rotated = (ins >> 8) & 0xF;
        return {hex32(v), rotated ? ((v >> 31) ? "1u" : "0u") : ""};
    }
    const unsigned rm = ins & 0xF, type = (ins >> 5) & 3;
    if (ins & 0x10) {
        // With a register shift amount, PC reads as the instruction address + 12.
        const std::string vm = E::reg(rm, addr + 12), vs = "(" + E::reg((ins >> 8) & 0xF, addr + 12) + " & 0xFFu)";
        if (want_carry) return {"recomp::" + std::string(kShiftReg[type]) + "_c(cpu, " + vm + ", " + vs + ")", "*"};
        return {"recomp::" + std::string(kShiftReg[type]) + "(" + vm + ", " + vs + ")", ""};
    }
    return shift_imm(E::reg(rm, addr + 8), type, (ins >> 7) & 0x1F);
}

void data_processing(E& e, const Insn& in) {
    const uint32_t ins = in.raw, addr = in.addr;
    const uint32_t opcode = (ins >> 21) & 0xF, rn = (ins >> 16) & 0xF, rd = (ins >> 12) & 0xF;
    const bool s = ins & (1u << 20);
    const bool test = opcode >= 8 && opcode <= 11;
    const bool logical = opcode <= 1 || opcode == 8 || opcode == 9 || opcode >= 12;
    const bool restores_cpsr = s && rd == 15 && !test;  // MOVS PC, LR / SUBS PC, LR, #4
    const bool flags = s && !restores_cpsr;
    const bool want_carry = flags && logical;

    const Shifted op2 = operand2(addr, ins, want_carry);
    const bool reg_shift = !(ins & (1u << 25)) && (ins & 0x10);
    const std::string vn = E::reg(rn, addr + (reg_shift ? 12 : 8));

    e.line("t1 = " + op2.value + ";");
    const bool carry_temp = want_carry && !op2.carry.empty() && op2.carry != "*";
    if (carry_temp) e.line("t2 = " + op2.carry + ";");

    std::string result;
    switch (opcode) {
        case 0x0: case 0x8: result = vn + " & t1"; break;
        case 0x1: case 0x9: result = vn + " ^ t1"; break;
        case 0x2: case 0xA: result = flags ? "recomp::subs(cpu, " + vn + ", t1)" : vn + " - t1"; break;
        case 0x3: result = flags ? "recomp::subs(cpu, t1, " + vn + ")" : "t1 - " + vn; break;
        case 0x4: case 0xB: result = flags ? "recomp::adds(cpu, " + vn + ", t1)" : vn + " + t1"; break;
        case 0x5: result = flags ? "recomp::adcs(cpu, " + vn + ", t1)" : vn + " + t1 + cpu.c"; break;
        case 0x6: result = flags ? "recomp::sbcs(cpu, " + vn + ", t1)" : vn + " - t1 - (cpu.c ^ 1u)"; break;
        case 0x7: result = flags ? "recomp::sbcs(cpu, t1, " + vn + ")" : "t1 - " + vn + " - (cpu.c ^ 1u)"; break;
        case 0xC: result = vn + " | t1"; break;
        case 0xD: result = "t1"; break;
        case 0xE: result = vn + " & ~t1"; break;
        default: result = "~t1"; break;
    }
    e.line("t0 = " + result + ";");
    if (flags && logical) {
        e.line("recomp::set_nz(cpu, t0);");
        if (carry_temp) e.line("cpu.c = t2;");
    }
    if (test) return;
    if (rd == 15) e.pc_write(in, "t0");
    else e.line(E::dst(rd) + " = t0;");
}

void msr(E& e, uint32_t ins, const std::string& value) {
    uint32_t mask = 0;
    if (ins & (1u << 16)) mask |= 0x000000FF;
    if (ins & (1u << 17)) mask |= 0x0000FF00;
    if (ins & (1u << 18)) mask |= 0x00FF0000;
    if (ins & (1u << 19)) mask |= 0xFF000000;
    const bool spsr = ins & (1u << 22);
    e.line(std::string("recomp::write_") + (spsr ? "spsr" : "cpsr") + "(cpu, " + value + ", " + hex32(mask) + ");");
}

void multiply(E& e, const Insn& in) {
    const uint32_t ins = in.raw, pc = in.addr + 8;
    const unsigned rd = (ins >> 16) & 0xF, rn = (ins >> 12) & 0xF, rs = (ins >> 8) & 0xF, rm = ins & 0xF;
    std::string expr = E::reg(rm, pc) + " * " + E::reg(rs, pc);
    if (ins & (1u << 21)) expr += " + " + E::reg(rn, pc);
    e.line("t0 = " + expr + ";");
    e.line(E::dst(rd) + " = t0;");
    if (ins & (1u << 20)) e.line("recomp::set_nz(cpu, t0);");  // C is unaffected on ARMv5
}

void multiply_long(E& e, const Insn& in) {
    const uint32_t ins = in.raw, pc = in.addr + 8;
    const unsigned hi = (ins >> 16) & 0xF, lo = (ins >> 12) & 0xF, rs = (ins >> 8) & 0xF, rm = ins & 0xF;
    if (ins & (1u << 22))
        e.line("u0 = (uint64_t)((int64_t)(int32_t)" + E::reg(rm, pc) + " * (int32_t)" + E::reg(rs, pc) + ");");
    else
        e.line("u0 = (uint64_t)" + E::reg(rm, pc) + " * " + E::reg(rs, pc) + ";");
    if (ins & (1u << 21)) e.line("u0 += ((uint64_t)" + E::reg(hi, pc) + " << 32) | " + E::reg(lo, pc) + ";");
    e.line(E::dst(lo) + " = (uint32_t)u0;");
    e.line(E::dst(hi) + " = (uint32_t)(u0 >> 32);");
    if (ins & (1u << 20)) e.line("cpu.n = (uint32_t)(u0 >> 63); cpu.z = u0 == 0;");
}

void swap(E& e, const Insn& in) {
    const uint32_t ins = in.raw, pc = in.addr + 8;
    const unsigned rn = (ins >> 16) & 0xF, rd = (ins >> 12) & 0xF, rm = ins & 0xF;
    e.line("t0 = " + E::reg(rn, pc) + ";");
    e.line("t1 = " + E::reg(rm, pc) + ";");
    if (ins & (1u << 22)) {
        e.line("t2 = recomp::read8(cpu, t0);");
        e.line("recomp::write8(cpu, t0, (uint8_t)t1);");
    } else {
        e.line("t2 = recomp::ldr_rot(cpu, t0);");
        e.line("recomp::write32(cpu, t0, t1);");
    }
    e.line(E::dst(rd) + " = t2;");
}

// LDRH, STRH, LDRSB, LDRSH, LDRD, STRD
void extra_transfer(E& e, const Insn& in) {
    const uint32_t ins = in.raw, addr = in.addr;
    const bool pre = ins & (1u << 24), up = ins & (1u << 23), imm = ins & (1u << 22);
    const bool writeback = !pre || (ins & (1u << 21)), load = ins & (1u << 20);
    const unsigned rn = (ins >> 16) & 0xF, rd = (ins >> 12) & 0xF, sh = (ins >> 5) & 3;
    const std::string sign = up ? " + " : " - ";

    e.line("t0 = " + E::reg(rn, addr + 8) + ";");
    e.line("t3 = " + (imm ? hex32(((ins >> 4) & 0xF0) | (ins & 0xF)) : E::reg(ins & 0xF, addr + 8)) + ";");
    e.line(std::string("t1 = ") + (pre ? "t0" + sign + "t3" : "t0") + ";");
    const std::string wb = E::dst(rn) + " = t0" + sign + "t3;";

    if (load) {
        if (sh == 1) e.line("t2 = recomp::read16(cpu, t1);");
        else if (sh == 2) e.line("t2 = (uint32_t)(int32_t)(int8_t)recomp::read8(cpu, t1);");
        else e.line("t2 = (uint32_t)(int32_t)(int16_t)recomp::read16(cpu, t1);");
        if (writeback) e.line(wb);
        e.line(E::dst(rd) + " = t2;");
    } else if (sh == 1) {
        e.line("recomp::write16(cpu, t1, (uint16_t)" + E::reg(rd, addr + 12) + ");");
        if (writeback) e.line(wb);
    } else if (sh == 2) {  // LDRD
        e.line("t2 = recomp::read32(cpu, t1);");
        e.line("t4 = recomp::read32(cpu, t1 + 4);");
        if (writeback) e.line(wb);
        e.line(E::dst(rd) + " = t2;");
        e.line(E::dst(rd + 1) + " = t4;");
    } else {  // STRD
        e.line("recomp::write32(cpu, t1, " + E::reg(rd, addr + 12) + ");");
        e.line("recomp::write32(cpu, t1 + 4, " + E::reg(rd + 1, addr + 12) + ");");
        if (writeback) e.line(wb);
    }
}

void misc(E& e, const Insn& in) {
    const uint32_t ins = in.raw, addr = in.addr, pc = addr + 8;
    const unsigned rd = (ins >> 12) & 0xF, rm = ins & 0xF;

    if ((ins & 0x0FBF0FFF) == 0x010F0000) {  // MRS
        e.line(E::dst(rd) + std::string(" = recomp::read_") + ((ins & (1u << 22)) ? "spsr" : "cpsr") + "(cpu);");
    } else if ((ins & 0x0FB0FFF0) == 0x0120F000) {  // MSR register
        msr(e, ins, E::reg(rm, pc));
    } else if ((ins & 0x0FFFFFF0) == 0x012FFF10) {  // BX
        e.line("t0 = " + E::reg(rm, pc) + ";");
        e.pc_write(in, "t0");
    } else if ((ins & 0x0FFFFFF0) == 0x012FFF30) {  // BLX register
        e.line("t0 = " + E::reg(rm, pc) + ";");
        e.call_indirect("t0", addr + 4);
    } else if ((ins & 0x0FFF0FF0) == 0x016F0F10) {  // CLZ
        e.line(E::dst(rd) + " = (uint32_t)std::countl_zero(" + E::reg(rm, pc) + ");");
    } else if ((ins & 0x0F900FF0) == 0x01000050) {  // QADD, QSUB, QDADD, QDSUB
        const std::string vm = E::reg(rm, pc), vn = E::reg((ins >> 16) & 0xF, pc);
        switch ((ins >> 21) & 3) {
            case 0: e.line("t0 = recomp::sat_add(cpu, " + vm + ", " + vn + ");"); break;
            case 1: e.line("t0 = recomp::sat_sub(cpu, " + vm + ", " + vn + ");"); break;
            case 2:
                e.line("t1 = recomp::sat_add(cpu, " + vn + ", " + vn + ");");
                e.line("t0 = recomp::sat_add(cpu, " + vm + ", t1);");
                break;
            default:
                e.line("t1 = recomp::sat_add(cpu, " + vn + ", " + vn + ");");
                e.line("t0 = recomp::sat_sub(cpu, " + vm + ", t1);");
                break;
        }
        e.line(E::dst(rd) + " = t0;");
    } else if ((ins & 0x0F900090) == 0x01000080) {  // SMLAxy, SMLAWy, SMULWy, SMLALxy, SMULxy
        const unsigned d = (ins >> 16) & 0xF, n = (ins >> 12) & 0xF, s = (ins >> 8) & 0xF;
        const bool x = ins & (1u << 5), y = ins & (1u << 6);
        const std::string hx = std::string(x ? "recomp::half_hi(" : "recomp::half_lo(") + E::reg(rm, pc) + ")";
        const std::string hy = std::string(y ? "recomp::half_hi(" : "recomp::half_lo(") + E::reg(s, pc) + ")";
        switch ((ins >> 21) & 3) {
            case 0:  // SMLAxy
                e.line("t0 = (uint32_t)(" + hx + " * " + hy + ");");
                e.line(E::dst(d) + " = recomp::add_q(cpu, t0, " + E::reg(n, pc) + ");");
                break;
            case 1:  // SMLAWy / SMULWy
                e.line("t0 = (uint32_t)(((int64_t)(int32_t)" + E::reg(rm, pc) + " * " + hy + ") >> 16);");
                if (x) e.line(E::dst(d) + " = t0;");
                else e.line(E::dst(d) + " = recomp::add_q(cpu, t0, " + E::reg(n, pc) + ");");
                break;
            case 2:  // SMLALxy: RdLo in bits 15:12, RdHi in bits 19:16
                e.line("u0 = (((uint64_t)" + E::reg(d, pc) + " << 32) | " + E::reg(n, pc) + ") + (uint64_t)(int64_t)(" +
                       hx + " * " + hy + ");");
                e.line(E::dst(n) + " = (uint32_t)u0;");
                e.line(E::dst(d) + " = (uint32_t)(u0 >> 32);");
                break;
            default:  // SMULxy
                e.line(E::dst(d) + " = (uint32_t)(" + hx + " * " + hy + ");");
                break;
        }
    } else {
        e.undefined(addr, ins);  // BKPT and unallocated encodings
    }
}

void single_transfer(E& e, const Insn& in) {
    const uint32_t ins = in.raw, addr = in.addr;
    const bool reg_offset = ins & (1u << 25), pre = ins & (1u << 24), up = ins & (1u << 23);
    const bool byte = ins & (1u << 22), writeback = !pre || (ins & (1u << 21)), load = ins & (1u << 20);
    const unsigned rn = (ins >> 16) & 0xF, rd = (ins >> 12) & 0xF;

    // Literal pool load: the value is known at recompile time.
    if (in.flow.literal) {
        const uint32_t lit = *in.flow.literal;
        const Module& m = e.module();
        if (!byte && (lit & 3) == 0 && m.contains(lit, 4)) {
            if (rd == 15) {
                e.line("t0 = " + hex32(m.read32(lit)) + ";");
                e.pc_write(in, "t0");
            } else {
                e.line(E::dst(rd) + " = " + hex32(m.read32(lit)) + ";");
            }
            return;
        }
    }

    const std::string sign = up ? " + " : " - ";
    std::string offset;
    if (reg_offset) offset = shift_imm(E::reg(ins & 0xF, addr + 8), (ins >> 5) & 3, (ins >> 7) & 0x1F).value;
    else offset = hex32(ins & 0xFFF);

    e.line("t0 = " + E::reg(rn, addr + 8) + ";");
    e.line("t3 = " + offset + ";");
    e.line(std::string("t1 = ") + (pre ? "t0" + sign + "t3" : "t0") + ";");
    const std::string wb = E::dst(rn) + " = t0" + sign + "t3;";
    if (load) {
        e.line(std::string("t2 = ") + (byte ? "recomp::read8(cpu, t1)" : "recomp::ldr_rot(cpu, t1)") + ";");
        if (writeback) e.line(wb);
        if (rd == 15) e.pc_write(in, "t2");
        else e.line(E::dst(rd) + " = t2;");
    } else {
        const std::string value = E::reg(rd, addr + 12);
        if (byte) e.line("recomp::write8(cpu, t1, (uint8_t)" + value + ");");
        else e.line("recomp::write32(cpu, t1, " + value + ");");
        if (writeback) e.line(wb);
    }
}

void block_transfer(E& e, const Insn& in) {
    const uint32_t ins = in.raw, addr = in.addr;
    const bool pre = ins & (1u << 24), up = ins & (1u << 23), user = ins & (1u << 22);
    const bool writeback = ins & (1u << 21), load = ins & (1u << 20);
    const unsigned rn = (ins >> 16) & 0xF;
    const uint32_t list = ins & 0xFFFF;
    const uint32_t n = static_cast<uint32_t>(std::popcount(list));

    if (n == 0) {
        e.undefined(addr, ins);
        return;
    }
    // LDM/STM with ^ and no PC loaded: r13 and r14 of the user/system bank, whatever the current mode
    // (used by the SDK's thread switch in the IRQ handler).
    const bool user_bank = user && !(load && (list & 0x8000));
    const int32_t start = up ? (pre ? 4 : 0) : (pre ? -4 * static_cast<int32_t>(n) : -4 * static_cast<int32_t>(n) + 4);
    e.line("t0 = " + E::reg(rn, addr + 8) + ";");
    e.line("t1 = t0" + (start >= 0 ? " + " + dec(static_cast<uint32_t>(start)) : " - " + dec(static_cast<uint32_t>(-start))) +
           ";");
    const std::string wb = E::dst(rn) + " = t0" + (up ? " + " : " - ") + dec(4 * n) + ";";

    uint32_t k = 0;
    if (load) {
        if (writeback) e.line(wb);  // a loaded base register wins over the written-back value
        for (unsigned i = 0; i < 16; ++i) {
            if (!(list & (1u << i))) continue;
            const std::string src = "recomp::read32(cpu, t1 + " + dec(4 * k++) + ")";
            if (i == 15) e.line("t2 = " + src + ";");
            else if (user_bank && i >= 13) e.line("recomp::set_user_reg(cpu, " + dec(i) + ", " + src + ");");
            else e.line(E::dst(i) + " = " + src + ";");
        }
        if (list & 0x8000) {
            if (user) e.exception_return("t2");
            else e.pc_write(in, "t2");
        }
    } else {
        for (unsigned i = 0; i < 16; ++i) {
            if (!(list & (1u << i))) continue;
            const std::string value = i == rn                       ? std::string("t0")
                                      : (user_bank && i >= 13 && i < 15) ? "recomp::user_reg(cpu, " + dec(i) + ")"
                                                                         : E::reg(i, addr + 12);
            e.line("recomp::write32(cpu, t1 + " + dec(4 * k++) + ", " + value + ");");
        }
        if (writeback) e.line(wb);
    }
}

void coprocessor(E& e, const Insn& in) {
    const uint32_t ins = in.raw;
    const unsigned op1 = (ins >> 21) & 7, crn = (ins >> 16) & 0xF, rd = (ins >> 12) & 0xF;
    const unsigned op2 = (ins >> 5) & 7, crm = ins & 0xF;
    const std::string args = dec(op1) + ", " + dec(crn) + ", " + dec(crm) + ", " + dec(op2);
    if (ins & (1u << 20)) {  // MRC
        if (rd == 15) {
            e.line("t0 = recomp::cp15_read(cpu, " + args + ");");
            e.line("cpu.n = t0 >> 31; cpu.z = (t0 >> 30) & 1u; cpu.c = (t0 >> 29) & 1u; cpu.v = (t0 >> 28) & 1u;");
        } else {
            e.line(E::dst(rd) + " = recomp::cp15_read(cpu, " + args + ");");
        }
    } else {
        e.line("recomp::cp15_write(cpu, " + args + ", " + E::reg(rd, in.addr + 12) + ");");
    }
}

}  // namespace

void translate_arm(Emitter& e, const Insn& in) {
    const uint32_t ins = in.raw, addr = in.addr, cond = ins >> 28;

    if (cond == 0xF) {  // unconditional space: BLX imm, PLD
        if (in.flow.kind == FlowKind::Call) e.call(addr, *in.flow.target, addr + 4);
        else if (in.flow.kind != FlowKind::Normal) e.undefined(addr, ins);
        return;
    }

    e.begin_cond(cond);
    switch ((ins >> 25) & 7) {
        case 0:
            if ((ins & 0x90) == 0x90) {
                if ((ins & 0x60) == 0) {
                    if ((ins & 0x0FC000F0) == 0x00000090) multiply(e, in);
                    else if ((ins & 0x0F8000F0) == 0x00800090) multiply_long(e, in);
                    else if ((ins & 0x0FB00FF0) == 0x01000090) swap(e, in);
                    else e.undefined(addr, ins);
                } else {
                    extra_transfer(e, in);
                }
            } else if ((ins & 0x01900000) == 0x01000000) {
                misc(e, in);
            } else {
                data_processing(e, in);
            }
            break;
        case 1:
            if ((ins & 0x01900000) == 0x01000000) {
                if ((ins & 0x0FB0F000) == 0x0320F000) msr(e, ins, hex32(arm_imm(ins)));
                else e.undefined(addr, ins);
            } else {
                data_processing(e, in);
            }
            break;
        case 2:
        case 3:
            if ((ins & 0x02000010) == 0x02000010) e.undefined(addr, ins);
            else single_transfer(e, in);
            break;
        case 4: block_transfer(e, in); break;
        case 5:
            if (in.flow.kind == FlowKind::Call) e.call(addr, *in.flow.target, addr + 4);
            else e.branch(addr, *in.flow.target);
            break;
        case 6: e.undefined(addr, ins); break;
        default:
            if (ins & (1u << 24)) e.line("recomp::swi(cpu, " + dec((ins >> 16) & 0xFF) + ");");
            else if ((ins & 0x10) && ((ins >> 8) & 0xF) == 15) coprocessor(e, in);
            else e.undefined(addr, ins);
            break;
    }
    e.end_cond();
}

}  // namespace rc
