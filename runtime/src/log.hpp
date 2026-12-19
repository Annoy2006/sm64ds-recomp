// Diagnostics of the runtime: messages to stderr, and events that are only worth reporting a few times.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace ds {

void log(const std::string& message);
// Reports `what` at `addr` the first few times only (unmapped accesses, unknown registers, ...).
void log_once(const char* what, uint32_t addr);
// A path as UTF-8 for messages (path::string() fails on Windows for names outside the ANSI code page).
inline std::string path_text(const std::filesystem::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

}  // namespace ds
