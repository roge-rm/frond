#include "nokia_tone.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace {
constexpr uint32_t endless = UINT32_MAX;
// A tone rises and falls over a millisecond, so it doesn't click.
constexpr uint32_t ramp = NokiaTone::rate / 1000;

// A whole turn of a sine, 1024 steps.
const std::array<int16_t, 1024>& sine() {
    static const auto table = [] {
        std::array<int16_t, 1024> t{};
        for (size_t i = 0; i < t.size(); ++i) t[i] = int16_t(std::lround(32767 * std::sin(2 * 3.14159265358979323846 * double(i) / t.size())));
        return t;
    }();
    return table;
}

// The peak for each level, 3 dB apart. Two frequencies share it.
constexpr std::array<int32_t, 11> peaks{0, 725, 1024, 1447, 2045, 2888, 4080, 5763, 8140, 11498, 16242};

struct Bits {
    const uint8_t* data;
    size_t size, at = 0;
    bool ended = false;
    unsigned take(unsigned count) {
        unsigned value = 0;
        for (; count; --count, ++at) {
            if (at / 8 >= size) {
                ended = true;
                return 0;
            }
            value = value << 1 | (data[at / 8] >> (7 - at % 8) & 1);
        }
        return value;
    }
};

bool frequencies(uint8_t key, uint16_t& low, uint16_t& high) {
    static constexpr char keys[] = "123A456B789C*0#D";
    static constexpr uint16_t rows[] = {697, 770, 852, 941}, columns[] = {1209, 1336, 1477, 1633};
    for (unsigned i = 0; i < 16; ++i)
        if (uint8_t(keys[i]) == key) {
            low = rows[i / 4];
            high = columns[i % 4];
            return true;
        }
    return false;
}

// Bytes: 11 n sets a unit of 2n ms, 12 a frequency and a second one, 41 n plays them for n units,
// 04 key plays a digit (0 is a pause) for the length after it, 0a and up to 0b end it.
std::vector<NokiaTone::Step> parseBeep(const uint8_t* data, size_t size, unsigned level) {
    std::vector<NokiaTone::Step> steps;
    unsigned unit = 5;
    uint16_t first = 0, second = 0;
    const auto samples = [&](unsigned count) { return uint32_t(count * unit * 2 * NokiaTone::rate / 1000); };
    for (size_t i = 1; i < size;) {
        const uint8_t code = data[i++];
        const auto byte = [&](size_t at) { return i + at < size ? data[i + at] : uint8_t(0); };
        if (code == 0x0b) break;
        if (code == 0x11) {
            unit = std::max<unsigned>(byte(0), 1);
            i += 1;
        } else if (code == 0x12) {
            first = byte(0) << 8 | byte(1);
            second = byte(2) << 8 | byte(3);
            i += 4;
        } else if (code == 0x41) {
            if (byte(0)) steps.push_back({first, second, uint8_t(level), samples(byte(0))});
            i += 1;
        } else if (code == 0x04) {
            uint16_t low = 0, high = 0;
            const bool sounds = frequencies(byte(0), low, high);
            if (byte(1)) steps.push_back({low, high, uint8_t(sounds ? level : 0), samples(byte(1))});
            i += 2;
        }
    }
    return steps;
}

// Nokia's Smart Messaging ring tones: a bit stream of notes in up to four patterns.
struct RingTone {
    static constexpr std::array<uint16_t, 32> tempos{25,  28,  31,  35,  40,  45,  50,  56,  63,  70,  80,
                                                     90,  100, 112, 125, 140, 160, 180, 200, 225, 250, 285,
                                                     320, 355, 400, 450, 500, 565, 635, 715, 800, 900};
    // C to H above the first scale's A, in tenths of a hertz.
    static constexpr std::array<uint16_t, 13> notes{0, 5233, 5544, 5873, 6223, 6593, 6985, 7400, 7840, 8306, 8800, 9323, 9878};

    unsigned level = 0, tempo = 63, scale = 1, style = 0, volume = 7;
    std::vector<NokiaTone::Step> steps;

    void note(unsigned value, unsigned length, unsigned longer) {
        uint32_t samples = uint32_t(uint64_t(NokiaTone::rate) * 240 / tempo) >> std::min(length, 5u);
        if (longer == 1) samples = samples * 3 / 2;
        else if (longer == 2) samples = samples * 7 / 4;
        else if (longer == 3) samples = samples * 2 / 3;
        // Notes are natural (a short rest after each), joined or staccato.
        const uint32_t sounding = style == 1 ? samples : style == 2 ? samples / 2 : samples - samples / 16;
        if (value && value < notes.size()) {
            // An A of 440 Hz is the first scale's, so its C is an octave down.
            const uint16_t hertz = uint16_t(((uint32_t(notes[value]) << scale) / 2 + 5) / 10);
            const unsigned loud = (level * std::min(volume, 7u) + 6) / 7;
            steps.push_back({hertz, 0, uint8_t(loud), sounding});
            if (samples > sounding) steps.push_back({0, 0, 0, samples - sounding});
        } else {
            steps.push_back({0, 0, 0, samples});
        }
    }
};

