// The sound hardware (spu.cpp) and the ARM7's sound driver (snd_driver.cpp), with values worked out by hand
// and synthetic sequences, banks and wave archives in main RAM.
#include <cstring>
#include <vector>

#include "fixtures.hpp"
#include "hw.hpp"
#include "memory.hpp"
#include "snd_driver.hpp"
#include "spu.hpp"
#include "test.hpp"

using fixtures::fresh;
using recomp::Cpu;
using recomp::read32;
using recomp::write16;
using recomp::write32;

namespace {

void poke(uint32_t addr, std::initializer_list<uint8_t> bytes) {
    for (uint8_t b : bytes) ds::mem.main_ram[(addr++) & 0x3FFFFF] = b;
}
void poke16(uint32_t addr, uint16_t v) { poke(addr, {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)}); }
void poke32(uint32_t addr, uint32_t v) {
    poke16(addr, static_cast<uint16_t>(v));
    poke16(addr + 2, static_cast<uint16_t>(v >> 16));
}
uint16_t peek16(uint32_t addr) {
    return static_cast<uint16_t>(ds::mem.main_ram[addr & 0x3FFFFF] | ds::mem.main_ram[(addr + 1) & 0x3FFFFF] << 8);
}
uint32_t peek32(uint32_t addr) { return peek16(addr) | static_cast<uint32_t>(peek16(addr + 2)) << 16; }

// Renders `n` frames from now on and returns them (left, right interleaved).
std::vector<int16_t> render(int n) {
    std::vector<int16_t> out;
    ds::spu_take(out);
    out.clear();
    ds::spu_render_until(ds::spu.next_frame + uint64_t{ds::kSpuCyclesPerFrame} * n);
    ds::spu_take(out);
    return out;
}

ds::SpuChannel& pcm_channel(int i, uint8_t format, uint32_t source, uint16_t loop_start, uint32_t length,
                            uint8_t repeat, uint8_t pan) {
    ds::SpuChannel& c = ds::spu.ch[i];
    c.format = format;
    c.source = source;
    c.loop_start = loop_start;
    c.length = length;
    c.repeat = repeat;
    c.volume = 127;
    c.shift = 0;
    c.pan = pan;
    c.timer = 0x10000 - 512;  // one sample per output frame
    return c;
}

}  // namespace

TEST(spu_pcm8_volume_and_pan) {
    fresh();
    constexpr uint32_t kData = 0x02100000;
    poke(kData, {0x40, 0xC0, 0x20, 0x00});
    pcm_channel(0, ds::kSpuPcm8, kData, 0, 1, ds::kSpuOneShot, 64);
    ds::spu_start(0);
    std::vector<int16_t> f = render(5);
    // 0x40 is 16384 as 16 bits; volume 127 counts as 128; pan 64 halves each side.
    CHECK_EQ(f[0], 8192);
    CHECK_EQ(f[1], 8192);
    CHECK_EQ(f[2], -8192);
    CHECK_EQ(f[4], 4096);
    CHECK_EQ(f[6], 0);
    CHECK(!ds::spu.ch[0].busy);  // one-shot: stopped after the 4th sample
    CHECK_EQ(f[8], 0);

    // Pan hard left and right, volume 64 with divider 4: 16384 * 64 / 128 / 4 = 2048.
    ds::SpuChannel& c = pcm_channel(0, ds::kSpuPcm8, kData, 0, 1, ds::kSpuOneShot, 0);
    c.volume = 64;
    c.shift = 2;
    ds::spu_start(0);
    f = render(1);
    CHECK_EQ(f[0], 2048);
    CHECK_EQ(f[1], 0);
    pcm_channel(0, ds::kSpuPcm8, kData, 0, 1, ds::kSpuOneShot, 127);
    ds::spu_start(0);
    f = render(1);
    CHECK_EQ(f[0], 0);
    CHECK_EQ(f[1], 16384);

    // Master volume 64: half.
    ds::spu.master_volume = 64;
    pcm_channel(0, ds::kSpuPcm8, kData, 0, 1, ds::kSpuOneShot, 0);
    ds::spu_start(0);
    f = render(1);
    CHECK_EQ(f[0], 8192);
}

