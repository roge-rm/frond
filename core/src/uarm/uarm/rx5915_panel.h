#ifndef FROND_RX5915_PANEL_H
#define FROND_RX5915_PANEL_H

#include <cstdint>

// The rx5915 LCD panel's serial port, which nk drives by hand (0x80245188 to 0x80245538): select low on GPB9, clock on
// GPB5, data in on GPB6 and out on GPJ5. Nine bits a word, the first 0 for a command, and a read's eight bits come right
// after its command. nk powers the panel up again, up to three times, until it reads back as awake, on and of ID 0x15.
// Settings such as the gamma are taken and dropped, as the LCD controller draws the picture. No threads, no time.
class Rx5915Panel {
   public:
    void reset() { *this = {}; }
    // GPBDAT as written. The result is the level on GPJ5, high when the panel isn't answering.
    bool write(uint32_t gpb) {
        const bool clock = gpb & 1u << 5, data = gpb & 1u << 6, rising = clock && !lastClock, falling = !clock && lastClock;
        lastClock = clock;
        if (gpb & 1u << 9) {
            bits = shift = answer = 0;
            answering = false;
            return out = true;
        }
        if (answering) {
            if (falling) {
                out = answer & 0x80;
                answer = uint8_t(answer << 1);
            }
        } else if (rising) {
            shift = uint16_t(shift << 1 | data);
            if (++bits == 9) {
                bits = 0;
                if (!(shift & 0x100)) command(uint8_t(shift));
                shift = 0;
            }
        }
        return out;
    }
    template <class A> void state(A& a) {
        a.Do16(shift).Do8(bits).Do8(answer).DoBool(answering).DoBool(lastClock).DoBool(out).DoBool(awake).DoBool(on);
    }
    bool stateValid() const { return bits < 9 && shift < 0x100; }

   private:
    void command(uint8_t c) {
        switch (c) {
            case 0x10: awake = false; break;
            case 0x11: awake = true; break;
            case 0x28: on = false; break;
            case 0x29: on = true; break;
            case 0x0a: reply(uint8_t(awake << 4 | on << 2)); break;  // power mode
            case 0xdc: reply(0x15); break;                          // ID3
        }
    }
    void reply(uint8_t value) {
        answer = value;
        answering = true;
    }

    uint16_t shift{0};
    uint8_t bits{0}, answer{0};
    bool answering{false}, lastClock{false}, out{true}, awake{false}, on{false};
};

#endif
