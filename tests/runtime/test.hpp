// A minimal test framework for the runtime's unit tests.
#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace test {

struct Case {
    const char* name;
    void (*fn)();
};
std::vector<Case>& registry();
struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().push_back({name, fn}); }
};
void fail(const char* file, int line, const std::string& what);

}  // namespace test

#define TEST(name)                                              \
    static void name();                                         \
    static ::test::Registrar registrar_##name(#name, name);     \
    static void name()

#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) ::test::fail(__FILE__, __LINE__, "CHECK(" #cond ")"); \
    } while (0)

#define CHECK_EQ(a, b)                                                                                   \
    do {                                                                                                 \
        const auto va_ = (a);                                                                            \
        const auto vb_ = (b);                                                                            \
        if (!(va_ == vb_)) {                                                                             \
            char buf_[160];                                                                              \
            std::snprintf(buf_, sizeof buf_, "%s == %s: 0x%llx != 0x%llx", #a, #b,                     \
                          static_cast<unsigned long long>(va_), static_cast<unsigned long long>(vb_));   \
            ::test::fail(__FILE__, __LINE__, buf_);                                                      \
        }                                                                                                \
    } while (0)
