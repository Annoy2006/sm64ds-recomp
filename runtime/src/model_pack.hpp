// Replacement models: display lists the launcher made from the user's own models (tools/assets/replace.cpp,
// files "*.smdl" in a folder). The game sends each of its models' display lists to the geometry engine
// with MI_SendGXCommand or MI_SendGXCommandAsync (config/overrides.txt hooks both at their start); when
// the list it sends is one a replacement names (same size, same FNV-1a identity of its bytes), the
// replacement's commands go to the geometry engine instead and the game's send is left with nothing to do.
// The material, the matrices and the animation stay the game's: it set them before the list.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "recomp/ops.hpp"

namespace ds {

struct ModelPackInfo {
    int files = 0, lists = 0;
    std::vector<std::string> problems;  // files that could not be read, with the reason
};

// Every *.smdl in `folder` (empty or missing: none), in place of what was loaded before. While replacements
// are loaded the geometry engine takes more polygons per frame than the DS (new models have more).
ModelPackInfo model_pack_open(const std::filesystem::path& folder);
void model_pack_close();
bool model_pack_active();
// Lists replaced since the start (for the log).
uint64_t model_pack_hits();
// If the `size` bytes at `addr` are a list with a replacement: its commands to the geometry engine, true.
bool model_pack_send(recomp::Cpu& cpu, uint32_t addr, uint32_t size);

// One file's lists, as the launcher writes them; false if it is not one.
struct ModelPackList {
    uint64_t id = 0;
    uint32_t size = 0;
    std::vector<uint32_t> words;
};
bool model_pack_parse(const std::vector<uint8_t>& bytes, std::vector<ModelPackList>& out, std::string& error);

}  // namespace ds

// config/overrides.txt: MI_SendGXCommand (ITCM) and MI_SendGXCommandAsync, at their start: r1 the list,
// r2 its size in bytes. A replaced list is drawn here and r2 set to 0, with which both return at once
// (the asynchronous one calls its callback first, as for any empty list).
void hle_gx_send_hook(recomp::Cpu& cpu);
