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
    std::map<uint32_t, std::string> vtables;  // address of a class's vtable symbol (_ZTV...) -> class name
};

// The class name in a vtable symbol: "_ZTV9dScDSMT_c" -> "dScDSMT_c", "_ZTVN10dScEntry_c6icon_cE" ->
// "dScEntry_c::icon_c"; empty if it is no vtable symbol of that simple form.
std::string vtable_class(const std::string& symbol);

// symbols.txt: "NAME kind:function(arm,size=0x30) addr:0x02000c30 [attributes]", labels as
// "kind:label(arm)". Of data and bss symbols only the vtables are kept.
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

// config/overrides.txt: "module:symbol = runtime_function" or "module:0x02000000 = runtime_function" (the
// runtime replaces the function), "module:symbol = hook runtime_function" (the runtime function runs at
// the function's start, then the game's own code), "module:symbol = after runtime_function" (the game's own
// code runs, then the runtime function, before the caller goes on).
struct Override {
    enum class Kind { Replace, Hook, After };
    std::string module, function, replacement;
    Kind kind = Kind::Replace;
    bool observes() const { return kind != Kind::Replace; }
};
std::vector<Override> read_overrides(const std::filesystem::path& path);
// Marks the functions; returns messages for overrides whose function was not found.
std::vector<std::string> apply_overrides(Program& program, const std::vector<Override>& overrides);

// Entry points learned at run time: calls into code that no symbol, relocation or direct branch names (a
// callback address the game computes, for example). The game program reports them, the launcher collects
// them. One per line: "MODULE 0xADDR arm|thumb [# note]".
struct LearnedEntry {
    std::string module;
    uint32_t addr = 0;
    bool thumb = false;
    std::string note;
};
std::vector<LearnedEntry> read_learned_entries(const std::filesystem::path& path);  // no file: none
void write_learned_entries(const std::filesystem::path& path, const std::vector<LearnedEntry>& entries);
// Inside a function an entry becomes one of its extra entries; in a gap between functions it starts a new
// function that reaches up to the next one. Returns messages for entries that do not fit (unknown module,
// address outside it, mode different from the function's). find_extra_entries drops entries that are not code.
std::vector<std::string> apply_learned_entries(Program& program, const std::vector<LearnedEntry>& entries);

}  // namespace rc
