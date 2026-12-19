// Thumb (16-bit) instructions of the ARM946E-S (ARMv5TE) to C++. Same temporaries as arm.cpp.

#include <bit>

#include "emitter.hpp"

namespace rc {

namespace {

using E = Emitter;

std::string R(unsigned r) { return E::dst(r); }

void shift_immediate(E& e, uint16_t ins) {
    const unsigned type = (ins >> 11) & 3, amount = (ins >> 6) & 0x1F, rs = (ins >> 3) & 7, rd = ins & 7;
    const Shifted sh = shift_imm(R(rs), type, amount);
    e.line("t1 = " + sh.value + ";");
    if (!sh.carry.empty()) e.line("t2 = " + sh.carry + ";");
    e.line(R(rd) + " = t1;");
    e.line("recomp::set_nz(cpu, t1);");
    if (!sh.carry.empty()) e.line("cpu.c = t2;");
}

void add_sub(E& e, uint16_t ins) {
    const unsigned rd = ins & 7, rs = (ins >> 3) & 7, rn = (ins >> 6) & 7;
    const std::string operand = (ins & (1u << 10)) ? hex32(rn) : R(rn);
    const char* fn = (ins & (1u << 9)) ? "subs" : "adds";
    e.line(R(rd) + " = recomp::" + fn + "(cpu, " + R(rs) + ", " + operand + ");");
}

void immediate_op(E& e, uint16_t ins) {
    const unsigned rd = (ins >> 8) & 7;
    const std::string imm = hex32(ins & 0xFF);
    switch ((ins >> 11) & 3) {
        case 0:
            e.line(R(rd) + " = " + imm + ";");
            e.line("recomp::set_nz(cpu, " + imm + ");");
            break;
        case 1: e.line("(void)recomp::subs(cpu, " + R(rd) + ", " + imm + ");"); break;
        case 2: e.line(R(rd) + " = recomp::adds(cpu, " + R(rd) + ", " + imm + ");"); break;
        default: e.line(R(rd) + " = recomp::subs(cpu, " + R(rd) + ", " + imm + ");"); break;
    }
}

void alu(E& e, uint16_t ins) {
    const unsigned rs = (ins >> 3) & 7, rd = ins & 7;
    const std::string d = R(rd), s = R(rs), amount = "(" + s + " & 0xFFu)";
    auto logic = [&](const std::string& expr) {
        e.line(d + " = " + expr + ";");
        e.line("recomp::set_nz(cpu, " + d + ");");
    };
    switch ((ins >> 6) & 0xF) {
        case 0x0: logic(d + " & " + s); break;
        case 0x1: logic(d + " ^ " + s); break;
        case 0x2: logic("recomp::lsl_reg_c(cpu, " + d + ", " + amount + ")"); break;
        case 0x3: logic("recomp::lsr_reg_c(cpu, " + d + ", " + amount + ")"); break;
        case 0x4: logic("recomp::asr_reg_c(cpu, " + d + ", " + amount + ")"); break;
        case 0x5: e.line(d + " = recomp::adcs(cpu, " + d + ", " + s + ");"); break;
        case 0x6: e.line(d + " = recomp::sbcs(cpu, " + d + ", " + s + ");"); break;
        case 0x7: logic("recomp::ror_reg_c(cpu, " + d + ", " + amount + ")"); break;
        case 0x8: e.line("recomp::set_nz(cpu, " + d + " & " + s + ");"); break;
        case 0x9: e.line(d + " = recomp::subs(cpu, 0u, " + s + ");"); break;
        case 0xA: e.line("(void)recomp::subs(cpu, " + d + ", " + s + ");"); break;
        case 0xB: e.line("(void)recomp::adds(cpu, " + d + ", " + s + ");"); break;
        case 0xC: logic(d + " | " + s); break;
        case 0xD: logic(d + " * " + s); break;  // C is unaffected on ARMv5
        case 0xE: logic(d + " & ~" + s); break;
        default: logic("~" + s); break;
    }
}

void hi_register(E& e, const Insn& in) {
    const uint16_t ins = in.raw & 0xFFFF;
    const uint32_t pc = in.addr + 4;
    const unsigned rs = ((ins >> 3) & 7) | ((ins >> 3) & 8), rd = (ins & 7) | ((ins >> 4) & 8);
    switch ((ins >> 8) & 3) {
        case 0:
            if (rd == 15) {
                e.line("t0 = (" + E::reg(15, pc) + " + " + E::reg(rs, pc) + ") & ~1u;");
                e.pc_write(in, "t0");
            } else {
                e.line(R(rd) + " = " + E::reg(rd, pc) + " + " + E::reg(rs, pc) + ";");
            }
            break;
        case 1: e.line("(void)recomp::subs(cpu, " + E::reg(rd, pc) + ", " + E::reg(rs, pc) + ");"); break;
        case 2:
            if (rd == 15) {
                e.line("t0 = " + E::reg(rs, pc) + " & ~1u;");
                e.pc_write(in, "t0");
            } else {
                e.line(R(rd) + " = " + E::reg(rs, pc) + ";");
            }
            break;
        default:
            e.line("t0 = " + E::reg(rs, pc) + ";");
            if (ins & 0x80) e.call_indirect("t0", (in.addr + 2) | 1u);  // BLX
            else e.pc_write(in, "t0");                                  // BX
            break;
    }
}

void load_store(E& e, const std::string& addr_expr, unsigned rd, int kind) {
    // kind: 0 STR, 1 STRB, 2 LDR, 3 LDRB, 4 STRH, 5 LDSB, 6 LDRH, 7 LDSH
    e.line("t1 = " + addr_expr + ";");
    switch (kind) {
        case 0: e.line("recomp::write32(cpu, t1, " + R(rd) + ");"); break;
        case 1: e.line("recomp::write8(cpu, t1, (uint8_t)" + R(rd) + ");"); break;
        case 2: e.line(R(rd) + " = recomp::ldr_rot(cpu, t1);"); break;
        case 3: e.line(R(rd) + " = recomp::read8(cpu, t1);"); break;
        case 4: e.line("recomp::write16(cpu, t1, (uint16_t)" + R(rd) + ");"); break;
        case 5: e.line(R(rd) + " = (uint32_t)(int32_t)(int8_t)recomp::read8(cpu, t1);"); break;
        case 6: e.line(R(rd) + " = recomp::read16(cpu, t1);"); break;
        default: e.line(R(rd) + " = (uint32_t)(int32_t)(int16_t)recomp::read16(cpu, t1);"); break;
    }
}

void push_pop(E& e, const Insn& in) {
    const uint16_t ins = in.raw & 0xFFFF;
    const bool pop = ins & (1u << 11), extra = ins & (1u << 8);  // LR for PUSH, PC for POP
    const uint32_t list = ins & 0xFF;
    const uint32_t n = static_cast<uint32_t>(std::popcount(list)) + (extra ? 1 : 0);
    if (n == 0) {
        e.undefined(in.addr, ins);
        return;
    }
    uint32_t k = 0;
    if (pop) {
        e.line("t1 = cpu.r[13];");
        for (unsigned i = 0; i < 8; ++i)
            if (list & (1u << i)) e.line(R(i) + " = recomp::read32(cpu, t1 + " + dec(4 * k++) + ");");
        if (extra) e.line("t2 = recomp::read32(cpu, t1 + " + dec(4 * k) + ");");
        e.line("cpu.r[13] = t1 + " + dec(4 * n) + ";");
        if (extra) e.pc_write(in, "t2");
    } else {
        e.line("t1 = cpu.r[13] - " + dec(4 * n) + ";");
        for (unsigned i = 0; i < 8; ++i)
            if (list & (1u << i)) e.line("recomp::write32(cpu, t1 + " + dec(4 * k++) + ", " + R(i) + ");");
        if (extra) e.line("recomp::write32(cpu, t1 + " + dec(4 * k) + ", cpu.r[14]);");
        e.line("cpu.r[13] = t1;");
    }
}

void multiple(E& e, const Insn& in) {
    const uint16_t ins = in.raw & 0xFFFF;
    const bool load = ins & (1u << 11);
    const unsigned rb = (ins >> 8) & 7;
    const uint32_t list = ins & 0xFF;
    const uint32_t n = static_cast<uint32_t>(std::popcount(list));
    if (n == 0) {
        e.undefined(in.addr, ins);
        return;
    }
    e.line("t1 = " + R(rb) + ";");
    uint32_t k = 0;
    if (load) {
        if (!(list & (1u << rb))) e.line(R(rb) + " = t1 + " + dec(4 * n) + ";");
        for (unsigned i = 0; i < 8; ++i)
            if (list & (1u << i)) e.line(R(i) + " = recomp::read32(cpu, t1 + " + dec(4 * k++) + ");");
    } else {
        for (unsigned i = 0; i < 8; ++i)
            if (list & (1u << i))
                e.line("recomp::write32(cpu, t1 + " + dec(4 * k++) + ", " + (i == rb ? std::string("t1") : R(i)) + ");");
        e.line(R(rb) + " = t1 + " + dec(4 * n) + ";");
    }
}

void long_branch(E& e, const Insn& in) {
    const uint16_t ins = in.raw & 0xFFFF;
    const uint32_t addr = in.addr;
    if (in.flow.size == 4) {  // BL / BLX pair
        e.call(addr, *in.flow.target, (addr + 4) | 1u);
    } else if (thumb_is_bl_prefix(ins)) {  // lone prefix
        e.line("cpu.r[14] = " + hex32(addr + 4 + static_cast<uint32_t>(sign_extend(ins & 0x7FF, 11) << 12)) + ";");
    } else if ((ins & 0xF800) == 0xF800) {  // lone BL suffix
        e.line("t0 = (cpu.r[14] + " + hex32((ins & 0x7FFu) << 1) + ") | 1u;");
        e.call_indirect("t0", (addr + 2) | 1u);
    } else if ((ins & 1) == 0) {  // lone BLX suffix
        e.line("t0 = (cpu.r[14] + " + hex32((ins & 0x7FFu) << 1) + ") & ~3u;");
        e.call_indirect("t0", (addr + 2) | 1u);
    } else {
        e.undefined(addr, ins);
    }
}

}  // namespace

void translate_thumb(Emitter& e, const Insn& in) {
    const uint16_t ins = in.raw & 0xFFFF;
    const uint32_t addr = in.addr, pc = addr + 4;

    switch (ins >> 13) {
        case 0:
            if (((ins >> 11) & 3) == 3) add_sub(e, ins);
            else shift_immediate(e, ins);
            break;
        case 1: immediate_op(e, ins); break;
        case 2:
            if ((ins & 0xFC00) == 0x4000) {
                alu(e, ins);
            } else if ((ins & 0xFC00) == 0x4400) {
                hi_register(e, in);
            } else if ((ins & 0xF800) == 0x4800) {  // LDR Rd, [PC, #imm]
                const unsigned rd = (ins >> 8) & 7;
                const uint32_t lit = *in.flow.literal;
                if (e.module().contains(lit, 4)) e.line(R(rd) + " = " + hex32(e.module().read32(lit)) + ";");
                else e.line(R(rd) + " = recomp::read32(cpu, " + hex32(lit) + ");");
            } else {
                // Register offset: bits 11:10 are L,B (STR, STRB, LDR, LDRB) or, with bit 9 set,
                // H,S (STRH, LDSB, LDRH, LDSH).
                const unsigned ro = (ins >> 6) & 7, rb = (ins >> 3) & 7, rd = ins & 7;
                const int kind = ((ins & (1u << 9)) ? 4 : 0) + ((ins >> 10) & 3);
                load_store(e, R(rb) + " + " + R(ro), rd, kind);
            }
            break;
        case 3: {  // LDR/STR with immediate offset, word or byte
            const unsigned imm = (ins >> 6) & 0x1F, rb = (ins >> 3) & 7, rd = ins & 7;
            const bool byte = ins & (1u << 12), load = ins & (1u << 11);
            const uint32_t offset = byte ? imm : imm * 4;
            load_store(e, R(rb) + " + " + hex32(offset), rd, (load ? 2 : 0) + (byte ? 1 : 0));
            break;
        }
        case 4:
            if (ins & (1u << 12)) {  // SP-relative
                const unsigned rd = (ins >> 8) & 7;
                load_store(e, "cpu.r[13] + " + hex32((ins & 0xFFu) * 4), rd, (ins & (1u << 11)) ? 2 : 0);
            } else {  // halfword with immediate offset
                const unsigned imm = (ins >> 6) & 0x1F, rb = (ins >> 3) & 7, rd = ins & 7;
                load_store(e, R(rb) + " + " + hex32(imm * 2), rd, (ins & (1u << 11)) ? 6 : 4);
            }
            break;
        case 5:
            if (!(ins & (1u << 12))) {  // ADD Rd, PC/SP, #imm
                const unsigned rd = (ins >> 8) & 7;
                const std::string base = (ins & (1u << 11)) ? std::string("cpu.r[13]") : hex32(pc & ~3u);
                e.line(R(rd) + " = " + base + " + " + hex32((ins & 0xFFu) * 4) + ";");
            } else if ((ins & 0xFF00) == 0xB000) {  // ADD/SUB SP, #imm
                e.line(std::string("cpu.r[13] ") + ((ins & 0x80) ? "-= " : "+= ") + hex32((ins & 0x7Fu) * 4) + ";");
            } else if ((ins & 0xF600) == 0xB400) {
                push_pop(e, in);
            } else {
                e.undefined(addr, ins);
            }
            break;
        case 6:
            if (!(ins & (1u << 12))) {
                multiple(e, in);
            } else {
                const uint32_t cond = (ins >> 8) & 0xF;
                if (cond == 0xF) {
                    e.line("recomp::swi(cpu, " + dec(ins & 0xFF) + ");");
                } else if (cond == 0xE) {
                    e.undefined(addr, ins);
                } else {
                    e.begin_cond(cond);
                    e.branch(addr, *in.flow.target);
                    e.end_cond();
                }
            }
            break;
        default:
            if ((ins & 0xF800) == 0xE000) e.branch(addr, *in.flow.target);
            else long_branch(e, in);
            break;
    }
}

}  // namespace rc
