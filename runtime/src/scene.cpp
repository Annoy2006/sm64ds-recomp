#include "scene.hpp"

#include "challenge.hpp"
#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "recomp/dispatch.hpp"

#include <cstdio>
#include <sstream>
#include <string>

namespace ds {

namespace {

Scene current;
std::vector<Scene> history;
uint64_t changes = 0;
std::string touch_list = kDefaultTouchScenes;
std::vector<std::string> touch_names;

void parse_touch_list() {
    touch_names.clear();
    std::istringstream in(touch_list);
    std::string item;
    while (std::getline(in, item, ',')) {
        const size_t a = item.find_first_not_of(" \t"), b = item.find_last_not_of(" \t\r");
        if (a != std::string::npos) touch_names.push_back(item.substr(a, b - a + 1));
    }
}

struct Init {
    Init() { parse_touch_list(); }
} init;

}  // namespace

const Scene& current_scene() { return current; }
const std::vector<Scene>& scene_history() { return history; }
uint64_t scene_changes() { return changes; }

void set_touch_scenes(const std::string& list) {
    touch_list = list.empty() ? std::string(kDefaultTouchScenes) : list;
    parse_touch_list();
}

const std::string& touch_scenes() { return touch_list; }

bool scene_wants_touch(const std::string& name) {
    for (const std::string& n : touch_names) {
        if (!n.empty() && n.back() == '*') {
            if (name.compare(0, n.size() - 1, n, 0, n.size() - 1) == 0) return true;
        } else if (name == n) {
            return true;
        }
    }
    return false;
}

void scene_reset() {
    current = {};
    history.clear();
    changes = 0;
}

void scene_seen(recomp::Cpu& cpu, uint32_t vptr) {
    if (vptr == current.vptr && !current.name.empty()) return;
    const recomp::ModuleInfo* module = nullptr;
    const recomp::ClassEntry* cls = recomp::class_at(cpu, vptr, &module);
    Scene s;
    s.vptr = vptr;
    s.frame = display.frames;
    if (cls) {
        s.name = cls->name;
        s.module = module ? module->name : "";
    } else {
        char buf[16];
        std::snprintf(buf, sizeof buf, "?%08x", vptr);
        s.name = buf;
    }
    current = s;
    ++changes;
    if (history.size() >= 200) history.erase(history.begin());
    history.push_back(s);
    log("scene: " + s.name + (s.module.empty() ? "" : " in " + s.module) + " from frame " + std::to_string(s.frame) +
        " (touchscreen " + (scene_wants_touch(s.name) ? "big" : "small") + ")");
}

}  // namespace ds

void hle_scene_hook(recomp::Cpu& cpu) {
    const uint32_t self = cpu.r[0];
    if (ds::cpu_readable(self)) ds::scene_seen(cpu, recomp::read32(cpu, self));
    challenge_scene_frame(cpu);  // the figure's challenge (challenge.hpp) follows the level
}
