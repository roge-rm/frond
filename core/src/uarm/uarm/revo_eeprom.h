#ifndef FROND_REVO_EEPROM_H
#define FROND_REVO_EEPROM_H

// The Revo's 93C46-type serial EEPROM (64 words of 16 bits) and the contents Frond gives a new machine.
// ECust bit-bangs it on PB0 (CS), PB1 (clock), PE2 (data in) and PE3 (data out) and reads all 64 words
// MSB first. The 128 bytes must XOR to 0x42, else the getters that check it give 0 or -2.
// Word n holds bytes 2n (low half) and 2n + 1 (high half), as ECust stores it.

#include <array>
#include <cstdint>
#include <cstring>
#include <string>

#include "Microwire64x16.h"
#include "soc_Windermere.h"

namespace psion5Eeprom {
inline Microwire16x16::State defaults(uint8_t languageIndex = 0, uint8_t keyboardIndex = 0) {
    Microwire16x16::State state{};
    // Calibration margins and a stable device ID. The low byte of word 0 holds the XOR checksum.
    // VArmP2 reads the factory selectors from byte 2 and the 8 MiB size code from byte 3.
    state.words[1] = uint16_t(0x0200 | (languageIndex & 7) << 2 | (keyboardIndex & 7) << 5);
    state.words[5] = 0x1414;
    state.words[6] = 0x1e14;
    state.words[12] = 0x3565;
    state.words[13] = 0x4672;
    uint8_t checksum = 0x42;
    for (uint16_t word : state.words) checksum ^= uint8_t(word) ^ uint8_t(word >> 8);
    state.words[0] = checksum;
    return state;
}
}

struct RevoEepromContents {
    std::array<uint8_t, 128> bytes{};
};

namespace revoEeprom {
constexpr uint8_t checksum = 0x42;

inline RevoEepromContents theraContents(const std::string& name) {
    RevoEepromContents c;
    c.bytes[0x0a] = c.bytes[0x0b] = c.bytes[0x0c] = 20;
    c.bytes[0x0d] = 30;
    c.bytes[0x18] = 0xef;
    c.bytes[0x19] = 0xbe;
    c.bytes[0x1a] = 0xad;
    c.bytes[0x1b] = 0xde;
    c.bytes[0x28] = uint8_t(name.size() < 16 ? name.size() : 16);
    std::memcpy(c.bytes.data() + 0x29, name.data(), c.bytes[0x28]);
    c.bytes[0] = checksum;
    for (unsigned i = 1; i < c.bytes.size(); ++i) c.bytes[0] ^= c.bytes[i];
    return c;
}
// Byte 3 bits 0-2 give the RAM size as 0x2000 << n KiB (inferred from ECust's getter).
// Bytes 0x28 to 0x37 hold the serial number: a length (15 at most) and the text XORed with "PSIONPSIONPSION".
// Bytes 0x3a and 0x3b, low nibble: the locale, 0 UK, 2 US.
// ASSUMPTION "Revo EEPROM checksum byte": byte 0x7f has no other use and takes up the XOR.
inline RevoEepromContents make(uint32_t ramBytes, const std::string& serial, uint8_t locale) {
    RevoEepromContents c;
    unsigned n = 0;
    while (n < 7 && (0x2000u << n) * 1024u < ramBytes) ++n;
    c.bytes[3] = uint8_t(n);
    static constexpr char key[] = "PSIONPSIONPSION";
    const size_t len = serial.size() < 15 ? serial.size() : 15;
    c.bytes[0x28] = uint8_t(len);
    for (size_t i = 0; i < len; ++i) c.bytes[0x29 + i] = uint8_t(serial[i] ^ key[i]);
    // EKern's battery settings (0x50005338): words 7, 8, 9, 0x11 and the high byte of 0x13, each 0xff (or
    // 0xffff) for EKern's own default. Zero would leave its charge range empty and divide by zero (a
    // USER-EXEC 3 fault and a restart). Frond gives EKern's defaults; word 8's low byte stays 0xff.
    auto word = [&](unsigned w, uint16_t v) {
        c.bytes[2 * w] = uint8_t(v);
        c.bytes[2 * w + 1] = uint8_t(v >> 8);
    };
    word(7, 0x01f4);
    word(8, 0x4eff);
    word(9, 0x6459);
    word(0x11, 0x026c);
    c.bytes[0x27] = 0x1e;
    c.bytes[0x3a] = uint8_t(0xf0 | (locale & 0xf));
    c.bytes[0x3b] = uint8_t(0xf0 | (locale & 0xf));
    uint8_t x = 0;
    for (size_t i = 0; i < 127; ++i) x ^= c.bytes[i];
    c.bytes[0x7f] = uint8_t(x ^ checksum);
    return c;
}
// The locale nibble (bytes 0x3a and 0x3b) and a change to it that keeps the checksum.
inline uint8_t locale(const RevoEepromContents& c) { return c.bytes[0x3a] & 0xf; }
inline void setLocale(RevoEepromContents& c, uint8_t locale) {
    for (size_t at : {size_t(0x3a), size_t(0x3b)}) {
        const uint8_t was = c.bytes[at];
        c.bytes[at] = uint8_t((was & 0xf0) | (locale & 0xf));
        c.bytes[0x7f] ^= uint8_t(was ^ c.bytes[at]);
    }
}
inline bool valid(const RevoEepromContents& c) {
    uint8_t x = 0;
    for (uint8_t b : c.bytes) x ^= b;
    return x == checksum;
}
}

