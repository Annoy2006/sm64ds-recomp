// Dispatcher: finds the recompiled function for a code address at run time (function pointers, BX reg,
// calls into overlays that share their address range with other overlays).
#pragma once

#include "recomp/ops.hpp"

namespace recomp {

// Registers the generated modules (recomp_modules / recomp_module_count from the generated modules.cpp).
// Call once before running game code.
void register_modules(const ModuleInfo* const* modules, size_t count);

// The function with entry point `addr` (bit 0 ignored) whose code is in memory right now, or nullptr.
// For an address several overlays share, the entry whose check bytes match memory wins.
GameFunction find_function(Cpu& cpu, uint32_t addr);

// The module whose code is at `addr` right now: a resident module whose range holds it, or the loaded overlay
// whose nearest entry at or below `addr` matches memory. nullptr if none.
const ModuleInfo* module_at(Cpu& cpu, uint32_t addr);

// The game's class whose objects point at `vptr` (their first word), from the decomp's vtable symbols; for
// an address several overlays share, that of the overlay loaded right now if it can tell. nullptr if none.
// `module` gets the module that has it.
const ClassEntry* class_at(Cpu& cpu, uint32_t vptr, const ModuleInfo** module = nullptr);

// Called by call()/jump() when no function matches. Must not return (default: print and abort).
using DispatchFailed = void (*)(Cpu& cpu, uint32_t target);
void set_dispatch_failed(DispatchFailed handler);

}  // namespace recomp
