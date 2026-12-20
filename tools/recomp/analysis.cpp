#include "analysis.hpp"

namespace rc {

namespace {

bool is_data(const FunctionAnalysis& a, uint32_t addr) { return a.data_words.count(addr & ~3u) != 0; }

// The value the ARM instruction `w` at `at` leaves in LR, when it is a constant: LDR LR, [PC, #imm] from
// the module, or ADD/SUB LR, PC, #imm. `cond` is the condition of the jump it precedes: `w` must run
// whenever that one does.
std::optional<uint32_t> arm_lr_constant(const Module& m, uint32_t at, uint32_t w, uint32_t cond) {
    if ((w >> 28) != 0xE && (w >> 28) != cond) return std::nullopt;
    const uint32_t pc = at + 8;
    if ((w & 0x0F7FF000) == 0x051FE000) {  // ldr lr, [pc, #+-imm]
        const uint32_t lit = (w & 0x00800000) ? pc + (w & 0xFFF) : pc - (w & 0xFFF);
        if ((lit & 3) || !m.contains(lit, 4)) return std::nullopt;
        return m.read32(lit);
    }
    if ((w & 0x0FFFF000) == 0x028FE000) return pc + arm_imm(w);  // add lr, pc, #imm
    if ((w & 0x0FFFF000) == 0x024FE000) return pc - arm_imm(w);  // sub lr, pc, #imm
    return std::nullopt;
}

// LR set to a constant by one of the three instructions before the ARM jump at `addr` (nothing between
// changes the flow). The emitted code checks LR at run time, so a guess here is never wrong, only slow.
std::optional<uint32_t> arm_lr_before(const Module& m, const Function& f, uint32_t addr, uint32_t cond) {
    for (uint32_t at = addr - 4, k = 0; k < 3 && at >= f.addr && at < addr; at -= 4, ++k) {
        const uint32_t w = m.read32(at);
        if (const std::optional<uint32_t> lr = arm_lr_constant(m, at, w, cond)) return lr;
        if (arm_flow(at, w, 0).kind != FlowKind::Normal) break;
    }
    return std::nullopt;
}

Insn decode(const Module& m, const Function& f, uint32_t addr) {
    Insn in;
    in.addr = addr;
    if (f.thumb) {
        in.prev = addr >= f.addr + 2 ? m.read16(addr - 2) : 0;
        const uint16_t h = m.read16(addr);
        const bool has_next = addr + 4 <= f.end();
        const uint16_t next = has_next ? m.read16(addr + 2) : 0;
        in.flow = thumb_flow(addr, h, next, has_next, static_cast<uint16_t>(in.prev));
        in.raw = in.flow.size == 4 ? (h | (uint32_t{next} << 16)) : h;
    } else {
        in.prev = addr >= f.addr + 4 ? m.read32(addr - 4) : 0;
        in.raw = m.read32(addr);
        in.flow = arm_flow(addr, in.raw, in.prev);
        // LDR LR, =X; BX Rx (the SDK's IRQ handler calls the source's handler this way, X being the
        // thread switch): a call that continues at X. Not when the jump loads LR itself (LDM ... {LR, PC}).
        const bool loads_lr = (in.raw & 0x0E108000) == 0x08108000 && (in.raw & 0x4000);
        if (in.flow.kind == FlowKind::Indirect && !loads_lr)
            if (const std::optional<uint32_t> lr = arm_lr_before(m, f, addr, in.raw >> 28)) {
                in.flow.kind = FlowKind::IndirectCallTo;
                in.flow.target = *lr;
            }
    }
    return in;
}

// Number of table entries from a `cmp rX, #n` right before the computed jump.
std::optional<uint32_t> cmp_bound(const Module& m, const Function& f, uint32_t addr, uint32_t reg, uint32_t cond) {
    if (addr < f.addr + 4) return std::nullopt;
    const uint32_t p = m.read32(addr - 4);
    if ((p & 0x0FF0F000) != 0x03500000 || ((p >> 16) & 0xF) != reg || (p >> 28) != 0xE) return std::nullopt;
    const uint32_t imm = arm_imm(p);
    if (cond == 9) return imm + 1;  // LS: 0..n
    if (cond == 3) return imm;      // CC: 0..n-1
    return std::nullopt;
}

bool is_unconditional_b(uint32_t w) { return (w & 0xFF000000) == 0xEA000000; }

// The two switch forms CodeWarrior emits in ARM code:
//   cmp rX, #n ; addls pc, pc, rX, lsl #2 ; b default ; b case0 ; b case1 ...
//   cmp rX, #n ; ldrls pc, [pc, rX, lsl #2] ; b default ; .word case0, case1 ...
bool resolve_arm_table(const Module& m, const Function& f, FunctionAnalysis& a, const Insn& in,
                       std::vector<uint32_t>& work) {
    const uint32_t ins = in.raw, rm = ins & 0xF, cond = ins >> 28;
    const uint32_t table = in.addr + 8;
    const std::optional<uint32_t> bound = cmp_bound(m, f, in.addr, rm, cond);
    std::vector<JumpCase> cases;

    if ((ins & 0x0FFFFFF0) == 0x008FF100) {  // add pc, pc, rX, lsl #2
        uint32_t count = 0;
        if (bound) count = *bound;
        else
            while (count < 4096 && f.contains(table + 4 * count) && is_unconditional_b(m.read32(table + 4 * count)))
                ++count;
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t e = table + 4 * k;
            if (!f.contains(e) || is_data(a, e)) return false;
            cases.push_back({e, e});
        }
    } else if ((ins & 0x0FFFFFF0) == 0x079FF100) {  // ldr pc, [pc, rX, lsl #2]
        uint32_t count = 0;
        if (bound) count = *bound;
        else
            while (count < 4096 && f.contains(table + 4 * count + 3)) {
                const uint32_t t = m.read32(table + 4 * count);
                if (!f.contains(t) || (t & 3)) break;
                ++count;
            }
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t w = table + 4 * k;
            if (!f.contains(w + 3)) return false;
            const uint32_t t = m.read32(w);
            if (!f.contains(t) || (t & 3)) return false;
            a.data_words.insert(w);
            cases.push_back({t, t});
        }
    } else {
        return false;
    }
    if (cases.empty()) return false;
    for (const JumpCase& c : cases) {
        a.labels.insert(c.label);
        work.push_back(c.label);
    }
    a.tables[in.addr] = std::move(cases);
    return true;
}

}  // namespace

