// The game card as the ARM9 sees it (GBATEK "DS Cartridge Protocol", "DS Cartridge I/O Ports"): the ROM
// read through the card bus in KEY2 mode (the encryption is invisible here), and the backup memory (save
// chip), which the NitroSDK reaches through the ARM7 (arm7.cpp passes its requests on).
#pragma once

#include <cstdint>
#include <filesystem>

#include "recomp/ops.hpp"

namespace ds {

void card_reset();

// Registers 0x040001A0-0x040001BF (AUXSPICNT, AUXSPIDATA, ROMCTRL, command, seeds), as words with a byte mask.
uint32_t card_read_reg(uint32_t offset);
void card_write_reg(recomp::Cpu& cpu, uint32_t offset, uint32_t value, uint32_t mask);
// 0x04100010: the next data word of the running transfer.
uint32_t card_read_data(recomp::Cpu& cpu);
// A DMA channel waiting for the card was enabled: it takes the data that is ready.
void card_dma_armed(recomp::Cpu& cpu);

// Backup memory: kept in `path` (raw image, as emulators store .sav files); empty path: not kept.
void card_set_save_path(const std::filesystem::path& path);
// A NitroSDK CARD request (CARD_REQ_*) with its command block at `command` (CARDiCommandArg in main RAM).
// Returns the result word the ARM7 stores (CARD_RESULT_*).
uint32_t card_backup_request(recomp::Cpu& cpu, uint32_t request, uint32_t command);

struct CardStats {
    uint64_t rom_reads = 0, rom_bytes = 0, backup_reads = 0, backup_writes = 0;
};
extern CardStats card_stats;

}  // namespace ds