TEST(spu_pcm16_loop_and_rate) {
    fresh();
    constexpr uint32_t kData = 0x02100000;
    for (int i = 0; i < 4; ++i) poke16(kData + 2 * i, static_cast<uint16_t>(100 * (i + 1)));
    pcm_channel(2, ds::kSpuPcm16, kData, 1, 1, ds::kSpuLoop, 0);  // loop from the 2nd word (sample 2)
    ds::spu_start(2);
    std::vector<int16_t> f = render(8);
    const int expect[8] = {100, 200, 300, 400, 300, 400, 300, 400};
    for (int i = 0; i < 8; ++i) CHECK_EQ(f[2 * i], expect[i]);
    CHECK(ds::spu.ch[2].busy);

    // Half the rate: each sample for two frames.
    ds::SpuChannel& c = pcm_channel(2, ds::kSpuPcm16, kData, 1, 1, ds::kSpuLoop, 0);
    c.timer = 0x10000 - 1024;
    ds::spu_start(2);
    f = render(4);
    CHECK_EQ(f[0], 100);
    CHECK_EQ(f[2], 100);
    CHECK_EQ(f[4], 200);
    CHECK_EQ(f[6], 200);
}

TEST(spu_adpcm_decoding_and_loop) {
    fresh();
    constexpr uint32_t kData = 0x02100000;
    poke32(kData, 0);  // header: value 0, index 0
    poke(kData + 4, {0x77, 0x00, 0x00, 0x00});
    // Nibble 7 at index 0 (step 7): 7/8 + 7/4 + 7/2 + 7 = 0 + 1 + 3 + 7 = 11; index 8 (step 16):
    // 2 + 4 + 8 + 16 = 30, so 41.
    pcm_channel(5, ds::kSpuAdpcm, kData, 1, 1, ds::kSpuLoop, 0);
    ds::spu_start(5);
    std::vector<int16_t> f = render(9);
    CHECK_EQ(f[0], 11);
    CHECK_EQ(f[2], 41);
    CHECK_EQ(f[16], 11);  // after 8 samples back to the loop start, with the state saved there
}

TEST(spu_psg_and_noise) {
    fresh();
    ds::SpuChannel& c = pcm_channel(8, ds::kSpuPsg, 0, 0, 0, ds::kSpuLoop, 0);
    c.duty = 3;  // 4/8 high
    ds::spu_start(8);
    std::vector<int16_t> f = render(9);
    for (int i = 0; i < 8; ++i) CHECK_EQ(f[2 * i] > 0, i < 4);
    CHECK(f[16] > 0);

    ds::SpuChannel& n = pcm_channel(14, ds::kSpuPsg, 0, 0, 0, ds::kSpuLoop, 0);
    ds::spu.ch[8].busy = false;
    ds::spu_start(14);
    f = render(3);
    CHECK_EQ(f[0], 0);
    CHECK_EQ(f[2], -32767);  // 0x7FFF has bit 0 set: low, X = 0x3FFF ^ 0x6000
    CHECK_EQ(n.lfsr, 0x47FFu);  // three steps: 0x5FFF, 0x4FFF, 0x47FF
}

TEST(spu_capture_records_the_mixer) {
    fresh();
    constexpr uint32_t kData = 0x02100000, kBuffer = 0x02110000;
    poke16(kData, 1000);
    poke16(kData + 2, 1000);
    pcm_channel(0, ds::kSpuPcm16, kData, 0, 1, ds::kSpuLoop, 0);
    ds::spu.ch[1].timer = 0x10000 - 512;  // capture 0 runs at channel 1's rate
    ds::SpuCapture& k = ds::spu.cap[0];
    k.dest = kBuffer;
    k.length = 1;  // one word: two PCM16 samples, then from the start again
    ds::spu_start(0);
    ds::spu_start_capture(0);
    poke32(kBuffer, 0x12345678);
    render(1);
    CHECK_EQ(peek16(kBuffer), 1000u);
    CHECK_EQ(peek16(kBuffer + 2), 0x1234u);
    render(1);
    CHECK_EQ(peek16(kBuffer + 2), 1000u);
    CHECK(k.busy);
    CHECK_EQ(k.pos, 0u);
}

