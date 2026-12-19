#ifdef _WIN32

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdio>
#include <cstdlib>

#include "coroutine.hpp"

namespace ds {

struct Coroutine {
    void* fiber = nullptr;
    std::function<void()> body;
};

namespace {

Coroutine* root = nullptr;
Coroutine* current = nullptr;

void WINAPI start(void* param) {
    auto* co = static_cast<Coroutine*>(param);
    co->body();
    std::fprintf(stderr, "[runtime] a game thread's coroutine returned\n");
    std::abort();
}

}  // namespace

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Warray-bounds"  // GetCurrentFiber reads the TEB via __readgsqword
#endif
Coroutine* coroutine_init() {
    if (root) return root;
    root = new Coroutine;
    root->fiber = IsThreadAFiber() ? GetCurrentFiber() : ConvertThreadToFiberEx(nullptr, FIBER_FLAG_FLOAT_SWITCH);
    current = root;
    return root;
}
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

Coroutine* coroutine_current() { return current; }

Coroutine* coroutine_create(std::function<void()> body, size_t stack_size) {
    auto* co = new Coroutine;
    co->body = std::move(body);
    co->fiber = CreateFiberEx(64 * 1024, stack_size, FIBER_FLAG_FLOAT_SWITCH, start, co);
    if (!co->fiber) {
        std::fprintf(stderr, "[runtime] CreateFiberEx failed\n");
        std::abort();
    }
    return co;
}

void coroutine_switch(Coroutine* to) {
    if (to == current) return;
    current = to;
    SwitchToFiber(to->fiber);
}

}  // namespace ds

#endif
