// Host coroutines with their own stacks, switched symmetrically (any to any): one per game thread.
// Windows: fibers (coroutine_win.cpp); elsewhere: ucontext (coroutine_posix.cpp).
#pragma once

#include <cstddef>
#include <functional>

namespace ds {

struct Coroutine;

// The calling host thread becomes the first coroutine (repeated calls return the same one).
Coroutine* coroutine_init();
Coroutine* coroutine_current();
// `body` must never return (a game thread ends by switching away for good).
Coroutine* coroutine_create(std::function<void()> body, size_t stack_size);
void coroutine_switch(Coroutine* to);

}  // namespace ds
