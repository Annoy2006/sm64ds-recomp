#include "card.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>
#include <vector>

#include "hw.hpp"
#include "log.hpp"
#include "rom.hpp"
#include "rom_files.hpp"

namespace ds {

CardStats card_stats;

namespace {

constexpr uint32_t kRomCtrl = 0x04, kCommand = 0x08;  // offsets from 0x040001A0
constexpr uint32_t kStart = 1u << 31, kReady = 1u << 23, kReset = 1u << 29;

std::array<uint8_t, 0x20> regs{};
std::vector<uint8_t> buffer;  // data of the running transfer
size_t pos = 0;

std::filesystem::path save_path;
std::vector<uint8_t> backup;  // empty until the game first uses it

uint32_t reg32(uint32_t off) {
    return uint32_t{regs[off]} | (uint32_t{regs[off + 1]} << 8) | (uint32_t{regs[off + 2]} << 16) | (uint32_t{regs[off + 3]} << 24);
}
void set_reg32(uint32_t off, uint32_t v) {
    for (int i = 0; i < 4; ++i) regs[off + i] = static_cast<uint8_t>(v >> (8 * i));
}

uint8_t rom_byte(uint32_t addr) { return addr < rom.data.size() ? rom.data[addr] : 0xFF; }

void finish(recomp::Cpu& cpu) {
    set_reg32(kRomCtrl, reg32(kRomCtrl) & ~(kStart | kReady));
    buffer.clear();
    pos = 0;
    if (regs[1] & 0x40) raise_irq(cpu, kIrqCardDone);  // AUXSPICNT bit 14: IRQ when a transfer is done
}

// A DMA channel in card mode moves a word each time one is ready: keep triggering while it takes them.
void pump_dma(recomp::Cpu& cpu) {
    while (pos < buffer.size()) {
        const size_t before = pos;
        dma_trigger(cpu, kDmaCard);
        if (pos == before) break;
    }
}

void start_transfer(recomp::Cpu& cpu) {
    const uint32_t ctl = reg32(kRomCtrl);
    const uint32_t bs = (ctl >> 24) & 7;
    const uint32_t len = bs == 0 ? 0 : bs == 7 ? 4 : 0x100u << bs;
    const uint8_t* cmd = &regs[kCommand];
    buffer.assign(len, 0xFF);
    pos = 0;
    switch (cmd[0]) {
        case 0xB7: {  // read data
            uint32_t addr = (uint32_t{cmd[1]} << 24) | (uint32_t{cmd[2]} << 16) | (uint32_t{cmd[3]} << 8) | cmd[4];
            if (addr < 0x8000) addr = 0x8000 + (addr & 0x1FF);  // the secure area cannot be read in this mode
            for (uint32_t i = 0; i < len; ++i) buffer[i] = rom_byte((addr & ~0xFFFu) | ((addr + i) & 0xFFF));  // wraps in 4 KiB
            ++card_stats.rom_reads;
            card_stats.rom_bytes += len;
            rom_files_note_read(addr, len);
            break;
        }
        case 0xB8:  // chip ID
            for (uint32_t i = 0; i + 4 <= len; i += 4)
                for (int b = 0; b < 4; ++b) buffer[i + b] = static_cast<uint8_t>(rom.chip_id >> (8 * b));
            break;
        default: {
            char buf[96];
            std::snprintf(buf, sizeof buf, "card: unknown command %02x %02x%02x%02x%02x %02x%02x%02x", cmd[0], cmd[1],
                          cmd[2], cmd[3], cmd[4], cmd[5], cmd[6], cmd[7]);
            log(buf);
            break;
        }
    }
    if (len == 0) return finish(cpu);
    set_reg32(kRomCtrl, ctl | kReady);
    pump_dma(cpu);
}

// ---- Backup memory ----------------------------------------------------------------------------------

enum Request : uint32_t {
    kReqIdentify = 2, kReqRead = 6, kReqWrite = 7, kReqProgram = 8, kReqVerify = 9,
    kReqErasePage = 10, kReqEraseSector = 11, kReqEraseChip = 12, kReqReadStatus = 13, kReqWriteStatus = 14,
    kReqEraseSubsector = 15,
};
enum Result : uint32_t { kSuccess = 0, kFailure = 1, kInvalidParam = 2 };

void backup_open(uint32_t size) {
    backup.assign(size, 0xFF);  // an erased chip
    if (save_path.empty()) return;
    std::ifstream f(save_path, std::ios::binary);
    if (!f) return;
    const std::vector<uint8_t> data((std::istreambuf_iterator<char>(f)), {});
    std::copy_n(data.begin(), std::min<size_t>(data.size(), size), backup.begin());
    char buf[96];
    std::snprintf(buf, sizeof buf, "card: save data loaded (%zu bytes, chip %u bytes)", data.size(), size);
    log(buf);
}

void backup_flush() {
    if (save_path.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(save_path.parent_path(), ec);
    std::filesystem::path tmp = save_path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(backup.data()), static_cast<std::streamsize>(backup.size()));
        if (!f) {
            log("card: cannot write the save file " + path_text(tmp));
            return;
        }
    }
    std::filesystem::rename(tmp, save_path, ec);
    if (ec) log("card: cannot replace the save file " + path_text(save_path) + ": " + ec.message());
}

}  // namespace

