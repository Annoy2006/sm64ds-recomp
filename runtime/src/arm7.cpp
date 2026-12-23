#include "arm7.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "card.hpp"
#include "hw.hpp"
#include "log.hpp"
#include "pxi.hpp"
#include "snd_driver.hpp"

namespace ds {

Arm7Input arm7_input;
Arm7Stats arm7_stats;

namespace {

enum Tag : uint32_t {
    kTagNvram = 4, kTagRtc = 5, kTagTouch = 6, kTagSound = 7, kTagPm = 8, kTagMic = 9, kTagCard = 11,
};
constexpr uint32_t kFlag = 1u << 5;

// Shared main RAM (NitroSDK OSSystemWork and friends).
constexpr uint32_t kCallbackReadyArm7 = 0x027FFF8C;  // pxiHandleChecker[PXI_PROC_ARM7]
constexpr uint32_t kVBlankCount = 0x027FFC3C;        // HW_VBLANK_COUNT_BUF
constexpr uint32_t kButtonsXY = 0x027FFFA8;          // HW_BUTTON_XY_BUF
constexpr uint32_t kTouchRaw = 0x027FFFAA;           // HW_TOUCHPANEL_BUF
constexpr uint32_t kRtcDate = 0x027FFDE8, kRtcTime = 0x027FFDEC;
// Tags the ARM7 program serves: SYSTEM, NVRAM, RTC, TOUCHPANEL, SOUND, PM, MIC, WM, FS (card), OS, CTRDG, CARD.
constexpr uint32_t kReadyTags = 0x7FF8;

uint32_t card_command = 0;      // address of the CARDiCommandArg block (CARD_REQ_INIT)
bool card_expect_command = false;
std::array<uint32_t, 32> spi_command{};  // per SPI-style tag: the command of the request being received
std::array<uint32_t, 32> spi_params{};   // per SPI-style tag: the parameter of the request's first word

// Touch screen (SPI_PXI_COMMAND_TP_*): auto sampling sends `tp_frequency` samples per frame (0: off).
enum TpCommand : uint32_t { kTpSampling = 0, kTpAutoOn = 1, kTpAutoOff = 2, kTpSetupStability = 3, kTpAutoSampling = 0x10 };
enum SpiResult : uint32_t { kSpiSuccess = 0, kSpiIllegalStatus = 3 };
uint32_t tp_frequency = 0;

// Power management (SPI_PXI_COMMAND_PM_*, NitroSDK PM.c). Register 0 of the power chip: sound amplifier on
// (bit 0), both backlights on (bits 2, 3); register 1: battery fine; registers 2 and 3: microphone off.
enum PmCommand : uint32_t { kPmSync = 0x60, kPmUtility = 0x63, kPmRegRead = 0x65, kPmGetBlink = 0x67, kPmReg0Value = 0x70 };
constexpr std::array<uint8_t, 4> kPmRegisters = {0x0D, 0x00, 0x00, 0x00};

// Sound: the driver's shared work (finishCommandTag first) and the alarms that pace the ARM9's sound code.
struct Alarm {
    uint32_t tick = 0, period = 0, id = 0;
    bool active = false;
    uint64_t next = 0;
};
constexpr uint64_t kTickCycles = 64;  // OS ticks: the bus clock / 64
uint32_t sound_shared_work = 0;
std::array<Alarm, 8> alarms;

// The SDK's sound command IDs changed between its versions (commands were added in the middle of the
// list). SND_CommandInit sends SHARED_WORK alone in the very first list in all of them, so its ID there
// tells the version: 29 from about 2006 on (NitroSDK 3 and later), 27 in 2005 (e.g. Advance Wars: Dual
// Strike: no PREPARE_SEQ, START_PREPARED_SEQ), 25 in 2004 (Super Mario 64 DS: also no SKIP_SEQ and no
// MASTER_PAN; inferred from the arguments the game sends: its timer, PCM channel, capture, alarm and output
// selector commands fit only these places, and 19 comes with 0x3000, a surround decay (0-0x7FFF), not a
// master volume (0-127); after SHARED_WORK, 27 clears the range a sequence lay in, 28 the one of a bank,
// 29 (the most frequent) the one of wave archives, so READ_DRIVER_INFO comes first, at 26, never seen).
// Before the first list the newest numbering applies.
using C = SndCmd;
constexpr std::array<SndCmd, 34> kIdsModern = {
    C::StartSeq, C::StopSeq, C::PrepareSeq, C::StartPreparedSeq, C::PauseSeq, C::SkipSeq, C::PlayerParam,
    C::TrackParam, C::MuteTrack, C::AllocatableChannel, C::PlayerLocalVar, C::PlayerGlobalVar, C::StartTimer,
    C::StopTimer, C::SetupChannelPcm, C::SetupChannelPsg, C::SetupChannelNoise, C::SetupCapture, C::SetupAlarm,
    C::ChannelTimer, C::ChannelVolume, C::ChannelPan, C::SurroundDecay, C::MasterVolume, C::MasterPan,
    C::OutputSelector, C::LockChannel, C::UnlockChannel, C::StopUnlockedChannel, C::SharedWork, C::InvalidateSeq,
    C::InvalidateBank, C::InvalidateWave, C::ReadDriverInfo};
constexpr std::array<SndCmd, 32> kIds2005 = {
    C::StartSeq, C::StopSeq, C::PauseSeq, C::SkipSeq, C::PlayerParam, C::TrackParam, C::MuteTrack,
    C::AllocatableChannel, C::PlayerLocalVar, C::PlayerGlobalVar, C::StartTimer, C::StopTimer, C::SetupChannelPcm,
    C::SetupChannelPsg, C::SetupChannelNoise, C::SetupCapture, C::SetupAlarm, C::ChannelTimer, C::ChannelVolume,
    C::ChannelPan, C::SurroundDecay, C::MasterVolume, C::MasterPan, C::OutputSelector, C::LockChannel,
    C::UnlockChannel, C::StopUnlockedChannel, C::SharedWork, C::InvalidateSeq, C::InvalidateBank, C::InvalidateWave,
    C::ReadDriverInfo};
constexpr std::array<SndCmd, 30> kIds2004 = {
    C::StartSeq, C::StopSeq, C::PauseSeq, C::PlayerParam, C::TrackParam, C::MuteTrack, C::AllocatableChannel,
    C::PlayerLocalVar, C::PlayerGlobalVar, C::StartTimer, C::StopTimer, C::SetupChannelPcm, C::SetupChannelPsg,
    C::SetupChannelNoise, C::SetupCapture, C::SetupAlarm, C::ChannelTimer, C::ChannelVolume, C::ChannelPan,
    C::SurroundDecay, C::MasterVolume, C::OutputSelector, C::LockChannel, C::UnlockChannel, C::StopUnlockedChannel,
    C::SharedWork, C::ReadDriverInfo, C::InvalidateSeq, C::InvalidateBank, C::InvalidateWave};
static_assert(kIdsModern[29] == C::SharedWork && kIds2005[27] == C::SharedWork && kIds2004[25] == C::SharedWork);
static_assert(kIds2004[19] == C::SurroundDecay && kIds2004[20] == C::MasterVolume && kIds2004[21] == C::OutputSelector &&
              kIds2004[27] == C::InvalidateSeq && kIds2004[28] == C::InvalidateBank && kIds2004[29] == C::InvalidateWave);

struct SoundIds {
    uint32_t shared_work;
    const SndCmd* map;
    uint32_t count;
    const char* name;
};
const std::array<SoundIds, 3> kSoundIds = {{
    {29, kIdsModern.data(), kIdsModern.size(), "NitroSDK 3 and later"},
    {27, kIds2005.data(), kIds2005.size(), "NitroSDK of 2005"},
    {25, kIds2004.data(), kIds2004.size(), "NitroSDK of 2004"},
}};
const SoundIds* sound_ids = &kSoundIds[0];  // nullptr: numbering not known, commands ignored
bool sound_first_list = true;
std::array<bool, 64> sound_logged{};
int sound_log_lines = 0;

SndCmd sound_cmd(uint32_t id) { return sound_ids && id < sound_ids->count ? sound_ids->map[id] : SndCmd::Unknown; }

void send(recomp::Cpu& cpu, uint32_t tag, uint32_t data, bool flag = false) {
    ++arm7_stats.replies;
    pxi_arm7_send(cpu, tag | (flag ? kFlag : 0) | (data << 6));
}

void log_request(uint32_t tag, uint32_t word, const char* what) {
    static std::array<int, 32> shown{};
    if (++shown[tag] > 12) return;
    char buf[128];
    std::snprintf(buf, sizeof buf, "arm7: %s request %08x (tag %u %s, data %07x)%s", what, word, tag, pxi_tag_name(tag),
                  word >> 6, shown[tag] == 12 ? " - further ones not shown" : "");
    log(buf);
}

uint32_t bcd(int v) { return static_cast<uint32_t>(v / 10 * 16 + v % 10); }

void rtc_request(recomp::Cpu& cpu, uint32_t data) {
    const uint32_t cmd = (data >> 8) & 0x7F;
    if (cmd >= 0x10 && cmd <= 0x12) {  // read date and time, date, time
        const std::time_t now = std::time(nullptr);
        const std::tm* tm = std::localtime(&now);
        if (tm) {
            recomp::write32(cpu, kRtcDate, bcd(tm->tm_year % 100) | (bcd(tm->tm_mon + 1) << 8) | (bcd(tm->tm_mday) << 16) |
                                               (static_cast<uint32_t>(tm->tm_wday) << 24));
            recomp::write32(cpu, kRtcTime, (bcd(tm->tm_hour) | (tm->tm_hour >= 12 ? 0x40u : 0)) | (bcd(tm->tm_min) << 8) |
                                               (bcd(tm->tm_sec) << 16));
        }
    } else if (cmd != 0x00 && cmd != 0x01 && cmd != 0x27) {
        log_request(kTagRtc, kTagRtc | (data << 6), "clock");
    }
    send(cpu, kTagRtc, cmd << 8);  // command, result 0 (success)
}

// The touch screen's state as the ARM7 leaves it in shared RAM (SPITpData: x and y raw in bits 0-11 and
// 12-23, bit 24 touched). Raw values are 16 per pixel, matching the calibration firmware_boot stores.
void tp_store_sample(recomp::Cpu& cpu) {
    uint32_t raw = 0;
    if (arm7_input.touching)
        raw = (static_cast<uint32_t>(arm7_input.touch_x) * 16) | ((static_cast<uint32_t>(arm7_input.touch_y) * 16) << 12) |
              (1u << 24);
    recomp::write16(cpu, kTouchRaw, static_cast<uint16_t>(raw));
    recomp::write16(cpu, kTouchRaw + 2, static_cast<uint16_t>(raw >> 16));
}

// Touch screen requests (NitroSDK TP.c): sample once, start/stop auto sampling, stability setting.
uint32_t tp_request(recomp::Cpu& cpu, uint32_t cmd, uint32_t word0_param) {
    switch (cmd) {
        case kTpSampling: tp_store_sample(cpu); return kSpiSuccess;
        case kTpAutoOn:  // first word: samples per frame; second word: the line of the first sample
            if (tp_frequency) return kSpiIllegalStatus;
            tp_frequency = std::max<uint32_t>(1, word0_param & 0xFF);
            return kSpiSuccess;
        case kTpAutoOff:
            if (!tp_frequency) return kSpiIllegalStatus;
            tp_frequency = 0;
            return kSpiSuccess;
        case kTpSetupStability: return kSpiSuccess;  // retries and range of the ARM7's sampling: nothing to do
        default: return ~0u;
    }
}

// NVRAM, touch screen, power management and microphone use the SPI request format: data bit 25 marks a
// request's first word (the command in bits 8-14, a parameter in bits 0-7), bit 24 its last. The reply:
// bit 24, the command in bits 8-14, the result in bits 0-7 (0: success).
void spi_request(recomp::Cpu& cpu, uint32_t tag, uint32_t data) {
    if (data & (1u << 25)) {
        spi_command[tag] = (data >> 8) & 0x7F;
        spi_params[tag] = data & 0xFF;
    }
    if (!(data & (1u << 24))) return;
    const uint32_t cmd = spi_command[tag];
    uint32_t result = ~0u;
    if (tag == kTagTouch) {
        result = tp_request(cpu, cmd, spi_params[tag]);
    } else if (tag == kTagPm) {
        if (cmd == kPmRegRead && spi_params[tag] < kPmRegisters.size()) {  // the value comes as REGnVALUE
            const uint32_t reg = spi_params[tag];
            send(cpu, tag, (1u << 24) | ((kPmReg0Value + reg) << 8) | kPmRegisters[reg]);
            return;
        }
        if (cmd == kPmSync || cmd == kPmUtility || cmd == kPmGetBlink) result = kSpiSuccess;  // blink: off
    }
    if (result == ~0u) {  // not known: answered with success, so that the game goes on
        log_request(tag, tag | (data << 6), "SPI");
        result = kSpiSuccess;
    }
    send(cpu, tag, (1u << 24) | (cmd << 8) | result);
}

void card_request(recomp::Cpu& cpu, uint32_t data) {
    if (card_expect_command) {
        card_expect_command = false;
        card_command = data;
        recomp::write32(cpu, card_command, 0);
    } else if (data == 0) {  // CARD_REQ_INIT: the command block's address follows
        card_expect_command = true;
        return;
    } else if (card_command) {
        recomp::write32(cpu, card_command, card_backup_request(cpu, data, card_command));
    }
    send(cpu, kTagCard, 0, true);
}

void reschedule_alarms() {
    uint64_t next = kNever;
    for (const Alarm& a : alarms)
        if (a.active && a.next < next) next = a.next;
    schedule(kEventArm7, next);
}

void sound_command(uint32_t id, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    ++arm7_stats.sound_commands[id & 63];
    const SndCmd cmd = sound_cmd(id);
    // The first command of each ID with its arguments: shows whether the numbering fits the game.
    if (!sound_logged[id & 63] && sound_log_lines < 40) {
        sound_logged[id & 63] = true;
        ++sound_log_lines;
        char buf[160];
        std::snprintf(buf, sizeof buf, "arm7: sound command %u (%s): %08x %08x %08x %08x", id, snd_cmd_name(cmd), a0, a1,
                      a2, a3);
        log(buf);
    }
    switch (cmd) {
        case SndCmd::StartTimer:
        case SndCmd::StopTimer:  // channels a0, captures a1 (the driver's), alarms a2
            for (uint32_t i = 0; i < alarms.size(); ++i) {
                if (!(a2 & (1u << i))) continue;
                Alarm& a = alarms[i];
                a.active = cmd == SndCmd::StartTimer;
                a.next = sched.now + uint64_t{a.tick ? a.tick : a.period} * kTickCycles;
            }
            reschedule_alarms();
            snd_command(cmd, a0, a1, a2, a3);
            break;
        case SndCmd::SetupAlarm:
            if (a0 < alarms.size()) alarms[a0] = {a1, a2, a3 & 0xFF, false, 0};
            break;
        case SndCmd::SharedWork:
            sound_shared_work = a0;
            snd_command(cmd, a0, a1, a2, a3);
            break;
        default: snd_command(cmd, a0, a1, a2, a3); break;
    }
}

bool main_ram(uint32_t a) { return a >= 0x02000000 && a < 0x02400000 && (a & 3) == 0; }

// The first list: SHARED_WORK alone, with the address of the work in main RAM (its finishCommandTag 0).
// Should a version send more in it, a command with one of the known SHARED_WORK IDs and such an address
// is taken.
void first_sound_list(recomp::Cpu& cpu, uint32_t list) {
    sound_first_list = false;
    auto plausible = [&](uint32_t work) { return main_ram(work) && recomp::read32(cpu, work) == 0; };
    const SoundIds* found = nullptr;
    uint32_t work = 0, first_id = 0, count = 0;
    for (uint32_t c = list; c && count < 64; c = recomp::read32(cpu, c), ++count) {
        const uint32_t id = recomp::read32(cpu, c + 4), a0 = recomp::read32(cpu, c + 8);
        if (count == 0) first_id = id, work = a0;
        for (const SoundIds& ids : kSoundIds)
            if (!found && ids.shared_work == id && plausible(a0)) found = &ids, work = a0;
    }
    char buf[192];
    if (found) {
        sound_ids = found;
        sound_shared_work = work;
        std::snprintf(buf, sizeof buf, "arm7: sound shared work at %08x (command %u: %s)", work, found->shared_work, found->name);
    } else if (count == 1 && plausible(work)) {
        sound_ids = nullptr;
        sound_shared_work = work;
        snd_command(SndCmd::SharedWork, work, 0, 0, 0);
        std::snprintf(buf, sizeof buf, "arm7: sound shared work at %08x (command %u: a numbering not known, sound commands ignored)",
                      work, first_id);
    } else {
        std::snprintf(buf, sizeof buf, "arm7: the first sound command list (%08x, %u commands, the first %u) does not set the shared work",
                      list, count, first_id);
    }
    log(buf);
}

void sound_request(recomp::Cpu& cpu, uint32_t data) {
    if (data == 0) return;  // "process the commands now": they already were
    ++arm7_stats.sound_lists;
    if (sound_first_list) first_sound_list(cpu, data);
    snd_list_begin();
    int guard = 0;
    for (uint32_t c = data; c && guard < 4096; c = recomp::read32(cpu, c), ++guard)
        sound_command(recomp::read32(cpu, c + 4), recomp::read32(cpu, c + 8), recomp::read32(cpu, c + 12),
                      recomp::read32(cpu, c + 16), recomp::read32(cpu, c + 20));
    snd_list_end();
    // The ARM9 waits for each list by its tag: finishCommandTag counts the lists done.
    if (sound_shared_work) recomp::write32(cpu, sound_shared_work, recomp::read32(cpu, sound_shared_work) + 1);
}

void receive(recomp::Cpu& cpu, uint32_t word) {
    const uint32_t tag = word & 0x1F, data = word >> 6;
    ++arm7_stats.words_by_tag[tag];
    switch (tag) {
        case kTagRtc: rtc_request(cpu, data); break;
        case kTagNvram:
        case kTagTouch:
        case kTagPm:
        case kTagMic: spi_request(cpu, tag, data); break;
        case kTagSound: sound_request(cpu, data); break;
        case kTagCard:
            if (word & kFlag) card_request(cpu, data);
            else log_request(tag, word, "card");
            break;
        default: log_request(tag, word, "unknown"); break;
    }
}

// PXI_Init: the ARM9 echoes the ARM7's sync value, and the ARM7 counts it down from 7 to 0.
void handshake(recomp::Cpu& cpu, uint8_t bits, bool) {
    if (bits == pxi.sync_in && pxi.sync_in > 0) pxi_arm7_set_sync(cpu, static_cast<uint8_t>(pxi.sync_in - 1), false);
}

}  // namespace

const char* pxi_tag_name(uint32_t tag) {
    static const char* const names[] = {"EX", "USER_0", "USER_1", "SYSTEM", "NVRAM", "RTC", "TOUCHPANEL", "SOUND",
                                        "PM", "MIC", "WM", "FS", "OS", "CTRDG", "CARD", "WVR", "CTRDG_Ex", "CTRDG_PHI"};
    return tag < std::size(names) ? names[tag] : "?";
}

void arm7_reset(recomp::Cpu& cpu) {
    arm7_stats = {};
    card_command = 0;
    card_expect_command = false;
    spi_command.fill(0);
    spi_params.fill(0);
    tp_frequency = 0;
    sound_shared_work = 0;
    sound_ids = &kSoundIds[0];
    sound_first_list = true;
    sound_logged = {};
    sound_log_lines = 0;
    alarms = {};
    snd_reset();
    schedule(kEventArm7, kNever);
    pxi.arm7_receive = receive;
    pxi.arm7_sync = handshake;
    pxi_arm7_set_sync(cpu, 7, false);
    recomp::write32(cpu, kCallbackReadyArm7, kReadyTags);
    recomp::write16(cpu, kButtonsXY, 0x2C00);
}

void arm7_vblank(recomp::Cpu& cpu) {
    recomp::write32(cpu, kVBlankCount, recomp::read32(cpu, kVBlankCount) + 1);
    // EXTKEYIN as the ARM7 copies it (bit 10 X, 11 Y, 13 debug, 15 lid closed; buttons active low).
    uint16_t xy = 0x2C00;
    if (arm7_input.button_x) xy &= ~0x0400;
    if (arm7_input.button_y) xy &= ~0x0800;
    if (arm7_input.lid_closed) xy |= 0x8000;
    recomp::write16(cpu, kButtonsXY, xy);
    // Auto sampling: the ARM7 samples `frequency` times per frame and reports each sample.
    for (uint32_t i = 0; i < tp_frequency; ++i) {
        tp_store_sample(cpu);
        send(cpu, kTagTouch, (1u << 24) | (kTpAutoSampling << 8));
    }
}

void arm7_event(recomp::Cpu& cpu) {
    const uint64_t now = sched.event_time;
    for (uint32_t i = 0; i < alarms.size(); ++i) {
        Alarm& a = alarms[i];
        if (!a.active || a.next > now) continue;
        ++arm7_stats.alarm_messages;
        send(cpu, kTagSound, i | (a.id << 8));
        if (!a.period) {
            a.active = false;
            continue;
        }
        a.next += uint64_t{a.period} * kTickCycles;
        if (a.next <= now) a.next = now + uint64_t{a.period} * kTickCycles;
    }
    reschedule_alarms();
}

std::string arm7_summary() {
    std::string s = "PXI words from the ARM9 by tag:";
    for (uint32_t t = 0; t < 32; ++t)
        if (arm7_stats.words_by_tag[t]) s += " " + std::string(pxi_tag_name(t)) + "=" + std::to_string(arm7_stats.words_by_tag[t]);
    s += "\nsound command lists: " + std::to_string(arm7_stats.sound_lists) + ", alarm messages: " +
         std::to_string(arm7_stats.alarm_messages) + ", commands by id:";
    for (uint32_t i = 0; i < 64; ++i)
        if (arm7_stats.sound_commands[i]) s += " " + std::to_string(i) + "=" + std::to_string(arm7_stats.sound_commands[i]);
    return s + "\n" + snd_summary();
}

}  // namespace ds
