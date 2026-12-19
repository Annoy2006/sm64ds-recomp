#ifndef _WIN32

#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>

#include "coroutine.hpp"

namespace ds {

struct Coroutine {
    ucontext_t context{};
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
    // The stack's pages are only committed as they are used. The lowest page is a guard: an overflow then
    // ends in SIGSEGV (and the crash report) instead of overwriting whatever lies below.
    const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    stack_size = (stack_size + page - 1) / page * page;
    void* mem = mmap(nullptr, stack_size + page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (mem == MAP_FAILED) {
        std::fprintf(stderr, "[runtime] cannot allocate a coroutine stack\n");
        std::abort();
    }
    mprotect(mem, page, PROT_NONE);
    getcontext(&co->context);
    co->context.uc_stack.ss_sp = static_cast<char*>(mem) + page;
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