void card_reset() {
    regs.fill(0);
    buffer.clear();
    pos = 0;
    backup.clear();
    card_stats = {};
}

uint32_t card_read_reg(uint32_t offset) { return reg32(offset & 0x1C); }

void card_write_reg(recomp::Cpu& cpu, uint32_t offset, uint32_t value, uint32_t mask) {
    offset &= 0x1C;
    const uint32_t old = reg32(offset);
    uint32_t v = (old & ~mask) | (value & mask);
    if (offset == kRomCtrl) {
        v = (v & ~kReady) | (old & kReady);  // read-only
        v |= old & kReset;                   // stays set once released
        set_reg32(offset, v);
        if ((mask & 0xFF000000u) && (value & kStart)) start_transfer(cpu);
        return;
    }
    set_reg32(offset, v);
}

uint32_t card_read_data(recomp::Cpu& cpu) {
    if (pos >= buffer.size()) return 0xFFFFFFFFu;
    uint32_t v = 0;
    for (int b = 0; b < 4; ++b) v |= uint32_t{buffer[pos + b]} << (8 * b);
    pos += 4;
    if (pos >= buffer.size()) finish(cpu);
    return v;
}

void card_dma_armed(recomp::Cpu& cpu) { pump_dma(cpu); }

void card_set_save_path(const std::filesystem::path& path) { save_path = path; }

uint32_t card_backup_request(recomp::Cpu& cpu, uint32_t request, uint32_t command) {
    const uint32_t type = recomp::read32(cpu, command + 0x04);
    const uint32_t src = recomp::read32(cpu, command + 0x0C), dst = recomp::read32(cpu, command + 0x10);
    const uint32_t len = recomp::read32(cpu, command + 0x14);
    const uint32_t size_log2 = (type >> 8) & 0xFF;
    if (request == kReqIdentify || request == kReqReadStatus || request == kReqWriteStatus) return kSuccess;
    if (size_log2 == 0 || size_log2 > 24) {
        log_once("card: backup request without a known chip type", type);
        return kFailure;
    }
    if (backup.size() != (1u << size_log2)) backup_open(1u << size_log2);
    const uint32_t size = static_cast<uint32_t>(backup.size());
    const uint32_t off = request == kReqRead ? src : dst;
    if (request != kReqEraseChip && (len > size || off > size - len)) return kInvalidParam;
    switch (request) {
        case kReqRead:
            for (uint32_t i = 0; i < len; ++i) recomp::write8(cpu, dst + i, backup[off + i]);
            ++card_stats.backup_reads;
            return kSuccess;
        case kReqWrite:
        case kReqProgram:
            for (uint32_t i = 0; i < len; ++i) backup[off + i] = recomp::read8(cpu, src + i);
            ++card_stats.backup_writes;
            backup_flush();
            return kSuccess;
        case kReqVerify:
            for (uint32_t i = 0; i < len; ++i)
                if (backup[off + i] != recomp::read8(cpu, src + i)) return kFailure;
            return kSuccess;
        case kReqErasePage:
        case kReqEraseSector:
        case kReqEraseSubsector:
            std::fill_n(backup.begin() + off, len, 0xFF);
            backup_flush();
            return kSuccess;
        case kReqEraseChip:
            std::fill(backup.begin(), backup.end(), 0xFF);
            backup_flush();
            return kSuccess;
        default:
            log_once("card: backup request not emulated", request);
            return kSuccess;
    }
}

}  // namespace ds
