// Readers for the dsd configuration (https://github.com/AetiasHax/ds-decomp) and the extracted ROM
// layout written by ds-rom (`dsd rom extract`).
#pragma once

#include <string>
#include <vector>

#include "common.hpp"

namespace rc {

struct Label {
    std::string name;
    uint32_t addr = 0;
    bool thumb = false;
};

struct SymbolFile {
    std::vector<Function> functions;
    std::vector<Label> labels;
};

// symbols.txt: "NAME kind:function(arm,size=0x30) addr:0x02000c30 [attributes]", labels as
// "kind:label(arm)". Data and bss symbols are skipped.
SymbolFile read_dsd_symbols(const std::filesystem::path& path, const std::string& module);

// relocs.txt: "from:FROM kind:KIND to:TO [add:ADD] module:MODULE".
std::vector<Reloc> read_dsd_relocs(const std::filesystem::path& path);

// One module of a dsd project with the files that describe it.
struct ModuleSpec {
    std::string name;
    ModuleKind kind = ModuleKind::Main;
    int overlay_id = -1;
    uint32_t base = 0;
    std::filesystem::path binary, symbols, relocs;
};

// Reads a dsd project config.yaml (main module, autoloads, overlays) and the ROM config it points to
// for binaries and load addresses. `rom_config` replaces the config's own rom_config path if not empty.
std::vector<ModuleSpec> read_dsd_project(const std::filesystem::path& config_path,
                                         const std::filesystem::path& rom_config = {});

// Loads a module (binary, functions, labels as extra entries, relocations).
Module load_module(const ModuleSpec& spec);

std::vector<uint8_t> read_file(const std::filesystem::path& path);

}  // namespace rc
