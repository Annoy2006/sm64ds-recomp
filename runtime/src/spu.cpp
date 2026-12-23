// The DS's sound hardware: see spu.hpp. Behaviour after GBATEK ("DS Sound Channels", "DS Sound
// Capture", "DS Sound Control"); the code is this project's own.
#include "spu.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "memory.hpp"

namespace ds {

Spu spu;

namespace {

// IMA-ADPCM step sizes and index changes (the standard tables, as the DS uses them).
constexpr std::array<int32_t, 89> kAdpcmStep = {
    7,     8,     9,     10,    11,    12,    13,    14,    16,    17,    19,    21,    23,    25,    28,
    31,    34,    37,    41,    45,    50,    55,    60,    66,    73,    80,    88,    97,    107,   118,
    130,   143,   157,   173,   190,   209,   230,   253,   279,   307,   337,   371,   408,   449,   494,
    544,   598,   658,   724,   796,   876,   963,   1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
    2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,  5894,  6484,  7132,  7845,  8630,
    9493,  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
constexpr std::array<int32_t, 8> kAdpcmIndex = {-1, -1, -1, -1, 2, 4, 6, 8};
constexpr std::array<int, 4> kShiftBits = {0, 1, 2, 4};

// Main RAM as the ARM7 sees it (4 MB, repeated up to 0x02FFFFFF); anything else reads 0.
uint8_t ram8(uint32_t addr) {
    if ((addr >> 24) != 0x02 || mem.main_ram.empty()) {
        ++spu.stats.bad_reads;
        return 0;
    }
    return mem.main_ram[addr & (mem.main_ram.size() - 1)];
}
int16_t ram16(uint32_t addr) { return static_cast<int16_t>(ram8(addr) | ram8(addr + 1) << 8); }
void ram_write8(uint32_t addr, uint8_t v) {
    if ((addr >> 24) != 0x02 || mem.main_ram.empty()) {
        ++spu.stats.bad_reads;
        return;
    }
    mem.main_ram[addr & (mem.main_ram.size() - 1)] = v;
}

int32_t clamp16(int64_t v) { return static_cast<int32_t>(std::clamp<int64_t>(v, -32768, 32767)); }

void adpcm_decode(SpuChannel& c, uint32_t pos) {
    const uint8_t byte = ram8(c.source + 4 + pos / 2);
    const int nibble = pos & 1 ? byte >> 4 : byte & 15;
    const int32_t step = kAdpcmStep[c.adpcm_index];
    int32_t diff = step / 8;
    if (nibble & 1) diff += step / 4;
    if (nibble & 2) diff += step / 2;
    if (nibble & 4) diff += step;
    c.adpcm_value = nibble & 8 ? std::max(c.adpcm_value - diff, -0x7FFF) : std::min(c.adpcm_value + diff, 0x7FFF);
    c.adpcm_index = std::clamp(c.adpcm_index + kAdpcmIndex[nibble & 7], 0, 88);
}

// Loads the sample at c.pos into c.sample.
void fetch(SpuChannel& c) {
    if (c.format == kSpuAdpcm) {
        if (c.pos == spu_loop_samples(c) && !c.loop_saved) {
            c.loop_value = c.adpcm_value;
            c.loop_index = c.adpcm_index;
            c.loop_saved = true;
        }
        adpcm_decode(c, c.pos);
        c.sample = c.adpcm_value;
    } else {
        c.sample = spu_sample_at(c, c.pos);
    }
}

// One timer overflow.
void step(int i, SpuChannel& c) {
    if (c.format == kSpuPsg) {
        if (i >= 8 && i <= 13) {
            c.step = (c.step + 1) & 7;
            c.sample = c.duty != 7 && c.step <= c.duty ? 0x7FFF : -0x7FFF;
        } else if (i >= 14) {
            if (c.lfsr & 1) {
                c.lfsr = static_cast<uint16_t>((c.lfsr >> 1) ^ 0x6000);
                c.sample = -0x7FFF;
            } else {
                c.lfsr >>= 1;
                c.sample = 0x7FFF;
            }
        }
        return;
    }
    ++c.pos;
    if (c.pos >= spu_total_samples(c)) {
        if (c.repeat == kSpuOneShot || c.repeat == 3 || spu_total_samples(c) == 0) {
            c.busy = false;
            if (!c.hold) c.sample = 0;
            return;
        }
        // Loop (manual mode loops too here: the hardware would read on past the end).
        c.pos = spu_loop_samples(c);
        if (c.format == kSpuAdpcm && c.loop_saved) {
            c.adpcm_value = c.loop_value;
            c.adpcm_index = c.loop_index;
        }
    }
    fetch(c);
}

// Moves a timer on by one output frame (512 ticks of 16.76 MHz); returns the overflows.
uint32_t tick(uint32_t& counter, uint16_t timer) {
    const uint32_t period = 0x10000u - timer;
    counter += kSpuCyclesPerFrame / 2;
    if (counter < period) return 0;
    const uint32_t n = counter / period;
    counter -= n * period;
    return n;
}

void capture_write(SpuCapture& k, int32_t value) {
    if (k.pcm8) {
        ram_write8(k.dest + k.pos, static_cast<uint8_t>(value >> 8));
        k.pos += 1;
    } else {
        ram_write8(k.dest + k.pos, static_cast<uint8_t>(value));
        ram_write8(k.dest + k.pos + 1, static_cast<uint8_t>(value >> 8));
        k.pos += 2;
    }
    const uint32_t bytes = std::max<uint32_t>(k.length, 1) * 4;
    if (k.pos >= bytes) {
        k.pos = 0;
        if (k.one_shot) k.busy = false;
    }
}

void render_frame() {
    int64_t mix_l = 0, mix_r = 0;
    std::array<int32_t, 16> left{}, right{};
    for (int i = 0; i < 16; ++i) {
        SpuChannel& c = spu.ch[i];
        if (!c.busy) continue;
        // The current sample goes out, then the timer moves the channel on.
        const int32_t vol = c.volume == 127 ? 128 : c.volume;
        const int32_t pan = c.pan == 127 ? 128 : c.pan;
        const int32_t v = (c.sample * vol >> 7) >> kShiftBits[c.shift & 3];
        left[i] = v * (128 - pan) >> 7;
        right[i] = v * pan >> 7;
        const uint32_t n = std::min<uint32_t>(tick(c.counter, c.timer), 4096);
        for (uint32_t k = 0; k < n && c.busy; ++k) step(i, c);
        if ((i == 1 && !spu.ch1_to_mixer) || (i == 3 && !spu.ch3_to_mixer)) continue;
        mix_l += left[i];
        mix_r += right[i];
    }
    // Capture records what the mixer put out, before the master volume.
    for (int k = 0; k < 2; ++k) {
        SpuCapture& cap = spu.cap[k];
        if (!cap.busy) continue;
        const uint32_t n = std::min<uint32_t>(tick(cap.counter, spu.ch[k ? 3 : 1].timer), 4096);
        const int32_t in = cap.from_channel ? clamp16(k ? right[2] + left[2] : left[0] + right[0])
                                            : clamp16(k ? mix_r : mix_l);
        for (uint32_t j = 0; j < n && cap.busy; ++j) capture_write(cap, in);
    }
    auto select = [&](uint8_t sel, int64_t mix, bool is_left) -> int64_t {
        const int32_t c1 = is_left ? left[1] : right[1], c3 = is_left ? left[3] : right[3];
        switch (sel & 3) {
            case 1: return c1;
            case 2: return c3;
            case 3: return c1 + c3;
            default: return mix;
        }
    };
    const int64_t master = spu.master_volume == 127 ? 128 : spu.master_volume;
    const int32_t l = clamp16(select(spu.out_left, mix_l, true) * master >> 7);
    const int32_t r = clamp16(select(spu.out_right, mix_r, false) * master >> 7);
    spu.out.push_back(static_cast<int16_t>(l));
    spu.out.push_back(static_cast<int16_t>(r));
    SpuStats& s = spu.stats;
    ++s.frames;
    const int32_t m = std::max(std::abs(l), std::abs(r));
    if (m > 64) ++s.loud_frames;
    s.peak = std::max(s.peak, m);
    s.sum_squares += (static_cast<double>(l) * l + static_cast<double>(r) * r) / 2;
}

}  // namespace

int32_t spu_sample_at(const SpuChannel& c, uint32_t pos) {
    switch (c.format) {
        case kSpuPcm8: return static_cast<int8_t>(ram8(c.source + pos)) * 256;
        case kSpuPcm16: return ram16(c.source + pos * 2);
        default: return 0;
    }
}

uint32_t spu_total_samples(const SpuChannel& c) {
    const uint32_t words = c.loop_start + c.length;
    switch (c.format) {
        case kSpuPcm8: return words * 4;
        case kSpuPcm16: return words * 2;
        case kSpuAdpcm: return words ? (words - 1) * 8 : 0;
        default: return 0;
    }
}

uint32_t spu_loop_samples(const SpuChannel& c) {
    switch (c.format) {
        case kSpuPcm8: return c.loop_start * 4u;
        case kSpuPcm16: return c.loop_start * 2u;
        case kSpuAdpcm: return c.loop_start ? (c.loop_start - 1u) * 8 : 0;
        default: return 0;
    }
}

void spu_reset() {
    spu = Spu{};
}

void spu_start(int i) {
    SpuChannel& c = spu.ch[i & 15];
    c.busy = true;
    c.counter = 0;
    c.pos = 0;
    c.step = 0;
    c.lfsr = 0x7FFF;
    c.loop_saved = false;
    ++spu.stats.channel_starts;
    spu.stats.busy_seen |= static_cast<uint16_t>(1u << (i & 15));
    if (c.format == kSpuPsg) {  // PSG starts high (step 0), noise silent until its first step
        c.sample = i >= 8 && i <= 13 && c.duty != 7 ? 0x7FFF : 0;
        return;
    }
    if (c.format == kSpuAdpcm) {
        c.adpcm_value = ram16(c.source);
        if (c.adpcm_value == -0x8000) c.adpcm_value = -0x7FFF;
        c.adpcm_index = std::min<int32_t>(ram8(c.source + 2) & 0x7F, 88);
    }
    if (spu_total_samples(c) == 0) {
        c.busy = false;
        c.sample = 0;
        return;
    }
    fetch(c);
}

void spu_stop(int i, bool hold) {
    SpuChannel& c = spu.ch[i & 15];
    c.busy = false;
    c.hold = hold;
    if (!hold) c.sample = 0;
}

void spu_start_capture(int i) {
    SpuCapture& k = spu.cap[i & 1];
    k.busy = true;
    k.counter = 0;
    k.pos = 0;
    ++spu.stats.capture_starts;
    if (k.add) ++spu.stats.capture_add;
}

void spu_render_until(uint64_t cycle) {
    while (spu.next_frame + kSpuCyclesPerFrame <= cycle) {
        render_frame();
        spu.next_frame += kSpuCyclesPerFrame;
    }
    // Nobody takes the frames (no window, no recording): keep at most 4 seconds.
    constexpr size_t kMax = size_t{kSpuSampleRate} * 2 * 4;
    if (spu.out.size() > kMax) spu.out.erase(spu.out.begin(), spu.out.end() - kMax / 2);
}

void spu_take(std::vector<int16_t>& frames) {
    frames.insert(frames.end(), spu.out.begin(), spu.out.end());
    spu.out.clear();
}

std::string spu_summary() {
    const SpuStats& s = spu.stats;
    char buf[320];
    const double seconds = static_cast<double>(s.frames) / kSpuSampleRate;
    const double rms = s.frames ? std::sqrt(s.sum_squares / static_cast<double>(s.frames)) : 0;
    auto db = [](double v) { return v > 0 ? 20 * std::log10(v / 32768.0) : -999.0; };
    std::snprintf(buf, sizeof buf,
                  "sound output: %.1f s rendered, %.1f s of it audible, peak %.1f dB, average %.1f dB; "
                  "%llu channel starts (channels used %04x), %llu capture starts",
                  seconds, static_cast<double>(s.loud_frames) / kSpuSampleRate, db(s.peak), db(rms),
                  static_cast<unsigned long long>(s.channel_starts), s.busy_seen,
                  static_cast<unsigned long long>(s.capture_starts));
    std::string out = buf;
    static const char* const kSources[4] = {"mixer", "channel 1", "channel 3", "channels 1+3"};
    std::snprintf(buf, sizeof buf, "; master volume %d, output left from %s, right from %s%s%s", spu.master_volume,
                  kSources[spu.out_left & 3], kSources[spu.out_right & 3], spu.ch1_to_mixer ? "" : ", channel 1 not to the mixer",
                  spu.ch3_to_mixer ? "" : ", channel 3 not to the mixer");
    out += buf;
    if (s.bad_reads) out += "; " + std::to_string(s.bad_reads) + " sample reads outside main RAM";
    if (s.capture_add) out += "; capture 'add' mode used (not emulated)";
    return out;
}

bool WavWriter::open(const std::string& path, int rate) {
    close();
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_) return false;
    bytes_ = 0;
    uint8_t h[44] = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E', 'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 2, 0};
    auto put32 = [&](int at, uint32_t v) {
        for (int k = 0; k < 4; ++k) h[at + k] = static_cast<uint8_t>(v >> (8 * k));
    };
    put32(24, static_cast<uint32_t>(rate));
    put32(28, static_cast<uint32_t>(rate) * 4);
    h[32] = 4;
    h[34] = 16;
    std::memcpy(h + 36, "data", 4);
    std::fwrite(h, 1, sizeof h, file_);
    return true;
}

void WavWriter::write(const std::vector<int16_t>& frames) {
    if (!file_ || frames.empty()) return;
    for (int16_t s : frames) {
        const uint8_t b[2] = {static_cast<uint8_t>(s), static_cast<uint8_t>(static_cast<uint16_t>(s) >> 8)};
        std::fwrite(b, 1, 2, file_);
    }
    bytes_ += static_cast<uint32_t>(frames.size() * 2);
}

void WavWriter::close() {
    if (!file_) return;
    auto put32 = [&](long at, uint32_t v) {
        std::fseek(file_, at, SEEK_SET);
        const uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v >> 16),
                              static_cast<uint8_t>(v >> 24)};
        std::fwrite(b, 1, 4, file_);
    };
    put32(4, 36 + bytes_);
    put32(40, bytes_);
    std::fclose(file_);
    file_ = nullptr;
}

}  // namespace ds