TEST(snd_pitch_and_volume_tables) {
    CHECK_EQ(ds::snd_pitch_timer(512, 0), 512);
    CHECK_EQ(ds::snd_pitch_timer(512, 768), 256);    // an octave up: half the period
    CHECK_EQ(ds::snd_pitch_timer(512, -768), 1024);  // an octave down
    const int semitone = ds::snd_pitch_timer(512, 64);  // 512 / 2^(1/12) = 483.3
    CHECK(semitone >= 482 && semitone <= 484);
    CHECK_EQ(ds::snd_pitch_timer(0x8000, -768 * 2), 0xFFFF);  // clamped

    CHECK_EQ(ds::snd_decibel_volume(0), 127);
    CHECK_EQ(ds::snd_decibel_volume(10), 127);
    const uint16_t minus6 = ds::snd_decibel_volume(-60);  // -6 dB: about half, no divider
    CHECK((minus6 >> 8) == 0 && (minus6 & 0xFF) >= 63 && (minus6 & 0xFF) <= 64);
    const uint16_t below = ds::snd_decibel_volume(-61);  // divider 2 from here, level twice as high
    CHECK((below >> 8) == 1 && (below & 0xFF) >= 125);
    CHECK_EQ(ds::snd_decibel_volume(-723) >> 8, 3);
    CHECK_EQ(ds::snd_decibel_volume(-723) & 0xFF, 0);
}

namespace {

constexpr uint32_t kWork = 0x02200000, kArc = 0x02210000, kBank = 0x02220000, kSeq = 0x02230000;

// A wave archive with one looping PCM8 wave (16 samples of 0x40, timer 512), a bank with one instrument
// playing it at key 60, and the shared work.
void sound_data(uint8_t release, uint8_t attack = 127, uint8_t decay = 127, uint8_t sustain = 127) {
    std::memset(&ds::mem.main_ram[kWork & 0x3FFFFF], 0, 0x280);
    poke32(kArc + 0x38, 1);
    poke32(kArc + 0x3C, 0x40);
    poke(kArc + 0x40, {0, 1});  // PCM8, looping
    poke16(kArc + 0x42, 32728);
    poke16(kArc + 0x44, 512);
    poke16(kArc + 0x46, 0);
    poke32(kArc + 0x48, 4);
    for (int i = 0; i < 16; ++i) poke(kArc + 0x4C + i, {0x40});
    poke32(kBank + 0x18, kArc);
    poke32(kBank + 0x38, 1);
    poke32(kBank + 0x3C, 1 | 0x40 << 8);
    poke16(kBank + 0x40, 0);  // wave 0 of archive 0
    poke16(kBank + 0x42, 0);
    poke(kBank + 0x44, {60, attack, decay, sustain, release, 64});
    ds::snd_list_begin();
    ds::snd_command(ds::SndCmd::SharedWork, kWork, 0, 0, 0);
    ds::snd_list_end();
}

void start_seq(std::initializer_list<uint8_t> bytes) {
    poke(kSeq, bytes);
    ds::snd_list_begin();
    ds::snd_command(ds::SndCmd::StartSeq, 0, kSeq, 0, kBank);
    ds::snd_list_end();
}

// Moves time on to just after the next n interval alarms of the driver.
void intervals(Cpu& cpu, int n) {
    for (int i = 0; i < n; ++i) ds::advance(cpu, ds::kSndIntervalCycles);
}

}  // namespace

TEST(snd_sequence_plays_a_note) {
    Cpu cpu = fresh();
    ds::advance(cpu, ds::kSndFirstInterval - ds::kSndIntervalCycles / 2);  // half an interval before the first
    sound_data(127);
    // Program 0, key 60 velocity 127 for 16 ticks, end.
    start_seq({0x81, 0x00, 0x3C, 0x7F, 0x10, 0xFF});
    CHECK_EQ(ds::snd_player_active_mask(), 1);
    CHECK_EQ(peek32(kWork + 4) & 1, 1u);  // playerStatus

    intervals(cpu, 1);  // the first tick: the note is allocated (channel 4 comes first)
    CHECK_EQ(ds::snd_channel_key(4), 60);
    CHECK(!ds::spu.ch[4].busy);  // the hardware is written by the next run
    intervals(cpu, 1);
    const ds::SpuChannel& c = ds::spu.ch[4];
    CHECK(c.busy);
    CHECK_EQ(c.format, ds::kSpuPcm8);
    CHECK_EQ(c.timer, 0x10000 - 512);  // key 60 = the wave's own key
    CHECK_EQ(c.volume, 127);           // instant attack, all volumes at 127: 0 dB
    CHECK_EQ(c.pan, 64);
    CHECK_EQ(peek16(kWork + 8) & 0x10, 0x10u);  // channelStatus
    std::vector<int16_t> f = render(4);
    CHECK_EQ(f[0], 8192);  // 0x40: 16384, half to each side

    intervals(cpu, 40);  // 16 ticks at 2 runs per tick, then the release, then the end of the sequence
    CHECK_EQ(ds::snd_player_active_mask(), 0);
    CHECK_EQ(peek32(kWork + 4) & 1, 0u);
    CHECK(!ds::spu.ch[4].busy);
    CHECK_EQ(ds::snd_channel_key(4), -1);
    CHECK_EQ(peek32(kWork + 0x20 + 0x20), 16u);  // ticks played by player 0
    CHECK_EQ(ds::snd_stats.sequences_ended, 1u);
    CHECK_EQ(ds::snd_stats.notes, 1u);
}

