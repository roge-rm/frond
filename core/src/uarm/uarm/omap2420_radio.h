#ifndef FROND_OMAP2420_RADIO_H
#define FROND_OMAP2420_RADIO_H

#include <array>
#include <cstdint>
#include <cstdlib>

#include "GpsPosition.h"

class NokiaN800Tea5761 {
public:
    static constexpr unsigned address = 0x10;

    void setPower(bool enabled) {
        if (!enabled && enabled != available) {
            interrupts = frequency = control = test = 0;
            position = 0;
        }
        available = enabled;
    }
    bool present() const { return available; }
    void setStation(unsigned frequencyHz, bool source) { stationHz = source ? frequencyHz : 0; }
    bool audioEnabled() const { return tuned() && !(control & 0x80); }
    bool mono() const { return control & 8; }
    void start() { position = 0; }
    void send(uint8_t value) {
        switch (position++) {
            case 0: interrupts = value; break;
            case 1: frequency = setHigh(frequency, value); break;
            case 2: frequency = setLow(frequency, value); break;
            case 3: control = setHigh(control, value); break;
            case 4: control = setLow(control, value); break;
            case 5: test = setHigh(test, value); break;
            case 6: test = setLow(test, value); break;
        }
    }
    uint8_t receive() {
        if (position >= 16) return 0;
        const bool powered = (control & 0x4000) != 0;
        const auto pll = uint16_t(frequency & 0x3fff);
        const uint16_t quality = powered ? 8 | (tuned() ? 0x00f0 | (mono() ? 0 : 4) : 0) : 0;
        const std::array<uint16_t, 8> registers{
            uint16_t(interrupts | (powered ? 0x0200 : 0)), frequency, control,
            uint16_t(powered ? pll : 0), quality, test, 0x002b, 0x5761
        };
        const unsigned byte = position++;
        return registers[byte / 2] >> (byte & 1 ? 0 : 8);
    }

private:
    friend struct Omap2420SnapshotCodec;
    bool tuned() const {
        if (!(available && stationHz && (control & 0x4000))) return false;
        const int tunedHz = (frequency & 0x3fff) * 8192 + (control & 0x10 ? -225000 : 225000);
        return std::abs(tunedHz - int(stationHz)) < 8192;
    }
    static uint16_t setHigh(uint16_t word, uint8_t byte) { return (word & 0xff) | (uint16_t(byte) << 8); }
    static uint16_t setLow(uint16_t word, uint8_t byte) { return (word & 0xff00) | byte; }

    uint16_t interrupts = 0, frequency = 0, control = 0, test = 0;
    unsigned position = 0, stationHz = 0;
    bool available = false;
};

class NokiaN810SerialGps {
public:
    bool setPosition(const std::string& coordinates) {
        auto position = frondGps::ParsePosition(coordinates);
        if (!position) return false;
        fix = position;
        active = true;
        host = false;
        return true;
    }
    void useHost() {
        fix.reset();
        active = host = true;
    }
    bool setHostFix(const std::string& coordinates) {
        if (!active || !host) return false;
        if (coordinates.empty()) {
            fix.reset();
            return true;
        }
        auto position = frondGps::ParsePosition(coordinates);
        if (!position) return false;
        fix = position;
        return true;
    }
    void disable() {
        active = host = false;
        nextSecond = 0;
        position = 0;
        bytes.clear();
        fix.reset();
    }
    bool enabled() const { return active; }
    void tick(uint64_t seconds) {
        if (!active || seconds < nextSecond || pending()) return;
        bytes = frondGps::Sentences(fix, seconds);
        nextSecond = seconds + 1;
        position = 0;
    }
    bool pending() const { return position < bytes.size(); }
    uint_fast16_t read() {
        if (!pending()) return 0x100;
        return uint8_t(bytes[position++]);
    }

private:
    friend struct Omap2420SnapshotCodec;
    std::optional<frondGps::Coordinates> fix;
    std::string bytes;
    size_t position = 0;
    uint64_t nextSecond = 0;
    bool active = false, host = false;
};

#endif
