#include "recomp/dispatch.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace recomp {

namespace {

struct Slot {
    uint32_t addr;
    const FunctionEntry* entry;
};

std::vector<Slot> slots;  // all entries of all modules, sorted by address (module order within an address)
std::vector<const ModuleInfo*> registered;

[[noreturn]] void default_failed(Cpu&, uint32_t target) {
    std::fprintf(stderr, "recomp: no recompiled function at %08x\n", target);
    std::abort();
}

DispatchFailed failed_handler = default_failed;

bool matches(Cpu& cpu, const FunctionEntry& e) {
    if (e.check_len == 0) return true;
    uint32_t h = kFnvOffset;
    for (uint32_t k = 0; k < e.check_len; ++k) h = fnv1a_step(h, read8(cpu, e.addr + k));
    return h == e.check_hash;
}

}  // namespace

void register_modules(const ModuleInfo* const* modules, size_t count) {
    slots.clear();
    registered.assign(modules, modules + count);
    for (size_t m = 0; m < count; ++m)
        for (size_t i = 0; i < modules[m]->function_count; ++i) {
            const FunctionEntry& e = modules[m]->functions[i];
            if (e.fn) slots.push_back({e.addr, &e});
        }
    std::stable_sort(slots.begin(), slots.end(), [](const Slot& a, const Slot& b) { return a.addr < b.addr; });
}

GameFunction find_function(Cpu& cpu, uint32_t addr) {
    addr &= ~1u;
    auto it = std::lower_bound(slots.begin(), slots.end(), addr, [](const Slot& s, uint32_t a) { return s.addr < a; });
    for (; it != slots.end() && it->addr == addr; ++it)
        if (matches(cpu, *it->entry)) return it->entry->fn;
    return nullptr;
}

const ModuleInfo* module_at(Cpu& cpu, uint32_t addr) {
    addr &= ~1u;
    for (const ModuleInfo* m : registered) {
        if (addr < m->base || addr - m->base >= m->size) continue;
        if (m->kind != ModuleKind::Overlay) return m;
        // Entries are sorted by address within a module (see the generated tables).
        const FunctionEntry* below = nullptr;
        for (size_t i = 0; i < m->function_count && m->functions[i].addr <= addr; ++i) below = &m->functions[i];
        if (below && matches(cpu, *below)) return m;
    }
    return nullptr;
}

const ClassEntry* class_at(Cpu& cpu, uint32_t vptr, const ModuleInfo** module) {
    const ClassEntry* found = nullptr;
    const ModuleInfo* found_in = nullptr;
    for (const ModuleInfo* m : registered) {
        if (!m->classes || m->class_count == 0 || vptr < m->base || vptr - m->base >= m->size) continue;
        const ClassEntry* end = m->classes + m->class_count;
        const ClassEntry* e =
            std::lower_bound(m->classes, end, vptr, [](const ClassEntry& c, uint32_t a) { return c.vptr < a; });
        if (e == end || e->vptr != vptr) continue;
        if (m->kind != ModuleKind::Overlay || module_at(cpu, vptr) == m) {
            found = e;
            found_in = m;
            break;
        }
        if (!found) {
            found = e;
            found_in = m;
        }
    }
    if (module) *module = found_in;
    return found;
}

void set_dispatch_failed(DispatchFailed handler) { failed_handler = handler ? handler : default_failed; }

void call(Cpu& cpu, uint32_t target) {
    GameFunction f = find_function(cpu, target);
    if (!f) {
        failed_handler(cpu, target);
        std::abort();  // the handler must not return
    }
    f(cpu);
}

// From C++'s point of view a jump is a call: the generated code returns right after it.
void jump(Cpu& cpu, uint32_t target) { call(cpu, target); }

}  // namespace recomp
