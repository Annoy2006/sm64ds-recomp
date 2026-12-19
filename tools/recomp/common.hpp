// Shared types of the recompiler: modules (a loaded binary), functions and the program they form.
#pragma once

#include <cstdint>
#include <cstdio>
#include <map>
#include <optional>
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

struct Function {
    std::string name;   // symbol name from the config (may be a generated func_xxxxxxxx)
    std::string cname;  // name of the generated C++ function
    std::string module;
    uint32_t addr = 0;
    uint32_t size = 0;
    bool thumb = false;

    uint32_t end() const { return addr + size; }
    bool contains(uint32_t a) const { return a >= addr && a < end(); }
};

// A code module as loaded in memory: main ARM9 binary, ITCM, DTCM or one overlay.
struct Module {
    std::string name;
    uint32_t base = 0;
    std::vector<uint8_t> bytes;
    std::map<uint32_t, Function> functions;  // by address
    bool resident = false;                   // always in memory (main, ITCM, DTCM), unlike overlays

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
    const Function* function_at(uint32_t a) const {
        auto it = functions.find(a);
        return it == functions.end() ? nullptr : &it->second;
    }
};

// All modules the recompiler knows. Calls are resolved against the calling module first, then the
// resident modules.
struct Program {
    std::vector<Module> modules;

    const Function* resolve(const Module& from, uint32_t target) const {
        if (const Function* f = from.function_at(target)) return f;
        for (const Module& m : modules)
            if (m.resident && &m != &from)
                if (const Function* f = m.function_at(target)) return f;
        return nullptr;
    }
};

inline std::string function_cname(const std::string& module, uint32_t addr) {
    return "f_" + module + "_" + hex8(addr);
}

}  // namespace rc