TEST(snd_sequence_variables_loops_and_calls) {
    Cpu cpu = fresh();
    ds::advance(cpu, ds::kSndFirstInterval - ds::kSndIntervalCycles / 2);
    sound_data(127);
    // var0 = 5; 3 times { var0 += 1; rest 1 }; var0 == 8 ? var1 = 7; call 0x20; var1 += 1; end.
    // At 0x20: var0 += 10; return.
    start_seq({0xB0, 0x00, 0x05, 0x00,        // 0x00
               0xD4, 0x03,                    // 0x04 loop 3 times
               0xB1, 0x00, 0x01, 0x00,        // 0x06
               0x80, 0x01,                    // 0x0A rest 1 tick
               0xFC,                          // 0x0C loop end
               0xB8, 0x00, 0x08, 0x00,        // 0x0D var0 == 8
               0xA2, 0xB0, 0x01, 0x07, 0x00,  // 0x11 if true: var1 = 7
               0x95, 0x20, 0x00, 0x00,        // 0x16 call 0x20
               0xB1, 0x01, 0x01, 0x00,        // 0x1A
               0xFF, 0x00,                    // 0x1E end
               0xB1, 0x00, 0x0A, 0x00,        // 0x20
               0xFD});                        // 0x24 return
    CHECK_EQ(peek16(kWork + 0x20), 0xFFFFu);  // the player's variables start at -1
    intervals(cpu, 12);
    CHECK_EQ(peek16(kWork + 0x20), 18u);  // 5 + 3 + 10
    CHECK_EQ(peek16(kWork + 0x22), 8u);   // 7 + 1
    CHECK_EQ(ds::snd_player_active_mask(), 0);
    CHECK_EQ(ds::snd_stats.notes, 0u);
}

TEST(snd_parameters_and_numbering_2004) {
    Cpu cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);
    sound_data(127);
    constexpr uint32_t kList = 0x02010000, kWork2 = 0x02011000;
    auto command = [&](uint32_t at, uint32_t next, uint32_t id, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
        const uint32_t words[6] = {next, id, a0, a1, a2, a3};
        for (int i = 0; i < 6; ++i) write32(cpu, at + 4 * i, words[i]);
    };
    auto send = [&](uint32_t list) { write32(cpu, 0x04000188, 7 | (list << 6)); };
    command(kList, 0, 25, kWork2, 0, 0, 0);  // SHARED_WORK as the SDK of 2004 numbers it
    send(kList);
    CHECK_EQ(ds::snd_shared_work(), kWork2);
    poke(kSeq, {0x80, 0x7F, 0xFF});
    // START_SEQ 0, PLAYER_PARAM 3 (player 0, offset 5 = volume, 100, 1 byte), MASTER_VOLUME 20, then
    // SURROUND_DECAY 19 with what the game sends (0x3000): not a master volume (0x3000 & 0x7F would be 0).
    command(kList + 0x40, kList + 0x60, 0, 0, kSeq, 0, kBank);
    command(kList + 0x60, kList + 0x80, 3, 0, 5, 100, 1);
    command(kList + 0x80, kList + 0x90, 20, 90, 0, 0, 0);
    command(kList + 0x90, 0, 19, 0x3000, 0, 0, 0);
    send(kList + 0x40);
    CHECK_EQ(read32(cpu, kWork2), 2u);  // finishCommandTag
    CHECK_EQ(ds::snd_player_active_mask(), 1);
    CHECK_EQ(ds::snd_player_volume(0), 100);
    CHECK_EQ(ds::spu.master_volume, 90);
    CHECK_EQ(read32(cpu, kWork2 + 4) & 1, 1u);
    // STOP_SEQ 1.
    command(kList + 0xA0, 0, 1, 0, 0, 0, 0);
    send(kList + 0xA0);
    CHECK_EQ(ds::snd_player_active_mask(), 0);
    CHECK_EQ(read32(cpu, kWork2 + 4) & 1, 0u);
    // INVALIDATE_SEQ 27 and INVALIDATE_BANK 28 (as the game uses them: the range of the freed data) stop
    // a player using it; a range around neither stops nothing.
    command(kList + 0xC0, kList + 0xE0, 0, 0, kSeq, 0, kBank);
    command(kList + 0xE0, kList + 0x100, 28, kSeq, kSeq + 0x10, 0, 0);
    command(kList + 0x100, 0, 29, kSeq, kSeq + 0x10, 0, 0);
    send(kList + 0xC0);
    CHECK_EQ(ds::snd_player_active_mask(), 1);
    command(kList + 0x120, 0, 27, kSeq, kSeq + 0x10, 0, 0);
    send(kList + 0x120);
    CHECK_EQ(ds::snd_player_active_mask(), 0);
    command(kList + 0x140, kList + 0x160, 0, 0, kSeq, 0, kBank);
    command(kList + 0x160, 0, 28, kBank, kBank + 0x100, 0, 0);
    send(kList + 0x140);
    CHECK_EQ(ds::snd_player_active_mask(), 0);
}

