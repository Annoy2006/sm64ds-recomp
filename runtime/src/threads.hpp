// NitroSDK threads on host coroutines.
//
// The SDK switches threads in two ways: OS_RescheduleThread saves the running thread's registers with
// OS_SaveContext and loads another's with OS_LoadContext; and at the end of an interrupt, the IRQ handler
// exchanges the interrupted thread's registers (in the BIOS stack frame and the user bank) for the next
// thread's, so the BIOS's return continues the other thread. Recompiled code cannot jump into the middle of
// another thread's C++ call stack, so every game thread runs on its own coroutine, and the address a thread
// continues at is a token naming its coroutine: OS_SaveContext (replaced by hle_save_context) stores it as
// the saved PC, and so does the interrupt entry as the return address. Whenever code would continue at a
// token (OS_LoadContext, the IRQ return, an exception return), the runtime switches to that coroutine; at
// an address that is no token (a thread that never ran), it starts a new coroutine there.
#pragma once

#include <cstdint>
#include <vector>

#include "recomp/ops.hpp"

namespace ds {

void threads_reset();
// The token of the running game thread.
uint32_t current_thread_token();
bool is_thread_token(uint32_t pc);
// Continues the game thread at `pc` (bit 0: Thumb). The CPU registers must already be that thread's.
void continue_at(recomp::Cpu& cpu, uint32_t pc);
size_t thread_count();

// What a game thread did last, for diagnosing hangs: the functions it entered before it was switched out
// (oldest first; for the running thread, empty: the global trace has them) and its stack pointer then.
struct ThreadInfo {
    uint32_t token = 0, start_pc = 0, sp = 0;
    uint64_t runs = 0;  // how often it was switched to
    bool running = false;
    std::vector<recomp::TraceEntry> last;
};
std::vector<ThreadInfo> thread_infos(recomp::Cpu& cpu);

}  // namespace ds

// The replacements of OS_SaveContext and OS_LoadContext (config/overrides.txt).
void hle_save_context(recomp::Cpu& cpu);
void hle_load_context(recomp::Cpu& cpu);