FunctionAnalysis analyze(const Module& m, const Function& f) {
    if (!m.contains(f.addr, f.size))
        throw std::runtime_error("function " + f.name + " lies outside module " + m.name);

    FunctionAnalysis a;
    std::set<uint32_t> covered;  // second halfwords of Thumb BL pairs
    std::vector<uint32_t> work{f.addr};
    // Extra entry points are reached from outside, so they are code and labels as well.
    for (uint32_t e : f.extra_entries) {
        work.push_back(e);
        a.labels.insert(e);
    }

    // Recursive descent from the entry: only reachable instructions are code, so literal pools between
    // functions' code are never decoded.
    while (!work.empty()) {
        const uint32_t addr = work.back();
        work.pop_back();
        if (!f.contains(addr) || a.code.count(addr) || covered.count(addr) || is_data(a, addr)) continue;

        const Insn in = decode(m, f, addr);
        if (in.flow.literal && f.contains(*in.flow.literal)) a.data_words.insert(*in.flow.literal & ~3u);
        a.code[addr] = in;
        if (f.thumb && in.flow.size == 4) covered.insert(addr + 2);

        if (in.flow.falls_through()) work.push_back(addr + in.flow.size);
        const bool same_mode = in.flow.target && ((*in.flow.target & 1u) != 0) == f.thumb;
        if (in.flow.kind == FlowKind::Branch || (in.flow.kind == FlowKind::IndirectCallTo && same_mode)) {
            const uint32_t t = *in.flow.target & ~1u;
            if (f.contains(t)) {
                a.labels.insert(t);
                work.push_back(t);
            }
        }
        if (in.flow.kind == FlowKind::LocalTable && (f.thumb || !resolve_arm_table(m, f, a, in, work)))
            a.unresolved = true;
    }

    // A computed jump with unknown targets can land anywhere: translate everything that is not known
    // data, and make every instruction a possible target.
    if (a.unresolved) {
        const uint32_t step = f.thumb ? 2 : 4;
        for (uint32_t addr = f.addr; addr + step <= f.end(); addr += step) {
            if (a.code.count(addr) || covered.count(addr) || is_data(a, addr)) continue;
            const Insn in = decode(m, f, addr);
            a.code[addr] = in;
            if (f.thumb && in.flow.size == 4) covered.insert(addr + 2);
        }
        for (const auto& [addr, in] : a.code) a.labels.insert(addr);
    }

    // A label without code (a branch into a literal pool) is dropped; the branch becomes a dynamic jump.
    for (auto it = a.labels.begin(); it != a.labels.end();) it = a.code.count(*it) ? std::next(it) : a.labels.erase(it);
    return a;
}

}  // namespace rc