// The chip on the board: Microwire64x16 with the contents loaded.
class RevoEeprom {
   public:
    void load(const RevoEepromContents& c) {
        Microwire64x16::State s = chip.Save();
        for (unsigned w = 0; w < 64; ++w) s.words[w] = uint16_t(c.bytes[2 * w] | c.bytes[2 * w + 1] << 8);
        chip.Load(s);
    }
    RevoEepromContents contents() const {
        RevoEepromContents c;
        const auto& s = chip.Save();
        for (unsigned w = 0; w < 64; ++w) {
            c.bytes[2 * w] = uint8_t(s.words[w]);
            c.bytes[2 * w + 1] = uint8_t(s.words[w] >> 8);
        }
        return c;
    }
    // The pins as ECust drives them; data in only counts while PE2 is an output.
    void pins(bool cs, bool clock, bool dataDriven, bool data) { chip.Pins(cs, clock, dataDriven, data); }
    // PE3: the chip's output, high while it doesn't drive it (ASSUMPTION "Revo EEPROM DO pull-up").
    bool dataOut() const {
        const auto o = chip.DataOut();
        return o.driven ? o.high : true;
    }
    void advance(uint64_t ns) { chip.Advance(ns); }
    void resetPins() { chip.ResetPins(); }
    // The whole chip, words and serial state, for a saved machine; restore refuses a state the chip can't be in.
    const Microwire64x16::State& saved() const { return chip.Save(); }
    bool restore(const Microwire64x16::State& s) { return chip.Load(s); }
    template <class A> static void state(A& a, Microwire64x16::State& s) { microwireState<Microwire64x16>(a, s); }

    template <class Chip, class A> static void microwireState(A& a, typename Chip::State& s) {
        a.DoBuffer16(s.words.data(), s.words.size());
        uint32_t* fields[] = {&s.selected, &s.clock, &s.enabled, &s.phase, &s.commandBits, &s.commandValue,
                              &s.address, &s.readBit, &s.dataBits, &s.data, &s.queued, &s.polling,
                              &s.pending, &s.pendingAddress, &s.pendingValue};
        for (auto* f : fields) a.Do32(*f);
        a.Do64(s.remainingNs);
        a.Require(Chip::Valid(s), "eeprom");
    }

   private:
    Microwire64x16 chip;
};

// PE3 takes the EEPROM's output; called after the chip's pins or time change.
inline void revoEepromSample(Windermere& soc, const RevoEeprom& eeprom) {
    uint8_t& e = soc.gpio.input[WinGpio::e];
    e = uint8_t((e & ~8u) | (eeprom.dataOut() ? 8u : 0u));
}

// The board's wiring after a GPIO change: PB0 (CS), PB1 (clock), PE2 (data in), PE3 (data out).
inline void revoEepromPins(Windermere& soc, RevoEeprom& eeprom) {
    const WinGpio& g = soc.gpio;
    eeprom.pins(g.pin(WinGpio::b, 0), g.pin(WinGpio::b, 1), g.output(WinGpio::e, 2), g.pin(WinGpio::e, 2));
    revoEepromSample(soc, eeprom);
}

#endif
