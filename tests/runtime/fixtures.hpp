// Shared set-ups of the runtime tests.
#pragma once

#include <initializer_list>

#include "recomp/ops.hpp"

namespace fixtures {

// A reset runtime with virtual time; polls only when asked, no time per timing register read.
recomp::Cpu fresh();

// An IRQ handler in C++, registered with the dispatcher like recompiled code: acknowledges IF and sets the
// BIOS check flags, as the SDK's handler does.
struct HandlerLog {
    int calls = 0;
    uint32_t mode = 0, spsr = 0, lr = 0;
};
extern HandlerLog handler_log;
constexpr uint32_t kHandlerAddr = 0x02001000;
constexpr uint32_t kDtcm = 0x027E0000;

// System mode, interrupts on (IME=1, CPSR.I=0), DTCM at 0x027E0000 with the handler pointer and an IRQ stack.
recomp::Cpu with_irq_handler();

// Registers more C++ functions with the dispatcher, next to the IRQ handler.
void register_functions(std::initializer_list<recomp::FunctionEntry> entries);

}  // namespace fixtures
