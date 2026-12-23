// The ARM7's sound driver (high-level emulation): see snd_driver.hpp. The structure follows the decompiled
// driver of Advance Wars: Dual Strike (CC0) function by function; the names in the comments are its names.
#include "snd_driver.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>

#include "hw.hpp"
#include "log.hpp"
#include "memory.hpp"
#include "spu.hpp"

namespace ds {

SndStats snd_stats;

namespace {

// ---- Main RAM (where the ARM9 puts sequences, banks, waves and the shared work) -------------------------
bool in_ram(uint32_t a) { return (a >> 24) == 0x02 && !mem.main_ram.empty(); }
uint8_t r8(uint32_t a) {
    if (!in_ram(a)) {
        ++snd_stats.bad_reads;
        return 0;
    }
    return mem.main_ram[a & (mem.main_ram.size() - 1)];
}
uint16_t r16(uint32_t a) { return static_cast<uint16_t>(r8(a) | r8(a + 1) << 8); }
uint32_t r32(uint32_t a) { return r16(a) | static_cast<uint32_t>(r16(a + 2)) << 16; }
void w8(uint32_t a, uint8_t v) {
    if (in_ram(a)) mem.main_ram[a & (mem.main_ram.size() - 1)] = v;
}
void w16(uint32_t a, uint16_t v) {
    w8(a, static_cast<uint8_t>(v));
    w8(a + 1, static_cast<uint8_t>(v >> 8));
}
void w32(uint32_t a, uint32_t v) {
    w16(a, static_cast<uint16_t>(v));
    w16(a + 2, static_cast<uint16_t>(v >> 16));
}

// ---- Tables ---------------------------------------------------------------------------------------------
struct Tables {
    std::array<int16_t, 128> decibels{};  // gSndVolumeDecibels: tenths of dB for volume 0-127
    std::array<int8_t, 33> sine{};        // gSndSineQuarterTable: a quarter of 128 steps and the peak
    std::array<uint16_t, 768> pitch{};    // BIOS GetPitchTable: 2^(i/768) - 1, in 1/65536
    std::array<uint8_t, 724> volume{};    // BIOS GetVolumeTable: hardware volume for -72.3..0 dB
};
const Tables& tables() {
    static const Tables t = [] {
        Tables x;
        x.decibels[0] = -723;
        for (int i = 1; i < 128; ++i)
            x.decibels[i] = static_cast<int16_t>(std::lround(200.0 * std::log10(i / 127.0)));
        for (int i = 0; i <= 32; ++i)
            x.sine[i] = static_cast<int8_t>(std::lround(127.0 * std::sin(i * 3.14159265358979323846 / 64.0)));
        for (int i = 0; i < 768; ++i)
            x.pitch[i] = static_cast<uint16_t>(std::lround(65536.0 * (std::pow(2.0, i / 768.0) - 1.0)));
        for (int i = 0; i < 724; ++i) {
            const int db = i - 723;
            const int mult = db < -240 ? 16 : db < -120 ? 4 : db < -60 ? 2 : 1;
            const long v = std::lround(127.0 * std::pow(10.0, db / 200.0) * mult);
            x.volume[i] = static_cast<uint8_t>(std::clamp<long>(v, 0, 127));
        }
        return x;
    }();
    return t;
}
// gSndAttackTable (settings 127 down to 109) and gSndExChannelAllocOrder, as in the NitroSDK.
constexpr std::array<uint8_t, 19> kAttack = {0x00, 0x01, 0x05, 0x0E, 0x1A, 0x26, 0x33, 0x3F, 0x49, 0x54,
                                             0x5C, 0x64, 0x6D, 0x74, 0x7B, 0x7F, 0x84, 0x89, 0x8F};
constexpr std::array<uint8_t, 16> kAllocOrder = {4, 5, 6, 7, 2, 0, 3, 1, 8, 9, 10, 11, 14, 12, 15, 13};
constexpr std::array<int, 4> kShiftBits = {0, 1, 2, 4};

int decibels(int v) { return tables().decibels[std::clamp(v, 0, 127)]; }

enum { kLfoPitch = 0, kLfoVolume = 1, kLfoPan = 2 };
enum { kTypePcm = 0, kTypePsg = 1, kTypeNoise = 2 };
enum { kEnvAttack = 0, kEnvDecay = 1, kEnvSustain = 2, kEnvRelease = 3 };
enum { kStolen = 0, kDone = 1 };
enum { kSyncStart = 1, kSyncStop = 2, kSyncTimer = 4, kSyncVolume = 8, kSyncPan = 16 };
constexpr uint16_t kPsgTimer = 0x1F46;  // middle C for PSG and noise
constexpr int kSilent = -723;

// ---- Structures -----------------------------------------------------------------------------------------
struct Lfo {
    uint8_t target, speed, depth, range;
    uint16_t delay;
};
struct ChannelLfo {
    Lfo param;
    uint16_t delay_counter, counter;
};
struct WaveParam {
    uint8_t format = 0, loop = 0;
    uint16_t rate = 0, timer = 0, loop_start = 0;
    uint32_t loop_length = 0;
};

// SndExChannel: a hardware channel as the driver allocates it.
struct ExChannel {
    uint8_t id = 0, type = 0, env_status = 0;
    bool active = false, start = false, auto_sweep = false;
    uint8_t sync = 0, pan_range = 0, original_key = 0, key = 0, velocity = 0;
    int8_t init_pan = 0, user_pan = 0;
    int16_t user_decay = 0, user_decay2 = 0, user_pitch = 0, sweep_pitch = 0;
    int32_t env_attenuation = 0, sweep_counter = 0, sweep_length = 0, length = 0;
    uint8_t attack = 0, sustain = 0, priority = 0, pan = 0;
    uint16_t decay = 0, release = 0, volume = 0, timer = 0;
    ChannelLfo lfo{};
    WaveParam wave;
    uint32_t data = 0;  // PCM: sample address; PSG: duty
    int owner = -1;     // track (index) whose callback it has, -1: none
    int next = -1;      // next channel of the same track
};

// SndTrack and SndPlayer in the ARM7's byte layout: the ARM9 writes parameters by offset into them
// (SND_COMMAND_PLAYER_PARAM, TRACK_PARAM).
enum : uint8_t {
    kActive = 1, kNoteWait = 2, kMute = 4, kTie = 8, kNoteFinished = 16, kPortamento = 32, kCompare = 64,
    kMaskSet = 128,
};
struct Track {
    uint8_t flags;
    uint8_t pan_range;
    uint16_t program;
    uint8_t volume, volume2;
    int8_t pitch_bend;
    uint8_t bend_range;
    int8_t pan, ext_pan;
    int16_t ext_fader, ext_pitch;
    uint8_t attack, decay, sustain, release, priority;
    int8_t transpose;
    uint8_t porta_key, porta_time;
    int16_t sweep_pitch;
    Lfo lfo;
    uint16_t channel_mask;
    int32_t wait;
    uint32_t base, cursor;
    uint32_t call_stack[3];
    uint8_t loop_count[3];
    uint8_t call_depth;
    int32_t channels;  // first channel (index), -1: none
};
static_assert(offsetof(Track, volume) == 4 && offsetof(Track, ext_fader) == 0x0A && offsetof(Track, attack) == 0x0E);
static_assert(offsetof(Track, lfo) == 0x18 && offsetof(Track, channel_mask) == 0x1E && offsetof(Track, wait) == 0x20);
static_assert(offsetof(Track, call_depth) == 0x3B && sizeof(Track) == 0x40);

struct Player {
    uint8_t active, paused, number, waiting;  // waiting: prepared, not started (SDK 3 and later)
    uint8_t priority, volume;
    int16_t ext_fader;
    uint8_t tracks[16];
    uint16_t tempo, tempo_ratio, tempo_counter, pad;
    uint32_t bank;
};
static_assert(offsetof(Player, priority) == 4 && offsetof(Player, tracks) == 8 && offsetof(Player, tempo) == 0x18);
static_assert(offsetof(Player, bank) == 0x20 && sizeof(Player) == 0x24);

struct Note {
    uint8_t type = 0;
    uint16_t wave_no = 0, wave_arc = 0;
    uint8_t original_key = 60, attack = 127, decay = 127, sustain = 127, release = 127, pan = 64;
};

struct Driver {
    std::array<ExChannel, 16> ch{};
    std::array<Player, 16> players{};
    std::array<Track, 32> tracks{};
    uint32_t locked = 0, weak_locked = 0;
    uint32_t shared_work = 0;
    uint32_t seed = 0x12345678;
    int32_t pan_override = -1;
    std::array<uint8_t, 16> channel_pan{};
    // Surround decay (SndHw_SetPanEdgeAttenuation): channels panned far to one side get quieter; not 1 and 3,
    // which play captured sound back.
    int32_t surround_decay = 0;
    std::array<uint8_t, 16> channel_volume{};
    uint64_t next = 0;
    int logged_starts = 0;
};
Driver drv;

uint16_t next_random() {
    drv.seed = drv.seed * 0x19660D + 0x3C6EF35F;
    return static_cast<uint16_t>(drv.seed >> 16);
}

// ---- Hardware (SndHw_*): channel timers are periods here, the register holds 0x10000 - period ------------
constexpr uint32_t kPanScaleMask = 0xFFF5;
int scale_volume_for_pan(int volume, int pan) {
    const int64_t d = drv.surround_decay;
    if (pan < 24) return static_cast<int>(volume * (d * (pan + 40) + (0x7FFF - d) * 64) >> 21);
    if (pan > 104) return static_cast<int>(volume * (-d * (pan - 40) + (d + 0x7FFF) * 64) >> 21);
    return volume;
}
// The volume register for volume at the pan register's value.
uint8_t hw_volume(int i, int volume, int pan) {
    drv.channel_volume[i] = static_cast<uint8_t>(volume);
    if (drv.surround_decay > 0 && (kPanScaleMask >> i & 1)) volume = scale_volume_for_pan(volume, pan);
    return static_cast<uint8_t>(volume & 0x7F);
}
uint8_t hw_pan(int i, int pan) {
    drv.channel_pan[i] = static_cast<uint8_t>(pan & 0x7F);
    return static_cast<uint8_t>(drv.pan_override >= 0 ? drv.pan_override & 0x7F : pan & 0x7F);
}
void hw_setup(int i, uint8_t format, int volume, int shift, int timer, int pan) {
    spu_stop(i);
    SpuChannel& c = spu.ch[i];
    c.format = format;
    c.pan = hw_pan(i, pan);
    c.volume = hw_volume(i, volume, c.pan);
    c.shift = static_cast<uint8_t>(shift & 3);
    c.timer = static_cast<uint16_t>(0x10000 - timer);
    c.hold = false;
}
void hw_setup_pcm(int i, uint32_t addr, int format, int repeat, int loop_start, uint32_t length, int volume, int shift,
                  int timer, int pan) {
    hw_setup(i, static_cast<uint8_t>(format & 3), volume, shift, timer, pan);
    SpuChannel& c = spu.ch[i];
    c.source = addr & 0x07FFFFFC;
    c.repeat = static_cast<uint8_t>(repeat & 3);
    c.loop_start = static_cast<uint16_t>(loop_start);
    c.length = length & 0x3FFFFF;
}
void hw_setup_psg(int i, int duty, int volume, int shift, int timer, int pan) {
    hw_setup(i, kSpuPsg, volume, shift, timer, pan);
    spu.ch[i].duty = static_cast<uint8_t>(duty & 7);
}
void hw_set_timer(int i, int timer) { spu.ch[i].timer = static_cast<uint16_t>(0x10000 - timer); }
void hw_set_volume(int i, int volume, int shift) {
    spu.ch[i].volume = hw_volume(i, volume, spu.ch[i].pan);
    spu.ch[i].shift = static_cast<uint8_t>(shift & 3);
}
void hw_set_pan(int i, int pan) {
    spu.ch[i].pan = hw_pan(i, pan);
    if (drv.surround_decay > 0 && (kPanScaleMask >> i & 1))
        spu.ch[i].volume = static_cast<uint8_t>(scale_volume_for_pan(drv.channel_volume[i], spu.ch[i].pan) & 0x7F);
}
void hw_set_surround_decay(int decay) {
    drv.surround_decay = decay;
    for (int i = 0; i < 16; ++i)
        if (kPanScaleMask >> i & 1)
            spu.ch[i].volume = static_cast<uint8_t>(scale_volume_for_pan(drv.channel_volume[i], spu.ch[i].pan) & 0x7F);
}
bool hw_busy(int i) { return spu.ch[i].busy; }

// ---- LFO, sine ------------------------------------------------------------------------------------------
void lfo_init(Lfo& l) { l = {kLfoPitch, 16, 0, 1, 0}; }
int sine(int phase) {
    const auto& s = tables().sine;
    if (phase < 32) return s[phase];
    if (phase < 64) return s[64 - phase];
    if (phase < 96) return -s[phase - 64];
    return -s[32 - (phase - 96)];
}
int lfo_value(const ChannelLfo& l) {
    if (l.param.depth == 0 || l.delay_counter < l.param.delay) return 0;
    return sine((l.counter >> 8) & 127) * l.param.depth * l.param.range;
}
void lfo_update(ChannelLfo& l) {
    if (l.delay_counter < l.param.delay) {
        ++l.delay_counter;
        return;
    }
    uint32_t phase = (l.counter + (l.param.speed << 6)) >> 8;
    while (phase >= 128) phase -= 128;
    uint32_t counter = (l.counter + (l.param.speed << 6)) & 0xFF;
    l.counter = static_cast<uint16_t>(counter | phase << 8);
}

// ---- Channels (SndExChannel_*) --------------------------------------------------------------------------
void track_channel_callback(ExChannel& c, int status);

void notify(ExChannel& c, int status) {
    if (c.owner >= 0)
        track_channel_callback(c, status);
    else if (status == kDone)
        c.priority = 0;
}

int compare_volume(const ExChannel& a, const ExChannel& b) {
    const int va = ((a.volume & 0xFF) << 4) >> kShiftBits[(a.volume >> 8) & 3];
    const int vb = ((b.volume & 0xFF) << 4) >> kShiftBits[(b.volume >> 8) & 3];
    if (va != vb) return va < vb ? 1 : -1;
    return 0;
}

void ex_init(ExChannel& c, int owner, int priority) {
    c.next = -1;
    c.owner = owner;
    c.length = 0;
    c.priority = static_cast<uint8_t>(priority);
    c.volume = 127;
    c.start = false;
    c.auto_sweep = true;
    c.key = c.original_key = 60;
    c.velocity = 127;
    c.init_pan = c.user_pan = 0;
    c.user_decay = c.user_decay2 = c.user_pitch = 0;
    c.pan_range = 127;
    c.sweep_pitch = 0;
    c.sweep_length = c.sweep_counter = 0;
    c.attack = c.sustain = 127;
    c.decay = c.release = 127;
    lfo_init(c.lfo.param);
}

int ex_alloc(uint32_t mask, int priority, bool strong, int owner) {
    mask &= ~drv.locked;
    if (!strong) mask &= ~drv.weak_locked;
    int best = -1;
    for (uint8_t id : kAllocOrder) {
        if (!(mask & (1u << id))) continue;
        const ExChannel& c = drv.ch[id];
        if (best < 0) {
            best = id;
        } else if (c.priority <= drv.ch[best].priority) {
            if (c.priority != drv.ch[best].priority || compare_volume(drv.ch[best], c) < 0) best = id;
        }
    }
    if (best < 0 || priority < drv.ch[best].priority) return -1;
    ExChannel& b = drv.ch[best];
    notify(b, kStolen);
    b.sync = kSyncStop;
    b.active = false;
    ex_init(b, owner, priority);
    return best;
}

void ex_start(ExChannel& c, int length) {
    c.env_attenuation = kSilent * 128;
    c.env_status = kEnvAttack;
    c.length = length;
    c.lfo.delay_counter = c.lfo.counter = 0;
    c.start = true;
    c.active = true;
}

void set_attack(ExChannel& c, int attack) {
    c.attack = attack < 109 ? static_cast<uint8_t>(255 - attack) : kAttack[std::clamp(127 - attack, 0, 18)];
}
uint16_t decay_rate(int setting) {
    if (setting == 127) return 0xFFFF;
    if (setting == 126) return 0x3C00;
    if (setting < 50) return static_cast<uint16_t>(setting * 2 + 1);
    return static_cast<uint16_t>(0x1E00 / (126 - setting));
}

int update_envelope(ExChannel& c, bool update) {
    if (update) {
        switch (c.env_status) {
            case kEnvAttack:
                c.env_attenuation = -((-c.env_attenuation * c.attack) >> 8);
                if (c.env_attenuation == 0) c.env_status = kEnvDecay;
                break;
            case kEnvDecay: {
                const int sustain = decibels(c.sustain) << 7;
                c.env_attenuation -= c.decay;
                if (c.env_attenuation <= sustain) {
                    c.env_attenuation = sustain;
                    c.env_status = kEnvSustain;
                }
                break;
            }
            case kEnvRelease: c.env_attenuation -= c.release; break;
            default: break;
        }
    }
    return c.env_attenuation >> 7;
}

int update_sweep(ExChannel& c, bool update) {
    if (c.sweep_pitch == 0 || c.sweep_counter >= c.sweep_length) return 0;
    const int64_t offset = int64_t{c.sweep_pitch} * (c.sweep_length - c.sweep_counter) / c.sweep_length;
    if (update && c.auto_sweep) ++c.sweep_counter;
    return static_cast<int>(offset);
}

int update_lfo(ExChannel& c, bool update) {
    int64_t value = lfo_value(c.lfo);
    if (value != 0) {
        value *= c.lfo.param.target == kLfoVolume ? 60 : 64;
        value >>= 14;
    }
    if (update) lfo_update(c.lfo);
    return static_cast<int>(value);
}

// SndExChannel_Main: works out volume, timer and pan of each active channel.
void ex_main(bool periodic) {
    uint32_t active = 0;
    for (int i = 0; i < 16; ++i) {
        ExChannel& c = drv.ch[i];
        if (!c.active) continue;
        if (c.start) {
            c.sync |= kSyncStart;
            c.start = false;
        } else if (!hw_busy(i)) {
            notify(c, kDone);
            c.volume = 0;
            c.active = false;
            continue;
        }
        int volume = decibels(c.velocity);
        int pitch = (c.key - c.original_key) << 6;
        int pan = 0;
        volume += update_envelope(c, periodic);
        pitch += update_sweep(c, periodic);
        const int lfo = update_lfo(c, periodic);
        switch (c.lfo.param.target) {
            case kLfoVolume: volume += lfo; break;
            case kLfoPan: pan += lfo; break;
            case kLfoPitch: pitch += lfo; break;
            default: break;
        }
        pan += c.init_pan;
        if (c.pan_range != 127) pan = (pan * c.pan_range + 64) >> 7;
        volume += c.user_decay + c.user_decay2;
        pitch += c.user_pitch;
        pan += c.user_pan;
        if (c.env_status == kEnvRelease && volume <= kSilent) {
            c.sync = kSyncStop;
            notify(c, kDone);
            c.volume = 0;
            c.active = false;
            continue;
        }
        const uint16_t hw_volume = snd_decibel_volume(volume);
        uint16_t timer = snd_pitch_timer(c.wave.timer, pitch);
        if (c.type == kTypePsg) timer &= 0xFFFC;
        pan = std::clamp(pan + 64, 0, 127);
        if (hw_volume != c.volume) {
            c.volume = hw_volume;
            c.sync |= kSyncVolume;
        }
        if (timer != c.timer) {
            c.timer = timer;
            c.sync |= kSyncTimer;
        }
        if (pan != c.pan) {
            c.pan = static_cast<uint8_t>(pan);
            c.sync |= kSyncPan;
        }
        ++active;
    }
    snd_stats.max_channels = std::max(snd_stats.max_channels, active);
}

// SndExChannel_Update: writes the last run's changes to the hardware, then starts the new channels together.
void ex_update() {
    for (int i = 0; i < 16; ++i) {
        ExChannel& c = drv.ch[i];
        if (!c.sync) continue;
        if (c.sync & kSyncStop) spu_stop(i);
        if (c.sync & kSyncStart) {
            const int vol = c.volume & 0xFF, shift = c.volume >> 8;
            switch (c.type) {
                case kTypePcm:
                    hw_setup_pcm(i, c.data, c.wave.format, c.wave.loop ? kSpuLoop : kSpuOneShot, c.wave.loop_start,
                                 c.wave.loop_length, vol, shift, c.timer, c.pan);
                    break;
                case kTypePsg: hw_setup_psg(i, static_cast<int>(c.data), vol, shift, c.timer, c.pan); break;
                case kTypeNoise: hw_setup(i, kSpuPsg, vol, shift, c.timer, c.pan); break;
                default: break;
            }
        } else {
            if (c.sync & kSyncTimer) hw_set_timer(i, c.timer);
            if (c.sync & kSyncVolume) hw_set_volume(i, c.volume & 0xFF, c.volume >> 8);
            if (c.sync & kSyncPan) hw_set_pan(i, c.pan);
        }
    }
    for (int i = 0; i < 16; ++i) {
        ExChannel& c = drv.ch[i];
        if (!c.sync) continue;
        if (c.sync & kSyncStart) spu_start(i);
        c.sync = 0;
    }
}

void stop_channels(uint32_t mask, bool skip_locked) {
    for (int i = 0; i < 16 && mask; ++i, mask >>= 1) {
        if (!(mask & 1)) continue;
        ExChannel& c = drv.ch[i];
        if (skip_locked && (drv.locked & (1u << i))) continue;
        notify(c, kStolen);
        spu_stop(i);
        c.priority = 0;
        c.owner = -1;
        c.sync = 0;
        c.active = false;
    }
}

// ---- Banks and waves ------------------------------------------------------------------------------------
void read_note_params(uint32_t a, Note& n) {
    n.wave_no = r16(a);
    n.wave_arc = r16(a + 2);
    n.original_key = r8(a + 4);
    n.attack = r8(a + 5);
    n.decay = r8(a + 6);
    n.sustain = r8(a + 7);
    n.release = r8(a + 8);
    n.pan = r8(a + 9);
}

// SndArm7_ReadInstData
bool read_instrument(uint32_t bank, int program, int key, Note& n) {
    if (program < 0 || !bank || static_cast<uint32_t>(program) >= r32(bank + 0x38)) return false;
    const uint32_t entry = r32(bank + 0x3C + 4 * static_cast<uint32_t>(program));
    const uint32_t data = bank + (entry >> 8);
    n.type = static_cast<uint8_t>(entry);
    switch (n.type) {
        case 1: case 2: case 3: case 4: case 5:
            read_note_params(data, n);
            return true;
        case 16: {  // drum set: lowest and highest key, then one note per key
            const int low = r8(data), high = r8(data + 1);
            if (key < low || key > high) return false;
            const uint32_t at = data + 2 + 12 * static_cast<uint32_t>(key - low);
            n.type = r8(at);
            read_note_params(at + 2, n);
            return true;
        }
        case 17: {  // key split: the highest key of up to 8 regions, then their notes
            int i = 0;
            while (key > r8(data + i)) {
                if (++i >= 8) return false;
            }
            const uint32_t at = data + 8 + 12 * static_cast<uint32_t>(i);
            n.type = r8(at);
            read_note_params(at + 2, n);
            return true;
        }
        default: return false;
    }
}

// SndArm7_GetBankWaveData: 0 if the archive is not linked, the number out of range or the wave not loaded.
uint32_t bank_wave(uint32_t bank, int slot, uint32_t wave_no) {
    if (slot < 0 || slot >= 4) return 0;
    const uint32_t arc = r32(bank + 0x18 + 8 * static_cast<uint32_t>(slot));
    if (!arc || wave_no >= r32(arc + 0x38)) return 0;
    const uint32_t entry = r32(arc + 0x3C + 4 * wave_no);
    if (!entry) return 0;
    return entry < 0x02000000 ? arc + entry : entry;
}

// SndArm7_NoteOn: starts the channel on the note's wave, square wave or noise.
bool channel_note_on(ExChannel& c, int key, int velocity, int length, uint32_t bank, const Note& n) {
    switch (n.type) {
        case 1:
        case 4: {
            const uint32_t w = n.type == 1 ? bank_wave(bank, n.wave_arc, n.wave_no)
                                           : (static_cast<uint32_t>(n.wave_arc) << 16 | n.wave_no);
            if (!w) {
                ++snd_stats.notes_no_wave;
                return false;
            }
            c.type = kTypePcm;
            c.wave.format = r8(w);
            c.wave.loop = r8(w + 1);
            c.wave.rate = r16(w + 2);
            c.wave.timer = r16(w + 4);
            c.wave.loop_start = r16(w + 6);
            c.wave.loop_length = r32(w + 8);
            c.data = w + 12;
            ex_start(c, length);
            break;
        }
        case 2:
            if (c.id < 8 || c.id > 13) return false;
            c.type = kTypePsg;
            c.data = n.wave_no;
            c.wave.timer = kPsgTimer;
            ex_start(c, length);
            break;
        case 3:
            if (c.id < 14) return false;
            c.type = kTypeNoise;
            c.wave.timer = kPsgTimer;
            ex_start(c, length);
            break;
        default: return false;
    }
    c.key = static_cast<uint8_t>(key);
    c.original_key = n.original_key;
    c.velocity = static_cast<uint8_t>(velocity);
    set_attack(c, n.attack);
    c.decay = decay_rate(n.decay);
    c.sustain = n.sustain;
    c.release = decay_rate(n.release);
    c.init_pan = static_cast<int8_t>(n.pan - 64);
    return true;
}

// ---- Tracks (SndTrack_*) --------------------------------------------------------------------------------
Player* player_of(int player_no) { return player_no >= 0 && player_no < 16 ? &drv.players[player_no] : nullptr; }
Track* player_track(Player& p, int i) {
    return i >= 0 && i < 16 && p.tracks[i] != 0xFF && p.tracks[i] < 32 ? &drv.tracks[p.tracks[i]] : nullptr;
}
int track_index(const Track& t) { return static_cast<int>(&t - drv.tracks.data()); }

void track_channel_callback(ExChannel& c, int status) {
    Track& t = drv.tracks[c.owner];
    if (status == kDone) {
        c.priority = 0;
        c.owner = -1;
    }
    if (t.channels == c.id) {
        t.channels = c.next;
        return;
    }
    for (int k = t.channels; k >= 0; k = drv.ch[k].next) {
        if (drv.ch[k].next == c.id) {
            drv.ch[k].next = c.next;
            return;
        }
    }
}

void track_init(Track& t) {
    const uint8_t active = t.flags & kActive;
    t = Track{};
    t.flags = active | kNoteWait | kCompare;
    t.priority = 64;
    t.volume = t.volume2 = 127;
    t.bend_range = 2;
    t.pan_range = 127;
    t.attack = t.decay = t.sustain = t.release = 255;
    t.porta_key = 60;
    lfo_init(t.lfo);
    t.channel_mask = 0xFFFF;
    t.channels = -1;
}

int track_alloc() {
    for (int i = 0; i < 32; ++i) {
        if (!(drv.tracks[i].flags & kActive)) {
            drv.tracks[i].flags |= kActive;
            return i;
        }
    }
    return -1;
}

void track_update_channels(Track& t, const Player& p, bool release) {
    const int volume = decibels(p.volume) + decibels(t.volume) + decibels(t.volume2);
    const int fader = t.ext_fader + p.ext_fader;
    int pitch = t.pitch_bend;
    pitch *= t.bend_range << 6;
    pitch = (pitch >> 7) + t.ext_pitch;
    int pan = t.pan;
    if (t.pan_range != 127) pan = (pan * t.pan_range + 64) >> 7;
    pan = std::clamp(pan + t.ext_pan, -128, 127);
    for (int k = t.channels; k >= 0; k = drv.ch[k].next) {
        ExChannel& c = drv.ch[k];
        c.user_decay2 = static_cast<int16_t>(fader);
        if (c.env_status == kEnvRelease) continue;
        c.user_decay = static_cast<int16_t>(volume);
        c.user_pitch = static_cast<int16_t>(pitch);
        c.user_pan = static_cast<int8_t>(pan);
        c.pan_range = t.pan_range;
        c.lfo.param = t.lfo;
        if (c.length == 0 && release) {
            c.priority = 1;
            c.env_status = kEnvRelease;
        }
    }
}

void track_release_channels(Track& t, const Player& p, int release) {
    track_update_channels(t, p, false);
    for (int k = t.channels; k >= 0; k = drv.ch[k].next) {
        ExChannel& c = drv.ch[k];
        if (!c.active) continue;
        if (release >= 0) c.release = decay_rate(release & 0xFF);
        c.priority = 1;
        c.env_status = kEnvRelease;
    }
}

void track_free_channels(Track& t) {
    for (int k = t.channels; k >= 0; k = drv.ch[k].next) drv.ch[k].owner = -1;
    t.channels = -1;
}

void track_close(Track& t, const Player& p) {
    track_release_channels(t, p, -1);
    track_free_channels(t);
}

uint8_t read_u8(Track& t) { return r8(t.cursor++); }
uint16_t read_u16(Track& t) {
    const uint16_t lo = read_u8(t);
    return static_cast<uint16_t>(lo | read_u8(t) << 8);
}
uint32_t read_u24(Track& t) {
    const uint32_t lo = read_u16(t);
    return lo | static_cast<uint32_t>(read_u8(t)) << 16;
}
int32_t read_var_length(Track& t) {
    uint32_t v = 0;
    for (int i = 0; i < 5; ++i) {
        const uint8_t b = read_u8(t);
        v = v << 7 | (b & 0x7F);
        if (!(b & 0x80)) break;
    }
    return static_cast<int32_t>(v);
}

enum { kArgU8, kArgU16, kArgVar, kArgRange, kArgPlayerVar };

uint32_t variable_addr(const Player& p, int var) {
    if (!drv.shared_work || var < 0 || var >= 32) return 0;
    if (var < 16) return drv.shared_work + 0x20 + p.number * 0x24u + 2u * static_cast<uint32_t>(var);
    return drv.shared_work + 0x260 + 2u * static_cast<uint32_t>(var - 16);
}

int read_arg(Track& t, const Player& p, int type) {
    switch (type) {
        case kArgU8: return read_u8(t);
        case kArgU16: return read_u16(t);
        case kArgVar: return read_var_length(t);
        case kArgPlayerVar: {
            const uint32_t a = variable_addr(p, read_u8(t));
            return a ? static_cast<int16_t>(r16(a)) : 0;
        }
        case kArgRange: {
            const int16_t min = static_cast<int16_t>(read_u16(t));
            const int16_t max = static_cast<int16_t>(read_u16(t));
            return ((next_random() * (max - min + 1)) >> 16) + min;
        }
        default: return 0;
    }
}

// SndTrack_NoteOn
void track_note_on(Track& t, Player& p, int key, int velocity, int length) {
    int k = -1;
    if (t.flags & kTie) {
        k = t.channels;
        if (k >= 0) {
            drv.ch[k].key = static_cast<uint8_t>(key);
            drv.ch[k].velocity = static_cast<uint8_t>(velocity);
        }
    }
    if (k < 0) {
        Note n;
        if (!read_instrument(p.bank, t.program, key, n)) {
            ++snd_stats.notes_no_instrument;
            return;
        }
        uint32_t allowed;
        switch (n.type) {
            case 1: case 4: allowed = 0xFFFF; break;
            case 2: allowed = 0x3F00; break;
            case 3: allowed = 0xC000; break;
            default: ++snd_stats.notes_no_instrument; return;
        }
        allowed &= t.channel_mask;
        k = ex_alloc(allowed, p.priority + t.priority, (t.flags & kMaskSet) != 0, track_index(t));
        if (k < 0) {
            ++snd_stats.notes_no_channel;
            return;
        }
        ExChannel& c = drv.ch[k];
        if (!channel_note_on(c, key, velocity, (t.flags & kTie) ? -1 : length, p.bank, n)) {
            c.priority = 0;
            c.owner = -1;
            return;
        }
        c.next = t.channels;
        t.channels = k;
    }
    ExChannel& c = drv.ch[k];
    if (t.attack != 255) set_attack(c, t.attack);
    if (t.decay != 255) c.decay = decay_rate(t.decay);
    if (t.sustain != 255) c.sustain = t.sustain;
    if (t.release != 255) c.release = decay_rate(t.release);
    c.sweep_pitch = t.sweep_pitch;
    if (t.flags & kPortamento) c.sweep_pitch = static_cast<int16_t>(c.sweep_pitch + ((t.porta_key - key) << 6));
    if (t.porta_time == 0) {
        c.sweep_length = length;
        c.auto_sweep = false;
    } else {
        const int time = t.porta_time * t.porta_time;
        const int distance = c.sweep_pitch < 0 ? -c.sweep_pitch : c.sweep_pitch;
        c.sweep_length = (time * distance) >> 11;
    }
    c.sweep_counter = 0;
    ++snd_stats.notes;
}

void track_set_flag(Track& t, uint8_t flag, bool on) { t.flags = on ? (t.flags | flag) : (t.flags & ~flag); }

// SndTrack_Step: one tick of a track. -1 at the end of the track.
int track_step(Track& t, Player& p, bool play) {
    for (int k = t.channels; k >= 0; k = drv.ch[k].next) {
        ExChannel& c = drv.ch[k];
        if (c.length > 0) --c.length;
        if (!c.auto_sweep && c.sweep_counter < c.sweep_length) ++c.sweep_counter;
    }
    if (t.flags & kNoteFinished) {
        if (t.channels >= 0) return 0;
        track_set_flag(t, kNoteFinished, false);
    }
    if (t.wait > 0 && --t.wait > 0) return 0;

    for (int guard = 0; t.wait == 0 && !(t.flags & kNoteFinished); ++guard) {
        if (guard > 10000) return -1;  // a sequence that never waits: end the track
        bool run = true, override_arg = false;
        int arg_type = kArgU8;
        int cmd = read_u8(t);
        if (cmd == 0xA2) {
            cmd = read_u8(t);
            run = (t.flags & kCompare) != 0;
        }
        if (cmd == 0xA0) {
            cmd = read_u8(t);
            arg_type = kArgRange;
            override_arg = true;
        }
        if (cmd == 0xA1) {
            cmd = read_u8(t);
            arg_type = kArgPlayerVar;
            override_arg = true;
        }
        if (!(cmd & 0x80)) {  // a note: key, velocity, length
            const int velocity = read_u8(t);
            const int length = read_arg(t, p, override_arg ? arg_type : kArgVar);
            const int key = std::clamp(cmd + t.transpose, 0, 127);
            if (!run) continue;
            if (!(t.flags & kMute) && play) track_note_on(t, p, key, std::min(velocity, 127), length > 0 ? length : -1);
            t.porta_key = static_cast<uint8_t>(key);
            if (t.flags & kNoteWait) {
                t.wait = length;
                if (length == 0) track_set_flag(t, kNoteFinished, true);
            }
            continue;
        }
        switch (cmd & 0xF0) {
            case 0x80: {
                const int arg = read_arg(t, p, override_arg ? arg_type : kArgVar);
                if (!run) break;
                if (cmd == 0x80) t.wait = arg;
                else if (cmd == 0x81 && arg < 0x10000) t.program = static_cast<uint16_t>(arg);
                break;
            }
            case 0x90:
                if (cmd == 0x93) {  // start another track
                    const int number = read_u8(t);
                    const uint32_t offset = read_u24(t);
                    if (!run) break;
                    Track* other = player_track(p, number);
                    if (other && other != &t) {
                        track_close(*other, p);
                        other->base = t.base;
                        other->cursor = t.base + offset;
                    }
                } else if (cmd == 0x94) {  // jump
                    const uint32_t offset = read_u24(t);
                    if (run) t.cursor = t.base + offset;
                } else if (cmd == 0x95) {  // call
                    const uint32_t offset = read_u24(t);
                    if (run && t.call_depth < 3) {
                        t.call_stack[t.call_depth++] = t.cursor;
                        t.cursor = t.base + offset;
                    }
                }
                break;
            case 0xC0:
            case 0xD0: {
                const uint8_t arg = static_cast<uint8_t>(read_arg(t, p, override_arg ? arg_type : kArgU8));
                if (!run) break;
                switch (cmd) {
                    case 0xC0: t.pan = static_cast<int8_t>(arg - 64); break;
                    case 0xC1: t.volume = arg; break;
                    case 0xC2: p.volume = arg; break;
                    case 0xC3: t.transpose = static_cast<int8_t>(arg); break;
                    case 0xC4: t.pitch_bend = static_cast<int8_t>(arg); break;
                    case 0xC5: t.bend_range = arg; break;
                    case 0xC6: t.priority = arg; break;
                    case 0xC7: track_set_flag(t, kNoteWait, arg & 1); break;
                    case 0xC8:
                        track_set_flag(t, kTie, arg & 1);
                        track_release_channels(t, p, -1);
                        track_free_channels(t);
                        break;
                    case 0xC9:
                        t.porta_key = static_cast<uint8_t>(arg + t.transpose);
                        track_set_flag(t, kPortamento, true);
                        break;
                    case 0xCA: t.lfo.depth = arg; break;
                    case 0xCB: t.lfo.speed = arg; break;
                    case 0xCC: t.lfo.target = arg; break;
                    case 0xCD: t.lfo.range = arg; break;
                    case 0xCE: track_set_flag(t, kPortamento, arg & 1); break;
                    case 0xCF: t.porta_time = arg; break;
                    case 0xD0: t.attack = arg; break;
                    case 0xD1: t.decay = arg; break;
                    case 0xD2: t.sustain = arg; break;
                    case 0xD3: t.release = arg; break;
                    case 0xD4:  // loop start
                        if (t.call_depth < 3) {
                            t.call_stack[t.call_depth] = t.cursor;
                            t.loop_count[t.call_depth] = arg;
                            ++t.call_depth;
                        }
                        break;
                    case 0xD5: t.volume2 = arg; break;
                    default: break;  // 0xD6 prints a variable (debug)
                }
                break;
            }
            case 0xE0: {
                const int16_t arg = static_cast<int16_t>(read_arg(t, p, override_arg ? arg_type : kArgU16));
                if (!run) break;
                if (cmd == 0xE1) p.tempo = static_cast<uint16_t>(arg);
                else if (cmd == 0xE0) t.lfo.delay = static_cast<uint16_t>(arg);
                else if (cmd == 0xE3) t.sweep_pitch = arg;
                break;
            }
            case 0xB0: {
                const int index = read_u8(t);
                int16_t arg = static_cast<int16_t>(read_arg(t, p, override_arg ? arg_type : kArgU16));
                const uint32_t a = variable_addr(p, index);
                if (!run || !a) break;
                int16_t v = static_cast<int16_t>(r16(a));
                switch (cmd) {
                    case 0xB0: v = arg; break;
                    case 0xB1: v = static_cast<int16_t>(v + arg); break;
                    case 0xB2: v = static_cast<int16_t>(v - arg); break;
                    case 0xB3: v = static_cast<int16_t>(v * arg); break;
                    case 0xB4: if (arg) v = static_cast<int16_t>(v / arg); break;
                    case 0xB5:
                        v = static_cast<int16_t>(arg >= 0 ? (arg < 16 ? v << arg : 0) : (arg > -16 ? v >> -arg : (v < 0 ? -1 : 0)));
                        break;
                    case 0xB6: {
                        const bool negative = arg < 0;
                        if (negative) arg = static_cast<int16_t>(-arg);
                        int32_t random = (next_random() * (arg + 1)) >> 16;
                        v = static_cast<int16_t>(negative ? -random : random);
                        break;
                    }
                    case 0xB8: track_set_flag(t, kCompare, v == arg); break;
                    case 0xB9: track_set_flag(t, kCompare, v >= arg); break;
                    case 0xBA: track_set_flag(t, kCompare, v > arg); break;
                    case 0xBB: track_set_flag(t, kCompare, v <= arg); break;
                    case 0xBC: track_set_flag(t, kCompare, v < arg); break;
                    case 0xBD: track_set_flag(t, kCompare, v != arg); break;
                    default: break;
                }
                if (cmd <= 0xB6) w16(a, static_cast<uint16_t>(v));
                break;
            }
            case 0xF0:
                if (!run) break;
                if (cmd == 0xFD) {  // return
                    if (t.call_depth) t.cursor = t.call_stack[--t.call_depth];
                } else if (cmd == 0xFC) {  // loop end
                    const uint8_t depth = t.call_depth;
                    if (!depth) break;
                    uint8_t count = t.loop_count[depth - 1];
                    if (count != 0 && --count == 0) {
                        t.call_depth = depth - 1;
                        break;
                    }
                    t.loop_count[depth - 1] = count;
                    t.cursor = t.call_stack[depth - 1];
                } else if (cmd == 0xFF) {
                    return -1;
                }
                break;
            default: break;
        }
    }
    return 0;
}

// ---- Players (SndPlayer_*) ------------------------------------------------------------------------------
void player_close_track(Player& p, int i) {
    if (Track* t = player_track(p, i)) {
        track_close(*t, p);
        t->flags &= ~kActive;
        p.tracks[i] = 0xFF;
    }
}

void player_stop(Player& p) {
    for (int i = 0; i < 16; ++i) player_close_track(p, i);
    p.active = 0;
}

void player_setup(Player& p, uint32_t bank) {
    p.paused = 0;
    p.waiting = 0;
    p.bank = bank;
    p.tempo = 120;
    p.tempo_ratio = 256;
    p.tempo_counter = 240;
    p.volume = 127;
    p.ext_fader = 0;
    p.priority = 64;
    std::memset(p.tracks, 0xFF, sizeof p.tracks);
    if (drv.shared_work) {
        const uint32_t a = drv.shared_work + 0x20 + p.number * 0x24u;
        for (uint32_t i = 0; i < 16; ++i) w16(a + 2 * i, 0xFFFF);
        w32(a + 0x20, 0);
    }
}

bool player_step_tracks(Player& p, bool play) {
    bool playing = false;
    for (int i = 0; i < 16; ++i) {
        Track* t = player_track(p, i);
        if (!t || !t->cursor) continue;
        if (track_step(*t, p, play) == 0)
            playing = true;
        else
            player_close_track(p, i);
    }
    return !playing;
}

void player_advance(Player& p) {
    int ticks = 0;
    while (p.tempo_counter >= 240) {
        p.tempo_counter = static_cast<uint16_t>(p.tempo_counter - 240);
        ++ticks;
    }
    int i = 0;
    for (; i < ticks; ++i) {
        if (player_step_tracks(p, true)) {
            player_stop(p);
            ++snd_stats.sequences_ended;
            break;
        }
    }
    if (drv.shared_work) {
        const uint32_t a = drv.shared_work + 0x20 + p.number * 0x24u + 0x20;
        w32(a, r32(a) + static_cast<uint32_t>(i));
    }
    p.tempo_counter = static_cast<uint16_t>(p.tempo_counter + ((p.tempo * p.tempo_ratio) >> 8));
}

void set_player_status_bit(int player_no, bool on) {
    if (!drv.shared_work) return;
    const uint32_t s = r32(drv.shared_work + 4);
    w32(drv.shared_work + 4, on ? s | 1u << player_no : s & ~(1u << player_no));
}

// SndArm7_PrepareSeq: sets the player up with the first track at the offset; an 0xFE command there
// (a track mask) allocates the other tracks.
void prepare_seq(int player_no, uint32_t base, uint32_t offset, uint32_t bank) {
    Player* p = player_of(player_no);
    if (!p) return;
    if (p->active) player_stop(*p);
    player_setup(*p, bank);
    int k = track_alloc();
    if (k < 0) return;
    Track& t = drv.tracks[k];
    track_init(t);
    t.base = base;
    t.cursor = base + offset;
    p->tracks[0] = static_cast<uint8_t>(k);
    if (r8(t.cursor) == 0xFE) {
        ++t.cursor;
        uint32_t mask = read_u16(t) >> 1;
        for (int i = 1; mask; ++i, mask >>= 1) {
            if (!(mask & 1)) continue;
            k = track_alloc();
            if (k < 0) break;
            track_init(drv.tracks[k]);
            p->tracks[i] = static_cast<uint8_t>(k);
        }
    }
    p->active = 1;
    set_player_status_bit(player_no, true);
    ++snd_stats.sequences;
    if (drv.logged_starts < 12) {
        ++drv.logged_starts;
        char buf[200];
        std::snprintf(buf, sizeof buf, "sound: player %d starts a sequence at %08x+%x, bank %08x (%u instruments)%s",
                      player_no, base, offset, bank, bank ? r32(bank + 0x38) : 0,
                      drv.logged_starts == 12 ? " (further ones not shown)" : "");
        log(buf);
    }
}

void stop_seq(int player_no) {
    Player* p = player_of(player_no);
    if (!p || !p->active) return;
    player_stop(*p);
    set_player_status_bit(player_no, false);
}

void release_all(Player& p) {
    for (int i = 0; i < 16; ++i) {
        if (Track* t = player_track(p, i)) {
            track_release_channels(*t, p, 127);
            track_free_channels(*t);
        }
    }
}

void skip_seq(int player_no, uint32_t ticks) {
    Player* p = player_of(player_no);
    if (!p) return;
    release_all(*p);
    uint32_t tick = 0;
    for (; tick < ticks && tick < 1000000; ++tick) {
        if (player_step_tracks(*p, false)) {
            player_stop(*p);
            break;
        }
    }
    if (drv.shared_work) {
        const uint32_t a = drv.shared_work + 0x20 + p->number * 0x24u + 0x20;
        w32(a, r32(a) + tick);
    }
}

template <typename T>
void write_param(T& object, uint32_t offset, uint32_t value, uint32_t size) {
    if ((size != 1 && size != 2 && size != 4) || offset + size > sizeof(T)) return;
    std::memcpy(reinterpret_cast<uint8_t*>(&object) + offset, &value, size);  // little-endian, like the DS
}

template <typename F>
void for_tracks(int player_no, uint32_t mask, F f) {
    Player* p = player_of(player_no);
    if (!p) return;
    for (int i = 0; i < 16 && mask; ++i, mask >>= 1)
        if (mask & 1)
            if (Track* t = player_track(*p, i)) f(*p, *t);
}

// SndArm7_SeqMain
void seq_main(bool periodic) {
    uint32_t status = 0;
    for (int i = 0; i < 16; ++i) {
        Player& p = drv.players[i];
        if (!p.active) continue;
        if (periodic && !p.paused && !p.waiting) player_advance(p);
        for (int k = 0; k < 16; ++k)
            if (Track* t = player_track(p, k)) track_update_channels(*t, p, true);
        if (p.active) status |= 1u << i;
    }
    if (drv.shared_work) w32(drv.shared_work + 4, status);
}

void update_shared_work() {
    if (!drv.shared_work) return;
    uint16_t channels = 0;
    for (int i = 0; i < 16; ++i)
        if (hw_busy(i)) channels |= static_cast<uint16_t>(1u << i);
    const uint16_t captures = static_cast<uint16_t>((spu.cap[0].busy ? 1 : 0) | (spu.cap[1].busy ? 2 : 0));
    w16(drv.shared_work + 8, channels);
    w16(drv.shared_work + 10, captures);
}

void finish_run(bool periodic) {
    seq_main(periodic);
    ex_main(periodic);
    update_shared_work();
    next_random();
}

bool in_range(uint32_t a, uint32_t start, uint32_t end) { return a >= start && a < end; }

}  // namespace

const char* snd_cmd_name(SndCmd c) {
    static const char* const kNames[] = {
        "start sequence", "stop sequence", "prepare sequence", "start prepared sequence", "pause sequence",
        "skip sequence", "player parameter", "track parameter", "mute track", "allocatable channels",
        "player variable", "global variable", "start timer", "stop timer", "set up PCM channel",
        "set up PSG channel", "set up noise channel", "set up capture", "set up alarm", "channel timer",
        "channel volume", "channel pan", "surround decay", "master volume", "master pan", "output selector",
        "lock channels", "unlock channels", "stop unlocked channels", "shared work", "invalidate sequence",
        "invalidate bank", "invalidate wave", "read driver info", "unknown"};
    return kNames[std::min<size_t>(static_cast<size_t>(c), std::size(kNames) - 1)];
}

uint16_t snd_pitch_timer(int timer, int pitch) {
    int octave = 0;
    int step = -pitch;
    while (step < 0) {
        --octave;
        step += 768;
    }
    while (step >= 768) {
        ++octave;
        step -= 768;
    }
    uint64_t result = (uint64_t{tables().pitch[step]} + 0x10000) * static_cast<uint32_t>(timer);
    int shift = octave - 16;
    if (shift <= 0) {
        result >>= -shift;
    } else if (shift < 32) {
        if (result & (~uint64_t{0} << (32 - shift))) return 0xFFFF;
        result <<= shift;
    } else {
        return 0xFFFF;
    }
    return static_cast<uint16_t>(std::clamp<uint64_t>(result, 0x10, 0xFFFF));
}

uint16_t snd_decibel_volume(int decibels) {
    decibels = std::clamp(decibels, kSilent, 0);
    const int level = tables().volume[decibels + 723];
    const int shift = decibels < -240 ? 3 : decibels < -120 ? 2 : decibels < -60 ? 1 : 0;
    return static_cast<uint16_t>(level | shift << 8);
}

void snd_reset() {
    drv = Driver{};
    for (int i = 0; i < 16; ++i) {
        drv.ch[i].id = static_cast<uint8_t>(i);
        drv.players[i].number = static_cast<uint8_t>(i);
        std::memset(drv.players[i].tracks, 0xFF, sizeof drv.players[i].tracks);
    }
    for (Track& t : drv.tracks) t.channels = -1;
    snd_stats = SndStats{};
    spu_reset();
    spu.next_frame = sched.now;
    drv.next = sched.now + kSndFirstInterval;
    schedule(kEventSound, drv.next);
}

void snd_list_begin() {
    spu_render_until(sched.now);
    ex_update();
}

void snd_list_end() { finish_run(false); }

void snd_command(SndCmd cmd, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    switch (cmd) {
        case SndCmd::StartSeq: prepare_seq(static_cast<int>(a0), a1, a2, a3); break;
        case SndCmd::PrepareSeq:
            prepare_seq(static_cast<int>(a0), a1, a2, a3);
            if (Player* p = player_of(static_cast<int>(a0))) p->waiting = 1;
            break;
        case SndCmd::StartPreparedSeq:
            if (Player* p = player_of(static_cast<int>(a0))) p->waiting = 0;
            break;
        case SndCmd::StopSeq: stop_seq(static_cast<int>(a0)); break;
        case SndCmd::PauseSeq:
            if (Player* p = player_of(static_cast<int>(a0))) {
                p->paused = a1 != 0;
                if (a1) release_all(*p);
            }
            break;
        case SndCmd::SkipSeq: skip_seq(static_cast<int>(a0), a1); break;
        case SndCmd::PlayerParam:
            if (Player* p = player_of(static_cast<int>(a0))) write_param(*p, a1, a2, a3);
            break;
        case SndCmd::TrackParam:
            for_tracks(static_cast<int>(a0 & 0xFFFFFF), a1, [&](Player&, Track& t) { write_param(t, a2, a3, a0 >> 24); });
            break;
        case SndCmd::MuteTrack:
            for_tracks(static_cast<int>(a0), a1, [&](Player& p, Track& t) {
                if (a2) {
                    track_release_channels(t, p, 127);
                    track_free_channels(t);
                }
                track_set_flag(t, kMute, a2 != 0);
            });
            break;
        case SndCmd::AllocatableChannel:
            for_tracks(static_cast<int>(a0), a1, [&](Player&, Track& t) {
                t.channel_mask = static_cast<uint16_t>(a2);
                track_set_flag(t, kMaskSet, true);
            });
            break;
        case SndCmd::PlayerLocalVar:
            if (Player* p = player_of(static_cast<int>(a0)))
                if (uint32_t a = variable_addr(*p, static_cast<int>(a1)); a && a1 < 16) w16(a, static_cast<uint16_t>(a2));
            break;
        case SndCmd::PlayerGlobalVar:
            if (drv.shared_work && a0 < 16) w16(drv.shared_work + 0x260 + 2 * a0, static_cast<uint16_t>(a1));
            break;
        case SndCmd::StartTimer:  // channels a0, captures a1 (the alarms a2 are arm7.cpp's)
            spu_render_until(sched.now);
            for (int i = 0; i < 16; ++i)
                if ((a0 >> i & 1) && !spu.ch[i].busy) spu_start(i);
            for (int i = 0; i < 2; ++i)
                if (a1 >> i & 1) spu_start_capture(i);
            update_shared_work();
            break;
        case SndCmd::StopTimer:
            spu_render_until(sched.now);
            for (int i = 0; i < 16; ++i)
                if (a0 >> i & 1) spu_stop(i, a3 != 0);
            for (int i = 0; i < 2; ++i)
                if (a1 >> i & 1) spu.cap[i].busy = false;
            update_shared_work();
            break;
        case SndCmd::SetupChannelPcm:
            ++snd_stats.direct_channels;
            hw_setup_pcm(static_cast<int>(a0 & 15), a1 & 0x7FFFFFF, (a3 >> 24) & 3, (a3 >> 26) & 3, a3 & 0xFFFF,
                         a2 & 0x3FFFFF, (a2 >> 24) & 0x7F, (a2 >> 22) & 3, (a0 >> 16) & 0xFFFF, (a3 >> 16) & 0x7F);
            break;
        case SndCmd::SetupChannelPsg:
            ++snd_stats.direct_channels;
            hw_setup_psg(static_cast<int>(a0 & 15), static_cast<int>(a3), a1 & 0x7F, (a1 >> 8) & 3,
                         (a2 >> 8) & 0xFFFF, a2 & 0x7F);
            break;
        case SndCmd::SetupChannelNoise:
            ++snd_stats.direct_channels;
            hw_setup(static_cast<int>(a0 & 15), kSpuPsg, a1 & 0x7F, (a1 >> 8) & 3, (a2 >> 8) & 0xFFFF, a2 & 0x7F);
            break;
        case SndCmd::SetupCapture: {
            SpuCapture& k = spu.cap[a2 >> 31 & 1];
            k.busy = false;
            k.pcm8 = (a2 >> 30 & 1) != 0;
            k.one_shot = (a2 >> 29 & 1) == 0;
            k.from_channel = (a2 >> 28 & 1) != 0;
            k.add = (a2 >> 27 & 1) != 0;
            k.dest = a0;
            k.length = static_cast<uint16_t>(a1);
            break;
        }
        case SndCmd::ChannelTimer:
            for (int i = 0; i < 16; ++i)
                if (a0 >> i & 1) hw_set_timer(i, static_cast<int>(a1));
            break;
        case SndCmd::ChannelVolume:
            for (int i = 0; i < 16; ++i)
                if (a0 >> i & 1) hw_set_volume(i, static_cast<int>(a1), static_cast<int>(a2));
            break;
        case SndCmd::ChannelPan:
            for (int i = 0; i < 16; ++i)
                if (a0 >> i & 1) hw_set_pan(i, static_cast<int>(a1));
            break;
        case SndCmd::MasterVolume: spu.master_volume = static_cast<uint8_t>(a0 & 0x7F); break;
        case SndCmd::SurroundDecay: hw_set_surround_decay(static_cast<int32_t>(a0)); break;
        case SndCmd::MasterPan:
            drv.pan_override = static_cast<int32_t>(a0);
            for (int i = 0; i < 16; ++i)
                spu.ch[i].pan = drv.pan_override >= 0 ? static_cast<uint8_t>(a0 & 0x7F) : drv.channel_pan[i];
            break;
        case SndCmd::OutputSelector:
            spu.out_left = static_cast<uint8_t>(a0 & 3);
            spu.out_right = static_cast<uint8_t>(a1 & 3);
            spu.ch1_to_mixer = a2 == 0;
            spu.ch3_to_mixer = a3 == 0;
            break;
        case SndCmd::LockChannel:
            stop_channels(a0, true);
            if (a1 & 1) drv.weak_locked |= a0; else drv.locked |= a0;
            break;
        case SndCmd::UnlockChannel:
            if (a1 & 1) drv.weak_locked &= ~a0; else drv.locked &= ~a0;
            break;
        case SndCmd::StopUnlockedChannel: stop_channels(a0, true); break;
        case SndCmd::SharedWork: drv.shared_work = a0; break;
        case SndCmd::InvalidateSeq:
            for (int i = 0; i < 16; ++i) {
                Player& p = drv.players[i];
                if (!p.active) continue;
                for (int k = 0; k < 16; ++k)
                    if (Track* t = player_track(p, k); t && in_range(t->base, a0, a1)) {
                        stop_seq(i);
                        break;
                    }
            }
            break;
        case SndCmd::InvalidateBank:
            for (int i = 0; i < 16; ++i)
                if (drv.players[i].active && in_range(drv.players[i].bank, a0, a1)) stop_seq(i);
            break;
        case SndCmd::InvalidateWave:
            for (int i = 0; i < 16; ++i)
                if (drv.ch[i].active && drv.ch[i].type == kTypePcm && in_range(drv.ch[i].data, a0, a1)) spu_stop(i);
            break;
        default: break;  // set up alarm (arm7.cpp), read driver info, unknown
    }
}

void snd_event(recomp::Cpu&) {
    const uint64_t t = sched.event_time;
    spu_render_until(t);
    ++snd_stats.runs;
    ex_update();
    finish_run(true);
    drv.next += kSndIntervalCycles;
    if (drv.next <= t) drv.next = t + kSndIntervalCycles;
    schedule(kEventSound, drv.next);
}

void snd_render_to_now() { spu_render_until(sched.now); }
uint32_t snd_shared_work() { return drv.shared_work; }

int snd_player_active_mask() {
    int m = 0;
    for (int i = 0; i < 16; ++i)
        if (drv.players[i].active) m |= 1 << i;
    return m;
}

int snd_player_volume(int player) { return player >= 0 && player < 16 ? drv.players[player].volume : -1; }

int snd_channel_key(int ch) { return ch >= 0 && ch < 16 && drv.ch[ch].active ? drv.ch[ch].key : -1; }

std::string snd_summary() {
    const SndStats& s = snd_stats;
    char buf[400];
    std::snprintf(buf, sizeof buf,
                  "sound driver: %llu sequences started (%llu ended), %llu notes (%llu without instrument, %llu "
                  "without wave, %llu without a free channel), at most %u channels at once, %llu channels set up "
                  "directly; players active now: %04x",
                  static_cast<unsigned long long>(s.sequences), static_cast<unsigned long long>(s.sequences_ended),
                  static_cast<unsigned long long>(s.notes), static_cast<unsigned long long>(s.notes_no_instrument),
                  static_cast<unsigned long long>(s.notes_no_wave), static_cast<unsigned long long>(s.notes_no_channel),
                  s.max_channels, static_cast<unsigned long long>(s.direct_channels), snd_player_active_mask());
    std::string out = buf;
    if (s.bad_reads) out += "; " + std::to_string(s.bad_reads) + " reads outside main RAM";
    return out + "\n" + spu_summary();
}

}  // namespace ds
