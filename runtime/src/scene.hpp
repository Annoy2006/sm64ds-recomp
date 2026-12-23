// The game's scene (title, main menu, a course, a minigame, ...): which object runs the frame, by its class
// name from the decomp's symbols. The hook hle_scene_hook (config/overrides.txt) sees each scene's
// BeforeBehavior, every frame, with the scene in r0. The window uses it for its layout: in menus and
// minigames the touchscreen is the big picture, in the courses the upper screen and the map small.
#pragma once

#include "recomp/ops.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace ds {

struct Scene {
    std::string name;    // class name ("Stage", "dScDSMT_c", ...); empty: none seen yet; "?" + address if unknown
    std::string module;  // the module that has its class
    uint32_t vptr = 0;
    uint64_t frame = 0;  // the display frame it was first seen in
};

const Scene& current_scene();
// Scene changes so far (at most the last 200), oldest first.
const std::vector<Scene>& scene_history();
// How often the scene changed since the start.
uint64_t scene_changes();

// Whether the touchscreen should be the big picture in a scene. The list: class names separated by
// commas, a name ending in * for all that start so; empty: kDefaultTouchScenes.
inline constexpr const char* kDefaultTouchScenes = "dScDSMT_c,dScMiniGm_c,dScMg*,dScMB_c,dScEntry_c";
void set_touch_scenes(const std::string& list);
const std::string& touch_scenes();
bool scene_wants_touch(const std::string& name);

void scene_reset();
// A scene whose objects point at `vptr` ran its frame (what the hook does with r0's first word).
void scene_seen(recomp::Cpu& cpu, uint32_t vptr);

}  // namespace ds

// dScene_c::BeforeBehavior and the minigames' own versions (config/overrides.txt): r0 is the scene.
void hle_scene_hook(recomp::Cpu& cpu);