TEST(snd_direct_channel_and_timer) {
    fresh();
    constexpr uint32_t kData = 0x02100000;
    poke(kData, {0x40, 0x40, 0x40, 0x40});
    ds::snd_list_begin();
    // SETUP_CHANNEL_PCM: channel 3, timer 512; address; length 1, shift 0, volume 127; loop start 0, pan 0,
    // PCM8, looping. Then START_TIMER for channel 3.
    ds::snd_command(ds::SndCmd::SetupChannelPcm, 3 | 512u << 16, kData, 1 | 127u << 24, 0 | 0u << 16 | 0u << 24 | 1u << 26);
    CHECK(!ds::spu.ch[3].busy);
    ds::snd_command(ds::SndCmd::StartTimer, 1u << 3, 0, 0, 0);
    ds::snd_list_end();
    CHECK(ds::spu.ch[3].busy);
    CHECK_EQ(ds::spu.ch[3].timer, 0x10000 - 512);
    std::vector<int16_t> f = render(2);
    CHECK_EQ(f[0], 16384);
    CHECK_EQ(f[2], 16384);
    ds::snd_list_begin();
    ds::snd_command(ds::SndCmd::StopTimer, 1u << 3, 0, 0, 0);
    ds::snd_list_end();
    CHECK(!ds::spu.ch[3].busy);
}

TEST(snd_envelope_attack_decay_sustain) {
    Cpu cpu = fresh();
    ds::advance(cpu, ds::kSndFirstInterval - ds::kSndIntervalCycles / 2);
    // Attack 100 (the level times 155/256 each run), decay 100 (295 per run), sustain 64 (-6 dB).
    sound_data(127, 100, 100, 64);
    start_seq({0x81, 0x00, 0x3C, 0x7F, 0x64, 0xFF});  // a note of 100 ticks
    intervals(cpu, 2);
    CHECK(ds::spu.ch[4].busy);
    CHECK_EQ(ds::spu.ch[4].shift, 3);  // still quiet: below -24 dB
    intervals(cpu, 70);  // about 23 runs of attack, 26 of decay, then the sustain level
    const uint16_t v = ds::snd_decibel_volume(-60);  // volume 64: 200 * log10(64 / 127) = -60 tenths of dB
    CHECK_EQ(ds::spu.ch[4].volume, v & 0xFF);
    CHECK_EQ(ds::spu.ch[4].shift, v >> 8);
    CHECK_EQ(ds::snd_player_active_mask(), 1);
}