std::vector<NokiaTone::Step> parseRingTone(const uint8_t* data, size_t size, unsigned level, size_t limit, bool& forever) {
    constexpr unsigned programming = 0x25, unicode = 0x22, sound = 0x1d;
    constexpr unsigned basicSong = 1, temporarySong = 2, patternHeader = 0;
    constexpr unsigned noteCode = 1, scaleCode = 2, styleCode = 3, tempoCode = 4, volumeCode = 5;
    constexpr unsigned loopForever = 15;
    Bits bits{data, size};
    bits.take(8);
    bool wide = false;
    if (bits.take(7) != programming) return {};
    bits.take(1);
    unsigned part = bits.take(7);
    if (part == unicode) {
        wide = true;
        bits.take(1);
        part = bits.take(7);
    }
    if (part != sound) return {};
    const unsigned song = bits.take(3);
    if (song == basicSong)
        for (unsigned left = bits.take(4); left; --left) bits.take(wide ? 16 : 8);
    else if (song != temporarySong) return {};

    struct Pattern { size_t start = 0; unsigned codes = 0; };
    std::array<Pattern, 4> patterns{};
    RingTone tone;
    tone.level = level;
    for (unsigned left = bits.take(8); left && !bits.ended && tone.steps.size() < limit; --left) {
        if (bits.take(3) != patternHeader) break;
        auto& pattern = patterns[bits.take(2)];
        const unsigned loop = bits.take(4), codes = bits.take(8);
        // No codes means a pattern played before.
        const size_t after = bits.at;
        if (codes) pattern = {bits.at, codes};
        size_t end = after;
        for (unsigned round = 0; round <= (loop == loopForever ? 0 : loop) && tone.steps.size() < limit; ++round) {
            bits.at = pattern.start;
            for (unsigned i = 0; i < pattern.codes && !bits.ended && tone.steps.size() < limit; ++i) {
                switch (bits.take(3)) {
                    case noteCode: {
                        const unsigned value = bits.take(4), length = bits.take(3);
                        tone.note(value, length, bits.take(2));
                        break;
                    }
                    case scaleCode: tone.scale = bits.take(2); break;
                    case styleCode: tone.style = bits.take(2); break;
                    case tempoCode: tone.tempo = RingTone::tempos[bits.take(5)]; break;
                    case volumeCode: tone.volume = bits.take(4); break;
                    default: bits.ended = true; break;
                }
            }
            if (codes) end = bits.at;
        }
        if (loop == loopForever) {
            forever = true;
            break;
        }
        bits.at = end;
    }
    return std::move(tone.steps);
}
}  // namespace

std::vector<NokiaTone::Step> NokiaTone::parse(const uint8_t* data, size_t size, unsigned level, bool& forever) {
    forever = false;
    level = std::clamp(level, 1u, 10u);
    std::vector<Step> steps;
    if (size >= 2 && data[0] == 0 && data[1] == 0x11) steps = parseBeep(data, size, level);
    else if (size >= 4 && data[1] == 0x4a) steps = parseRingTone(data, size, level, maxSteps - 2, forever);
    steps.erase(std::remove_if(steps.begin(), steps.end(), [](const Step& s) { return !s.samples; }), steps.end());
    if (steps.size() > maxSteps) steps.resize(maxSteps);
    if (steps.empty()) forever = false;
    return steps;
}

std::vector<NokiaTone::Step> NokiaTone::digit(uint8_t key, unsigned level) {
    uint16_t low = 0, high = 0;
    if (!frequencies(key, low, high)) return {};
    return {{low, high, uint8_t(std::clamp(level, 1u, 10u)), endless}};
}

void NokiaTone::play(std::vector<Step> next, bool forever) {
    steps = std::move(next);
    repeat = forever;
    step = 0;
    done = phase[0] = phase[1] = 0;
}

void NokiaTone::stop() { play({}, false); }

int16_t NokiaTone::next() {
    if (!playing()) return 0;
    const Step now = steps[step];
    int32_t value = 0;
    if (now.first && now.level) {
        const auto& table = sine();
        // Phases are fractions of a turn, 32 bits. The table index is their top ten.
        const auto part = [&](uint16_t hertz, uint32_t& at) {
            const int32_t sample = table[at >> 22];
            at += uint32_t((uint64_t(hertz) << 32) / rate);
            return sample;
        };
        value = part(now.first, phase[0]);
        if (now.second) value = (value + part(now.second, phase[1])) / 2;
        value = value * peaks[std::min<size_t>(now.level, peaks.size() - 1)] / 32768;
        const uint32_t left = now.samples - done;
        const uint32_t edge = std::min({done, now.samples == endless ? ramp : left, ramp});
        value = value * int32_t(edge) / int32_t(ramp);
    }
    if (now.samples == endless) {
        done = std::min(done + 1, ramp);
    } else if (++done >= now.samples) {
        done = phase[0] = phase[1] = 0;
        if (++step == steps.size() && repeat) step = 0;
    }
    return int16_t(value);
}
