// Readers for the dsd configuration files (https://github.com/AetiasHax/ds-decomp).
#pragma once

#include <string>
#include <vector>

#include "common.hpp"

namespace rc {

// Reads the functions of a dsd symbols.txt, e.g.
//   Div kind:function(thumb,size=0x4) addr:0x0200406a
// Other symbol kinds (data, bss, labels) are skipped.
std::vector<Function> read_dsd_functions(const std::string& path, const std::string& module);

std::vector<uint8_t> read_file(const std::string& path);

}  // namespace rc
