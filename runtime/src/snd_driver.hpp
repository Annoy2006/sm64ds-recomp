// The ARM7's sound driver, replaced by the runtime (high-level emulation). The NitroSDK's sound library
// on the ARM9 sends command lists over PXI (arm7.cpp takes them apart); the driver on the ARM7 plays
// sequences (SSEQ) with the instruments of a bank (SBNK) and the waves of wave archives (SWAR), all in
// main RAM, and programs the sound hardware (spu.cpp). It reports back in the shared work: which players
// and channels are active, the ticks played and the sequence variables.
//
// Behaviour after the decompiled ARM7 driver of Advance Wars: Dual Strike (sturmds/advance-wars-dual-
// strike-decomp, CC0), a NitroSDK of 2005: interval alarm every 2728 ticks of 64 cycles (5.2 ms); each run
// writes the hardware changes of the last run, takes the commands, steps the sequences at 240 tempo
// units per tick, then works out each channel's volume, pitch and pan from its envelope, sweep and LFO.
// The tables the decompilation takes from the ROM (decibels, sine, the BIOS's pitch and volume tables)
// are computed here from their definitions, so they can differ from the originals by one step.
#pragma once

#include <cstdint>
#include <string>

#include "recomp/ops.hpp"

namespace ds {

// The commands of the sound command lists, by meaning (their numbers depend on the SDK; arm7.cpp maps).
enum class SndCmd : uint8_t {
    StartSeq, StopSeq, PrepareSeq, StartPreparedSeq, PauseSeq, SkipSeq, PlayerParam, TrackParam, MuteTrack,
    AllocatableChannel, PlayerLocalVar, PlayerGlobalVar, StartTimer, StopTimer, SetupChannelPcm,
    SetupChannelPsg, SetupChannelNoise, SetupCapture, SetupAlarm, ChannelTimer, ChannelVolume, ChannelPan,
    SurroundDecay, MasterVolume, MasterPan, OutputSelector, LockChannel, UnlockChannel, StopUnlockedChannel,
    SharedWork, InvalidateSeq, InvalidateBank, InvalidateWave, ReadDriverInfo, Unknown,
};
const char* snd_cmd_name(SndCmd c);

constexpr uint64_t kSndIntervalCycles = 2728 * 64;
constexpr uint64_t kSndFirstInterval = 0x10000 * 64;

// At ARM7 boot: hardware and driver to their initial state, the interval alarm started.
void snd_reset();
// A command list: begin (audio rendered up to now, last run's hardware changes written), the commands,
// end (sequences and channels worked out without moving on, shared work updated).
void snd_list_begin();
void snd_command(SndCmd cmd, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3);
void snd_list_end();
// Scheduler event kEventSound: the interval alarm.
void snd_event(recomp::Cpu& cpu);
// Renders the audio due up to the current time (at the end of each frame).
void snd_render_to_now();
uint32_t snd_shared_work();

// Exposed for tests.
uint16_t snd_pitch_timer(int timer, int pitch);  // a timer (period) shifted by pitch in 1/64 semitones
uint16_t snd_decibel_volume(int decibels);       // tenths of dB (-723..0) to volume | shift << 8
int snd_player_active_mask();
// State of a hardware channel as the driver sees it (for tests): -1 if not active.
int snd_channel_key(int ch);
int snd_player_volume(int player);

struct SndStats {
    uint64_t runs = 0, sequences = 0, sequences_ended = 0, notes = 0, notes_no_instrument = 0,
             notes_no_wave = 0, notes_no_channel = 0, bad_reads = 0, direct_channels = 0;
    uint32_t max_channels = 0;
};
extern SndStats snd_stats;
std::string snd_summary();

}  // namespace ds
