// Whole-program steps between loading the modules and writing C++: extra entry points, overlay checks,
// and the generated files.
#pragma once

#include <string>
#include <vector>

#include "common.hpp"

namespace rc {

// Finds addresses inside functions that other code branches or calls to directly and adds them as extra
// entry points (repeats until nothing changes, since a new entry can make more code reachable). Extra
// entries that turn out not to be code are dropped. Returns the number of extra entries in the program.
size_t find_extra_entries(Program& program);

struct EmitStats {
    size_t functions = 0, entries = 0, instructions = 0, files = 0;
    size_t unresolved_tables = 0;  // functions with a computed jump of unknown targets
    size_t undefined = 0;          // instructions the recompiler cannot translate
    size_t dynamic_calls = 0;      // direct calls/branches to a constant address without a known entry
    size_t failed = 0;             // functions that could not be analysed; emitted as stubs
    std::vector<std::string> errors;  // the first few reasons
    std::vector<std::string> untranslated;  // the first few untranslatable instructions: "function (address): word"
};

// Writes <module>_NNN.cpp (functions, `chunk` per file) and <module>_table.cpp (entry table and
// ModuleInfo) into `out_dir`. Files whose content did not change are not rewritten.
EmitStats emit_module(const Program& program, const Module& module, const std::filesystem::path& out_dir, size_t chunk,
                      std::vector<std::string>& files);

// Writes modules.cpp (the list of all modules for the runtime) and sources.cmake (all generated files).
void emit_program_files(const Program& program, const std::filesystem::path& out_dir, std::vector<std::string>& files);

}  // namespace rc
