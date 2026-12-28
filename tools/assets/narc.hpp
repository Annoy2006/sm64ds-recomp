// NARC archives (Nitro archive): the files in them with their names, as the game's archives (for example
// ARCHIVE/arc0.narc) hold models and pictures. Layout after GBATEK's "DS Cartridge NitroROM and NitroARC
// File Systems": a 0x10-byte header, then the blocks BTAF (start and end of each file), BTNF (the
// directory and name tables, as in a ROM) and GMIF (the files' bytes).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace assets {

struct NarcFile {
    std::string path;  // with folders ("data/obj/box.bmd"); without names in the archive: "0012.bin"
    uint32_t offset = 0, size = 0;  // in the archive's bytes
    bool named = false;             // the name is the archive's own
};

// The files of a NARC (bytes: the whole archive, not packed). False with a reason when it is none or is
// damaged; files outside the archive are left out.
bool parse_narc(const std::vector<uint8_t>& bytes, std::vector<NarcFile>& out, std::string& error);

}  // namespace assets
