// Builds the C++ body of one function. The ARM and Thumb translators call its helpers for every
// instruction; the helpers decide how registers, branches, calls and returns are written.
#pragma once

#include <set>
#include <string>
#include <utility>
#include <vector>

#include "analysis.hpp"
#include "common.hpp"

namespace rc {

class Emitter {
public:
    Emitter(const Program& program, const Module& module, const Function& func, const FunctionAnalysis& analysis)
        : program_(program), module_(module), func_(func), analysis_(analysis) {}

    // Returns the complete function definition: one C++ function per entry point (the start and every
    // extra entry). With extra entries they share one body that starts with a switch to the entry's label.
    std::string emit_function();
    // Entry functions of other code this function calls directly (need declarations).
    const std::set<std::string>& referenced() const { return referenced_; }
    // Instructions emitted as recomp::undefined: address and instruction word.
    const std::vector<std::pair<uint32_t, uint32_t>>& untranslated() const { return untranslated_; }

    // --- used by the translators ---
    void line(const std::string& s);
    // Expression for reading register r; PC reads as the given constant.
    static std::string reg(unsigned r, uint32_t pc_value);
    static std::string dst(unsigned r) { return "cpu.r[" + dec(r) + "]"; }
    void begin_cond(uint32_t cond);
    void end_cond();

    void branch(uint32_t from, uint32_t target);          // target bit 0 = Thumb
    void call(uint32_t from, uint32_t target, uint32_t return_addr);  // sets LR, target bit 0 = Thumb
    void call_indirect(const std::string& target, std::optional<uint32_t> return_addr);
    // IndirectCallTo: call `target` (LR already holds the constant), then continue there.
    void call_indirect_to(const Insn& in, const std::string& target);
    void computed_jump(uint32_t from, const std::string& target);  // jump table inside the function
    void jump_indirect(const std::string& target);
    void ret();
    void exception_return(const std::string& target);
    void undefined(uint32_t addr, uint32_t raw);

    // A write of `value` to PC, emitted according to the instruction's flow kind (return, jump table,
    // indirect jump, ...). For IndirectCall (MOV LR, PC; BX Rx) LR has already been set.
    void pc_write(const Insn& in, const std::string& value);

    const Module& module() const { return module_; }
    const Function& func() const { return func_; }

private:
    void translate(const Insn& in);

    const Program& program_;
    const Module& module_;
    const Function& func_;
    const FunctionAnalysis& analysis_;
    // A direct branch or call target as a C++ function name, if it is a known entry point of matching mode.
    std::optional<std::string> direct_target(uint32_t from, uint32_t target);

    std::set<std::string> referenced_;
    std::vector<std::pair<uint32_t, uint32_t>> untranslated_;
    std::string out_;
    int indent_ = 1;
    int cond_depth_ = 0;
};

// Barrel shifter with an immediate amount (ARM operand 2, Thumb shifts). `carry` is the expression of
// the shifter's carry out, or empty when the carry flag stays unchanged.
struct Shifted {
    std::string value;
    std::string carry;
};
Shifted shift_imm(const std::string& v, unsigned type, unsigned amount);

// Translators: append the C++ statements for one instruction.
void translate_arm(Emitter& e, const Insn& in);
void translate_thumb(Emitter& e, const Insn& in);

}  // namespace rc
