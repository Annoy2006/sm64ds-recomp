// Shared types of the recompiler: modules (a loaded binary), functions and the program they form.
#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace rc {

inline std::string hex32(uint32_t v) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "0x%08Xu", v);
    return buf;
}
inline std::string hex8(uint32_t v) {  // 8 hex digits, no prefix: for names
    char buf[16];
    std::snprintf(buf, sizeof buf, "%08x", v);
    return buf;
}
inline std::string dec(uint32_t v) { return std::to_string(v); }

// A path as UTF-8 text, for messages (std::filesystem::path::string() can throw on Windows for
// characters outside the ANSI code page).
inline std::string path_text(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

struct Function {
    std::string name;   // symbol name from the config (may be a generated func_xxxxxxxx)
    std::string module;
    uint32_t addr = 0;
    uint32_t size = 0;
    bool thumb = false;
    // Addresses inside the function that other code jumps to directly (dsd labels, branches from other
    // functions). Each gets its own C++ entry function.
    std::set<uint32_t> extra_entries;
    // Name of a runtime function (void name(recomp::Cpu&)) that replaces this one (see config/overrides.txt).
    std::string override_fn;
    // Name of a runtime function that runs at the start of this one, before the game's code (a hook).
    std::string hook_fn;
    // Name of a runtime function that runs when this one returns, after the game's code (an after hook). Only
    // for calls of the function itself, not of its extra entries.
    std::string after_fn;

    uint32_t end() const { return addr + size; }
    bool contains(uint32_t a) const { return a >= addr && a < end(); }
};

inline std::string entry_cname(const std::string& module, uint32_t addr) {
    return "f_" + module + "_" + hex8(addr);
}

// Destination of a relocation (dsd relocs.txt).
struct Reloc {
    enum class Dest { None, Main, Itcm, Dtcm, Overlay, Overlays, Other };
    uint32_t from = 0;
    uint32_t to = 0;
    std::string kind;            // arm_call, thumb_call, arm_call_thumb, thumb_call_arm, arm_branch, load, ...
    Dest dest = Dest::None;
    std::vector<int> overlays;   // for Overlay (one id) and Overlays (several)
};

enum class ModuleKind { Main, Itcm, Dtcm, Overlay, Other };

// A code module as loaded in memory: main ARM9 binary, ITCM, DTCM or one overlay.
struct Module {
    std::string name;
    ModuleKind kind = ModuleKind::Main;
    int overlay_id = -1;
    uint32_t base = 0;
    std::vector<uint8_t> bytes;
    std::map<uint32_t, Function> functions;  // by address
    std::map<uint32_t, Reloc> relocs;        // by source address
    std::map<uint32_t, std::string> vtables; // class vtables in the module: address of _ZTV... -> class name

    bool resident() const { return kind != ModuleKind::Overlay; }
    bool contains(uint32_t a, uint32_t len = 1) const {
        return a >= base && uint64_t{a} + len <= uint64_t{base} + bytes.size();
    }
    uint16_t read16(uint32_t a) const {
        if (!contains(a, 2)) throw std::runtime_error("read16 outside module " + name + ": " + hex32(a));
        const uint8_t* p = &bytes[a - base];
        return static_cast<uint16_t>(p[0] | (p[1] << 8));
    }
    uint32_t read32(uint32_t a) const {
        if (!contains(a, 4)) throw std::runtime_error("read32 outside module " + name + ": " + hex32(a));
        const uint8_t* p = &bytes[a - base];
        return uint32_t{p[0]} | (uint32_t{p[1]} << 8) | (uint32_t{p[2]} << 16) | (uint32_t{p[3]} << 24);
    }
    // The function whose range contains `a`.
    const Function* function_containing(uint32_t a) const {
        auto it = functions.upper_bound(a);
        if (it == functions.begin()) return nullptr;
        --it;
        return it->second.contains(a) ? &it->second : nullptr;
    }
    Function* function_containing(uint32_t a) {
        return const_cast<Function*>(static_cast<const Module*>(this)->function_containing(a));
    }
};

// Where a direct branch or call lands.
struct Target {
    const Module* module = nullptr;      // null: unknown or ambiguous, dispatched at run time
    const Function* function = nullptr;  // function containing the target
    uint32_t addr = 0;
    std::string cname() const { return entry_cname(module->name, addr); }
    bool is_entry() const { return function && (addr == function->addr || function->extra_entries.count(addr)); }
};

struct Program {
    std::vector<Module> modules;

    const Module* module_by_kind(ModuleKind kind) const {
        for (const Module& m : modules)
            if (m.kind == kind) return &m;
        return nullptr;
    }
    const Module* overlay(int id) const {
        for (const Module& m : modules)
            if (m.kind == ModuleKind::Overlay && m.overlay_id == id) return &m;
        return nullptr;
    }

    // Resolves a direct branch or call at `from` in module `m`. A relocation names the destination
    // module; without one, the calling module and then the resident modules are searched.
    Target resolve(const Module& m, uint32_t from, uint32_t target) const {
        target &= ~1u;
        std::vector<const Module*> candidates;
        if (auto it = m.relocs.find(from); it != m.relocs.end() && it->second.dest != Reloc::Dest::None) {
            const Reloc& r = it->second;
            switch (r.dest) {
                case Reloc::Dest::Main: candidates.push_back(module_by_kind(ModuleKind::Main)); break;
                case Reloc::Dest::Itcm: candidates.push_back(module_by_kind(ModuleKind::Itcm)); break;
                case Reloc::Dest::Dtcm: candidates.push_back(module_by_kind(ModuleKind::Dtcm)); break;
                case Reloc::Dest::Overlay: candidates.push_back(overlay(r.overlays.at(0))); break;
                default: return {};  // several overlays possible: the runtime picks the loaded one
            }
        } else {
            candidates.push_back(&m);
            for (const Module& other : modules)
                if (other.resident() && &other != &m) candidates.push_back(&other);
        }
        for (const Module* c : candidates) {
            if (!c) continue;
            if (const Function* f = c->function_containing(target)) return {c, f, target};
        }
        return {};
    }
};

}  // namespace rc
