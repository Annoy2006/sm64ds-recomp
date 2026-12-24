#include "emitter.hpp"

#include <set>
#include <vector>

namespace rc {

namespace {

const char* const kConditions[14] = {
    "cpu.z",                       // EQ
    "!cpu.z",                      // NE
    "cpu.c",                       // CS
    "!cpu.c",                      // CC
    "cpu.n",                       // MI
    "!cpu.n",                      // PL
    "cpu.v",                       // VS
    "!cpu.v",                      // VC
    "cpu.c && !cpu.z",             // HI
    "!cpu.c || cpu.z",             // LS
    "cpu.n == cpu.v",              // GE
    "cpu.n != cpu.v",              // LT
    "!cpu.z && cpu.n == cpu.v",    // GT
    "cpu.z || cpu.n != cpu.v",     // LE
};

std::string label(uint32_t a) { return "L_" + hex8(a); }

}  // namespace

Shifted shift_imm(const std::string& v, unsigned type, unsigned amount) {
    const std::string a = dec(amount), a1 = dec(amount - 1);
    switch (type) {
        case 0:  // LSL
            if (amount == 0) return {v, ""};
            return {"(" + v + " << " + a + ")", "((" + v + " >> " + dec(32 - amount) + ") & 1u)"};
        case 1:  // LSR, #0 means #32
            if (amount == 0) return {"0u", "(" + v + " >> 31)"};
            return {"(" + v + " >> " + a + ")", "((" + v + " >> " + a1 + ") & 1u)"};
        case 2:  // ASR, #0 means #32
            if (amount == 0) return {"(uint32_t)((int32_t)" + v + " >> 31)", "(" + v + " >> 31)"};
            return {"(uint32_t)((int32_t)" + v + " >> " + a + ")", "((" + v + " >> " + a1 + ") & 1u)"};
        default:  // ROR, #0 means RRX
            if (amount == 0) return {"((cpu.c << 31) | (" + v + " >> 1))", "(" + v + " & 1u)"};
            return {"std::rotr(" + v + ", " + a + ")", "((" + v + " >> " + a1 + ") & 1u)"};
    }
}

void Emitter::line(const std::string& s) {
    out_.append(static_cast<size_t>(indent_) * 4, ' ');
    out_ += s;
    out_ += '\n';
}

std::string Emitter::reg(unsigned r, uint32_t pc_value) {
    return r == 15 ? hex32(pc_value) : "cpu.r[" + dec(r) + "]";
}

void Emitter::begin_cond(uint32_t cond) {
    if (cond >= 0xE) return;
    line(std::string("if (") + kConditions[cond] + ") {");
    ++indent_;
    ++cond_depth_;
}

void Emitter::end_cond() {
    if (cond_depth_ == 0) return;
    --indent_;
    --cond_depth_;
    line("}");
}

std::optional<std::string> Emitter::direct_target(uint32_t from, uint32_t target) {
    const Target t = program_.resolve(module_, from, target);
    // A mode mismatch (BL to Thumb code) would be a configuration error; the dispatcher reports it.
    if (!t.module || !t.is_entry() || t.function->thumb != ((target & 1u) != 0)) return std::nullopt;
    std::string name = t.cname();
    if (t.function != &func_) referenced_.insert(name);
    return name;
}

void Emitter::branch(uint32_t from, uint32_t target) {
    const uint32_t t = target & ~1u;
    if (analysis_.labels.count(t)) {
        if (t <= from) line("RECOMP_POLL(cpu);");
        line("goto " + label(t) + ";");
        return;
    }
    if (const std::optional<std::string> name = direct_target(from, target)) {  // tail call
        line(*name + "(cpu);");
        line("return;");
        return;
    }
    line("recomp::jump(cpu, " + hex32(target) + ");");
    line("return;");
}

void Emitter::call(uint32_t from, uint32_t target, uint32_t return_addr) {
    line("cpu.r[14] = " + hex32(return_addr) + ";");
    if (const std::optional<std::string> name = direct_target(from, target)) line(*name + "(cpu);");
    else line("recomp::call(cpu, " + hex32(target) + ");");
}

void Emitter::call_indirect(const std::string& target, std::optional<uint32_t> return_addr) {
    if (return_addr) line("cpu.r[14] = " + hex32(*return_addr) + ";");
    line("recomp::call(cpu, " + target + ");");
}

void Emitter::call_indirect_to(const Insn& in, const std::string& target) {
    const uint32_t to = *in.flow.target;
    // The analysis found LR set to `to` shortly before; another path to this jump may set it otherwise.
    line("if (cpu.r[14] != " + hex32(to) + ") { recomp::jump(cpu, " + target + "); return; }");
    line("recomp::call(cpu, " + target + ");");
    if (((to & 1u) != 0) != func_.thumb && analysis_.labels.count(to & ~1u)) {  // the other mode: not a label
        line("recomp::jump(cpu, " + hex32(to) + ");");
        line("return;");
    } else {
        branch(in.addr, to);
    }
}

void Emitter::computed_jump(uint32_t from, const std::string& target) {
    std::set<uint32_t> seen;
    line("RECOMP_POLL(cpu);");
    line("switch (" + target + " & ~1u) {");
    auto add_case = [&](uint32_t value, uint32_t to) {
        if (seen.insert(value & ~1u).second) line("case " + hex32(value & ~1u) + ": goto " + label(to) + ";");
    };
    if (auto it = analysis_.tables.find(from); it != analysis_.tables.end()) {
        for (const JumpCase& c : it->second) add_case(c.value, c.label);
    } else {
        for (uint32_t l : analysis_.labels) add_case(l, l);
    }
    line("default: recomp::jump(cpu, " + target + "); return;");
    line("}");
}

void Emitter::jump_indirect(const std::string& target) {
    line("recomp::jump(cpu, " + target + ");");
    line("return;");
}

void Emitter::ret() { line("return;"); }

void Emitter::exception_return(const std::string& target) {
    line("recomp::exception_return(cpu, " + target + ");");
    line("return;");
}

void Emitter::undefined(uint32_t addr, uint32_t raw) {
    untranslated_.emplace_back(addr, raw);
    line("recomp::undefined(cpu, " + hex32(addr) + ", " + hex32(raw) + ");");
}

void Emitter::pc_write(const Insn& in, const std::string& value) {
    switch (in.flow.kind) {
        case FlowKind::Return: ret(); break;
        case FlowKind::LocalTable: computed_jump(in.addr, value); break;
        case FlowKind::IndirectCall: call_indirect(value, std::nullopt); break;
        case FlowKind::IndirectCallTo: call_indirect_to(in, value); break;
        case FlowKind::ExceptionReturn: exception_return(value); break;
        default: jump_indirect(value); break;
    }
}

void Emitter::translate(const Insn& in) {
    if (func_.thumb) translate_thumb(*this, in);
    else translate_arm(*this, in);
}

std::string Emitter::emit_function() {
    out_.clear();
    const std::string cname = entry_cname(module_.name, func_.addr);
    if (!func_.override_fn.empty()) {
        referenced_.insert(func_.override_fn);
        out_ += "// " + func_.name + ": replaced by the runtime (" + func_.override_fn + ")\n";
        out_ += "void " + cname + "(recomp::Cpu& cpu) { " + func_.override_fn + "(cpu); }\n";
        for (uint32_t e : func_.extra_entries)
            out_ += "void " + entry_cname(module_.name, e) + "(recomp::Cpu& cpu) { recomp::undefined(cpu, " + hex32(e) +
                    ", 0u); }\n";
        return out_;
    }
    std::vector<uint32_t> extra;  // extra entries that are code (the analysis made them labels)
    for (uint32_t e : func_.extra_entries)
        if (analysis_.labels.count(e)) extra.push_back(e);

    out_ += "// " + func_.name + " (" + (func_.thumb ? "thumb" : "arm") + ", " + hex32(func_.addr) + ", size " +
            hex32(func_.size) + ")\n";
    // With an after hook the game's code is its own function; the entry calls it, then the runtime.
    const bool after = !func_.after_fn.empty();
    if (after) referenced_.insert(func_.after_fn);
    if (extra.empty()) {
        out_ += (after ? "static void " + cname + "_game" : "void " + cname) + "(recomp::Cpu& cpu) {\n";
    } else {
        out_ += "static void " + cname + "_body(recomp::Cpu& cpu, uint32_t entry) {\n";
    }
    line(std::string("RECOMP_ENTER(\"") + module_.name + "\", " + (extra.empty() ? hex32(func_.addr) : "entry") + ");");
    if (!func_.hook_fn.empty()) {  // the runtime looks first (config/overrides.txt), the game's code follows
        referenced_.insert(func_.hook_fn);
        line(extra.empty() ? func_.hook_fn + "(cpu);" : "if (entry == " + hex32(func_.addr) + ") " + func_.hook_fn + "(cpu);");
    }
    line("[[maybe_unused]] uint32_t t0, t1, t2, t3, t4;");
    line("[[maybe_unused]] uint64_t u0;");
    if (!extra.empty()) {
        line("switch (entry) {");
        for (uint32_t e : extra) line("case " + hex32(e) + ": goto " + label(e) + ";");
        line("default: break;");
        line("}");
    }

    const uint32_t mode_bit = func_.thumb ? 1u : 0u;
    std::optional<uint32_t> fall;  // where the previous instruction continues, if it can
    uint32_t prev = func_.addr;
    for (const auto& [addr, in] : analysis_.code) {
        if (fall && *fall != addr) branch(prev, *fall | mode_bit);
        if (analysis_.labels.count(addr)) out_ += label(addr) + ":;\n";
        char comment[48];
        if (func_.thumb && in.flow.size == 4)
            std::snprintf(comment, sizeof comment, "// %08x: %04x %04x", addr, in.raw & 0xFFFF, in.raw >> 16);
        else if (func_.thumb)
            std::snprintf(comment, sizeof comment, "// %08x: %04x", addr, in.raw);
        else
            std::snprintf(comment, sizeof comment, "// %08x: %08x", addr, in.raw);
        line(comment);
        translate(in);
        if (cond_depth_ != 0) throw std::logic_error("unbalanced condition at " + hex32(addr));
        fall = in.flow.falls_through() ? std::optional<uint32_t>(addr + in.flow.size) : std::nullopt;
        prev = addr;
    }
    if (fall) branch(prev, *fall | mode_bit);
    out_ += "}\n";
    if (extra.empty() && after) {
        out_ += "void " + cname + "(recomp::Cpu& cpu) { " + cname + "_game(cpu); " + func_.after_fn + "(cpu); }\n";
    } else if (!extra.empty()) {
        out_ += "void " + cname + "(recomp::Cpu& cpu) { " + cname + "_body(cpu, " + hex32(func_.addr) + ");" +
                (after ? " " + func_.after_fn + "(cpu);" : "") + " }\n";
        for (uint32_t e : extra)
            out_ += "void " + entry_cname(module_.name, e) + "(recomp::Cpu& cpu) { " + cname + "_body(cpu, " +
                    hex32(e) + "); }\n";
    }
    return out_;
}

}  // namespace rc
