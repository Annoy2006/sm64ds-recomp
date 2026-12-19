#include <cstdlib>
#include <cstring>
#include <stdexcept>

#include "test.hpp"

namespace test {

std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

namespace {
int failures = 0;
}

void fail(const char* file, int line, const std::string& what) {
    ++failures;
    std::printf("  FAIL %s:%d: %s\n", file, line, what.c_str());
}

}  // namespace test

int main(int argc, char** argv) {
    int failed_cases = 0, run = 0;
    for (const test::Case& c : test::registry()) {
        if (argc > 1 && !std::strstr(c.name, argv[1])) continue;
        ++run;
        const int before = test::failures;
        try {
            c.fn();
        } catch (const std::exception& e) {
            test::fail(__FILE__, __LINE__, std::string("exception: ") + e.what());
        }
        if (test::failures != before) {
            ++failed_cases;
            std::printf("FAILED %s\n", c.name);
        }
    }
    std::printf("runtime tests: %d run, %d failed\n", run, failed_cases);
    return failed_cases ? 1 : 0;
}
