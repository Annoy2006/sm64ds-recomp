#include "log.hpp"

#include <cstdio>
#include <map>
#include <set>
#include <utility>

namespace ds {

void log(const std::string& message) {
    std::fprintf(stderr, "[runtime] %s\n", message.c_str());
    std::fflush(stderr);
}

void log_once(const char* what, uint32_t addr) {
    static std::map<const char*, int> counts;
    static std::set<std::pair<const char*, uint32_t>> seen;
    if (!seen.insert({what, addr}).second) return;
    int& n = counts[what];
    if (++n > 8) return;
    char buf[160];
    std::snprintf(buf, sizeof buf, "%s %08x%s", what, addr, n == 8 ? " (further ones not shown)" : "");
    log(buf);
}

}  // namespace ds
