// Last words when the game program crashes outright (access violation, stack overflow, ...): the kind of
// crash, the guest registers and the last functions entered go to stderr, so the launcher's report shows
// where the game was. Then the process ends with kGameCrashed.
#pragma once

#include "recomp/ops.hpp"

namespace ds {

constexpr int kGameCrashed = 3;

void crash_handler_install(recomp::Cpu* cpu);

// Writes the crash report for `what` to stderr (also used by the test hook).
void crash_report(const char* what);

}  // namespace ds