// What Super Mario 64 DS sends when it starts (game.log of 0.10): channels 1 and 3 locked; they play back
// what captures 0 and 1 record of the left and right mixer (PCM16, 0x200 words, looping); the output is
// channels 1 + 3 only (their pans 0 and 127 split it into left and right); surround decay 0x3000. The
// sequence's note must come out, one buffer (1024 frames) later.
TEST(snd_capture_output_as_in_sm64ds) {
    Cpu cpu = fresh();
    write16(cpu, 0x04000184, 0x8408);
    sound_data(127);
    constexpr uint32_t kList = 0x02010000, kWork2 = 0x02011000, kBuf1 = 0x02012000, kBuf3 = 0x02013000;
    auto command = [&](uint32_t at, uint32_t next, uint32_t id, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
        const uint32_t words[6] = {next, id, a0, a1, a2, a3};
        for (int i = 0; i < 6; ++i) write32(cpu, at + 4 * i, words[i]);
    };
    auto send = [&](uint32_t list) { write32(cpu, 0x04000188, 7 | (list << 6)); };
    command(kList, 0, 25, kWork2, 0, 0, 0);
    send(kList);
    poke(kSeq, {0x81, 0x00, 0x3C, 0x7F, 0x60, 0xFF});  // key 60 for 96 ticks
    const uint32_t cmds[][5] = {
        {22, 0xA, 0, 0, 0},
        {11, 1 | 0x200u << 16, kBuf1, 0x200 | 127u << 24, 0u << 16 | 1u << 24 | 1u << 26},
        {11, 3 | 0x200u << 16, kBuf3, 0x200 | 127u << 24, 127u << 16 | 1u << 24 | 1u << 26},
        {14, kBuf1, 0x200, 0x20000000, 0},
        {14, kBuf3, 0x200, 0xA0000000, 0},
        {21, 3, 3, 1, 1},
        {9, 0xA, 3, 0, 0},
        {19, 0x3000, 0, 0, 0},
        {0, 0, kSeq, 0, kBank},
    };
    const uint32_t n = sizeof cmds / sizeof cmds[0];
    for (uint32_t i = 0; i < n; ++i) {
        const uint32_t at = kList + 0x40 + 0x20 * i;
        command(at, i + 1 < n ? at + 0x20 : 0, cmds[i][0], cmds[i][1], cmds[i][2], cmds[i][3], cmds[i][4]);
    }
    send(kList + 0x40);
    CHECK_EQ(read32(cpu, kWork2), 2u);
    CHECK_EQ(ds::spu.master_volume, 127);
    CHECK(ds::spu.ch[1].busy && ds::spu.ch[3].busy && ds::spu.cap[0].busy && ds::spu.cap[1].busy);
    CHECK_EQ(ds::spu.ch[1].volume, 127);  // channels 1 and 3: no surround decay
    CHECK_EQ(ds::spu.ch[3].volume, 127);
    CHECK_EQ(ds::snd_player_active_mask(), 1);

    std::vector<int16_t> out;
    ds::spu_take(out);
    ds::advance(cpu, ds::kSndFirstInterval);
    intervals(cpu, 2);  // the note is allocated (channel 4 comes first; 1 and 3 are locked) and started
    CHECK(ds::spu.ch[4].busy);
    CHECK_EQ(ds::spu.ch[4].volume, 127);  // pan 64: no surround decay
    intervals(cpu, 10);  // more than one buffer
    ds::snd_render_to_now();
    out.clear();
    ds::spu_take(out);
    CHECK(out.size() > 2048);
    CHECK_EQ(out[out.size() - 2], 8192);  // the mixer's half to each side, back through capture and channel 1
    CHECK_EQ(out[out.size() - 1], 8192);  // ... and channel 3
    CHECK(ds::spu.stats.loud_frames > 0);

    // Surround decay on a channel the driver sets up: hard left or right is quieter, the middle is not.
    ds::snd_list_begin();
    ds::snd_command(ds::SndCmd::SetupChannelPcm, 5 | 512u << 16, kBuf1, 1 | 127u << 24, 0u << 16 | 1u << 26);
    ds::snd_command(ds::SndCmd::SetupChannelPcm, 6 | 512u << 16, kBuf1, 1 | 127u << 24, 127u << 16 | 1u << 26);
    ds::snd_command(ds::SndCmd::SetupChannelPcm, 7 | 512u << 16, kBuf1, 1 | 127u << 24, 64u << 16 | 1u << 26);
    ds::snd_list_end();
    CHECK_EQ(ds::spu.ch[5].volume, 109);  // 127 * (0x3000 * 40 + (0x7FFF - 0x3000) * 64) >> 21
    CHECK_EQ(ds::spu.ch[6].volume, 109);
    CHECK_EQ(ds::spu.ch[7].volume, 127);
    ds::snd_list_begin();
    ds::snd_command(ds::SndCmd::ChannelPan, 1u << 7, 10, 0, 0);
    ds::snd_command(ds::SndCmd::SurroundDecay, 0, 0, 0, 0);
    ds::snd_list_end();
    CHECK_EQ(ds::spu.ch[7].pan, 10);
    CHECK_EQ(ds::spu.ch[5].volume, 126);  // decay 0 still scales once (as the driver does), then no more
    ds::snd_list_begin();
    ds::snd_command(ds::SndCmd::ChannelVolume, 1u << 5, 127, 0, 0);
    ds::snd_list_end();
    CHECK_EQ(ds::spu.ch[5].volume, 127);
}
