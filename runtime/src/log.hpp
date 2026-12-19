// Diagnostics of the runtime: messages to stderr, and events that are only worth reporting a few times.
#pragma once

#include <cstdint>
#include <string>

namespace ds {

void log(const std::string& message);
// Reports `what` at `addr` the first few times only (unmapped accesses, unknown registers, ...).
void log_once(const char* what, uint32_t addr);

}  // namespace ds
