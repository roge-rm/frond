#ifndef FROND_NOKIA_TONE_H
#define FROND_NOKIA_TONE_H

#include <cstddef>
#include <cstdint>
#include <vector>

// Tones Nokia's phone processor plays by itself: beeps, DTMF digits and ring tones in the
// Smart Messaging format (.rng). One plays at a time.
class NokiaTone {
   public:
    static constexpr uint32_t rate = 44100;

    // A stretch of one or two frequencies, or silence. Lengths are in samples.
    struct Step {
        uint16_t first = 0, second = 0;
        uint8_t level = 0;  // 0 to 10.
        uint32_t samples = 0;
    };

    // Reads a tone program: a beep or digits (from 00 11) or a ring tone (from 02 4a 3a). level is 1 to 10.
    // Empty if it isn't one.
    static std::vector<Step> parse(const uint8_t* data, size_t size, unsigned level, bool& forever);
    // A digit's two frequencies held until the next play or stop. Empty for anything else.
    static std::vector<Step> digit(uint8_t key, unsigned level);

    void play(std::vector<Step> steps, bool forever);
    void stop();
    bool playing() const { return step < steps.size(); }
    // The next sample, 0 when nothing plays.
    int16_t next();

    template <class A> void archive(A& a) {
        uint32_t count = uint32_t(steps.size()), at = uint32_t(step);
        a.Do32(count).Require(count <= maxSteps, "phone tone");
        if (!a.ok()) return;
        steps.resize(count);
        for (auto& s : steps) a.Do16(s.first).Do16(s.second).Do8(s.level).Do32(s.samples);
        a.DoBool(repeat).Do32(at).Do32(done).Do32(phase[0]).Do32(phase[1]);
        a.Require(at <= count && (at == count || done < steps[at].samples), "phone tone");
        step = at;
    }

   private:
    static constexpr size_t maxSteps = 4096;

    std::vector<Step> steps;
    size_t step = 0;
    bool repeat = false;
    uint32_t done = 0;
    uint32_t phase[2]{};
};

#endif
