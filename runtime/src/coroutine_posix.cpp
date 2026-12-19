#ifndef _WIN32

#include <ucontext.h>

#include <cstdio>
#include <cstdlib>
#include <memory>

#include "coroutine.hpp"

namespace ds {

struct Coroutine {
    ucontext_t context{};
    std::unique_ptr<char[]> stack;  // pages are only committed as they are used
    std::function<void()> body;
};

namespace {

Coroutine* root = nullptr;
Coroutine* current = nullptr;
Coroutine* starting = nullptr;

void start() {
    Coroutine* co = starting;
    co->body();
    std::fprintf(stderr, "[runtime] a game thread's coroutine returned\n");
    std::abort();
}

}  // namespace

Coroutine* coroutine_init() {
    if (root) return root;
    root = new Coroutine;
    current = root;
    return root;
}

Coroutine* coroutine_current() { return current; }

Coroutine* coroutine_create(std::function<void()> body, size_t stack_size) {
    auto* co = new Coroutine;
    co->body = std::move(body);
    co->stack.reset(new char[stack_size]);
    getcontext(&co->context);
    co->context.uc_stack.ss_sp = co->stack.get();
    co->context.uc_stack.ss_size = stack_size;
    co->context.uc_link = nullptr;
    makecontext(&co->context, start, 0);
    return co;
}

void coroutine_switch(Coroutine* to) {
    if (to == current) return;
    Coroutine* from = current;
    current = to;
    starting = to;  // read by start() when `to` runs for the first time
    swapcontext(&from->context, &to->context);
}

}  // namespace ds

#endif
