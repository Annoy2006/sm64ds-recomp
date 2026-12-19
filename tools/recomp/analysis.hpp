// Finds the code of one function: which addresses are instructions, which are branch targets (labels)
// and which are data (literal pools, jump tables).
#pragma once

#include <map>
#include <set>
#include <vector>

#include "common.hpp"
#include "flow.hpp"

namespace rc {

struct Insn {
    uint32_t addr = 0;
    uint32_t raw = 0;   // ARM word, Thumb halfword, or for a Thumb BL pair: first | (second << 16)
    uint32_t prev = 0;  // preceding instruction word/halfword (for the MOV LR, PC; BX Rx pattern)
    Flow flow;
};

struct JumpCase {
    uint32_t value;  // value of the computed PC
    uint32_t label;  // where to continue
};

struct FunctionAnalysis {
    std::map<uint32_t, Insn> code;
    std::set<uint32_t> labels;
    std::set<uint32_t> data_words;                      // word-aligned addresses that hold data
    std::map<uint32_t, std::vector<JumpCase>> tables;   // resolved computed jumps, by instruction address
    bool unresolved = false;  // has a computed jump whose targets are unknown: every instruction is a label

    bool has_code(uint32_t a) const { return code.count(a) != 0; }
};

FunctionAnalysis analyze(const Module& module, const Function& func);

}  // namespace rc
