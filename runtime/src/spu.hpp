// The DS's sound hardware (the ARM7's SPU): 16 channels, 2 capture units and the mixer. The ARM7 alone
// reaches it, so in this runtime only the sound driver (snd_driver.cpp) programs it, through the
// functions below, which mirror the registers (GBATEK "DS Sound").
//
// - Channels 0-15 play PCM8, PCM16 or IMA-ADPCM samples from main RAM; channels 8-13 can also play a
//   square wave (PSG) and 14-15 white noise. A channel's timer counts up at 16.76 MHz from its reload
//   value; each overflow moves it to the next sample (for PSG and noise: the next step).
// - Volume 0-127 (127 counts as 128) with a divider of 1, 2, 4 or 16; pan 0-127 (64 centre).
// - The mixer adds the channels (1 and 3 can be left out), and capture 0/1 can record its left/right
//   output into main RAM at the rate of channel 1/3's timer: the driver's reverb plays the recording back
//   on channels 1 and 3. Output selection, then master volume, clipping to 16 bits.
//
// Output: stereo 16-bit frames at 33.513982 MHz / 1024 = 32728.5 Hz, rendered up to the emulated time.
#pragma once

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace ds {

constexpr uint32_t kSpuCyclesPerFrame = 1024;  // bus cycles per output frame
constexpr int kSpuSampleRate = 32728;          // output frames per second (rounded)

enum SpuFormat : uint8_t { kSpuPcm8 = 0, kSpuPcm16 = 1, kSpuAdpcm = 2, kSpuPsg = 3 };
enum SpuRepeat : uint8_t { kSpuManual = 0, kSpuLoop = 1, kSpuOneShot = 2 };

struct SpuChannel {
    // Registers (SOUNDxCNT, SAD, TMR, PNT, LEN).
    uint8_t volume = 0;   // 0-127
    uint8_t shift = 0;    // divider: 0-3 = 1, 2, 4, 16
    uint8_t pan = 64;     // 0-127
    uint8_t duty = 0;     // PSG: 0-6 = 1/8 to 7/8 high, 7 = always low
    uint8_t repeat = 0;   // SpuRepeat
    uint8_t format = 0;   // SpuFormat
    bool hold = false;    // keep the last sample after a one-shot ends
    bool busy = false;    // the start bit: playing
    uint32_t source = 0;  // sample address
    uint16_t timer = 0;   // reload value; the rate is 16.76 MHz / (0x10000 - timer)
    uint16_t loop_start = 0;  // words
    uint32_t length = 0;      // words after the loop start
    // Playback state.
    uint32_t counter = 0;
    uint32_t pos = 0;  // sample number (ADPCM: counted from after the header word)
    int32_t sample = 0;
    int32_t adpcm_value = 0, adpcm_index = 0, loop_value = 0, loop_index = 0;
    bool loop_saved = false;
    uint16_t lfsr = 0x7FFF;
    uint8_t step = 0;  // PSG duty step 0-7
};

struct SpuCapture {
    bool add = false;       // bit 0 (not emulated, counted)
    bool from_channel = false;  // bit 1: record channel 0/2 instead of the left/right mixer
    bool one_shot = false;  // bit 2
    bool pcm8 = false;      // bit 3
    bool busy = false;      // bit 7
    uint32_t dest = 0;
    uint16_t length = 0;    // words
    uint32_t counter = 0, pos = 0;  // pos in bytes
};

struct SpuStats {
    uint64_t frames = 0, loud_frames = 0;  // rendered; with a sample above -54 dB
    int32_t peak = 0;
    double sum_squares = 0;
    uint64_t channel_starts = 0, capture_starts = 0, bad_reads = 0, capture_add = 0;
    uint16_t busy_seen = 0;  // channels that ever played
};

struct Spu {
    std::array<SpuChannel, 16> ch{};
    std::array<SpuCapture, 2> cap{};
    uint8_t master_volume = 127;
    uint8_t out_left = 0, out_right = 0;  // 0 mixer, 1 channel 1, 2 channel 3, 3 channels 1 and 3
    bool ch1_to_mixer = true, ch3_to_mixer = true;
    uint64_t next_frame = 0;   // bus cycle of the next output frame
    std::vector<int16_t> out;  // rendered frames, left and right, until taken
    SpuStats stats;
};
extern Spu spu;

void spu_reset();
// Starts channel i from the registers' current values (the start bit going from 0 to 1).
void spu_start(int i);
void spu_stop(int i, bool hold = false);
void spu_start_capture(int i);
// Renders the frames due up to bus cycle `cycle`. Never goes back.
void spu_render_until(uint64_t cycle);
// Moves the frames rendered so far into `frames` (appended) and empties the buffer.
void spu_take(std::vector<int16_t>& frames);

// For tests: the sample a channel's data has at sample `pos` (PCM8, PCM16) without moving it.
int32_t spu_sample_at(const SpuChannel& c, uint32_t pos);
// Number of samples in a channel's data (loop start plus loop length) and the loop start, in samples.
uint32_t spu_total_samples(const SpuChannel& c);
uint32_t spu_loop_samples(const SpuChannel& c);

// A few lines for the run log.
std::string spu_summary();

// A 16-bit stereo WAV file written while frames come in.
class WavWriter {
public:
    bool open(const std::string& path, int rate);
    void write(const std::vector<int16_t>& frames);
    void close();
    ~WavWriter() { close(); }
    bool is_open() const { return file_ != nullptr; }

private:
    std::FILE* file_ = nullptr;
    uint32_t bytes_ = 0;
};

}  // namespace ds
