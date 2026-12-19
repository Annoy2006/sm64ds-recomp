#include "crash.hpp"

#include <algorithm>
#include <cstdarg>
#include <cstdio>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace ds {

namespace {

recomp::Cpu* crash_cpu = nullptr;

// No allocation here: the heap or the stack may be what broke.
char buffer[8192];

void put(size_t& at, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
void put(size_t& at, const char* fmt, ...) {
    if (at >= sizeof buffer) return;
    va_list args;
    va_start(args, fmt);
    const int n = std::vsnprintf(buffer + at, sizeof buffer - at, fmt, args);
    va_end(args);
    if (n > 0) at = std::min(sizeof buffer, at + static_cast<size_t>(n));
}

void write_out(const char* data, size_t size) {
#ifdef _WIN32
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), data, static_cast<DWORD>(size), &written, nullptr);
#else
    while (size > 0) {
        const ssize_t n = ::write(2, data, size);
        if (n <= 0) break;
        data += n;
        size -= static_cast<size_t>(n);
    }
#endif
}

#ifdef _WIN32
const char* exception_name(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION: return "access violation";
        case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
        case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
        case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer division by zero";
        case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
        default: return "exception";
    }
}

LONG WINAPI on_exception(EXCEPTION_POINTERS* info) {
    char what[96];
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    std::snprintf(what, sizeof what, "%s (0x%08lx)", exception_name(code), static_cast<unsigned long>(code));
    crash_report(what);
    TerminateProcess(GetCurrentProcess(), kGameCrashed);
    return EXCEPTION_EXECUTE_HANDLER;
}
#else
alignas(16) char alt_stack[64 * 1024];

void on_signal(int sig) {
    const char* what = sig == SIGSEGV ? "segmentation fault (stack overflow or bad memory access)"
                       : sig == SIGBUS ? "bus error"
                       : sig == SIGILL ? "illegal instruction"
                       : sig == SIGFPE ? "arithmetic exception"
                                       : "signal";
    crash_report(what);
    _exit(kGameCrashed);
}
#endif

}  // namespace

void crash_report(const char* what) {
    size_t at = 0;
    put(at, "\n[runtime] CRASH: %s\n", what);
    if (crash_cpu) {
        put(at, "registers:");
        for (int i = 0; i < 16; ++i) put(at, "%s r%d=%08x", i % 8 == 0 ? "\n " : "", i, crash_cpu->r[i]);
        put(at, "\n");
    }
    put(at, "last functions entered (oldest first):\n");
    const uint32_t pos = recomp::trace_pos;
    const uint32_t count = pos < recomp::kTraceSize ? pos : recomp::kTraceSize;
    const recomp::TraceEntry* prev = nullptr;
    int repeat = 0;
    auto flush = [&] {
        if (!prev) return;
        put(at, "  %s:%08x", prev->module ? prev->module : "?", prev->addr);
        if (repeat > 1) put(at, "  (%dx)", repeat);
        put(at, "\n");
    };
    for (uint32_t i = pos - count; i != pos; ++i) {
        const recomp::TraceEntry& e = recomp::trace_ring[i % recomp::kTraceSize];
        if (prev && prev->module == e.module && prev->addr == e.addr) {
            ++repeat;
            continue;
        }
        flush();
        prev = &e;
        repeat = 1;
    }
    flush();
    write_out(buffer, at);
}

void crash_handler_install(recomp::Cpu* cpu) {
    crash_cpu = cpu;
#ifdef _WIN32
    ULONG guarantee = 64 * 1024;  // stack left for the handler after an overflow
    SetThreadStackGuarantee(&guarantee);
    SetUnhandledExceptionFilter(on_exception);
#else
    stack_t ss{};
    ss.ss_sp = alt_stack;
    ss.ss_size = sizeof alt_stack;
    sigaltstack(&ss, nullptr);
    struct sigaction sa {};
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE}) sigaction(sig, &sa, nullptr);
#endif
}

}  // namespace ds
