#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "BatteryPower.h"

// The Treos' DS2761 battery monitor, a 1-Wire chip in the pack, or the Centro's DS2784. Bytes go through Transfer, a
// bit at a time on a GPIO through Ds2761Wire.
class Ds2761 {
public:
    enum class Phase : uint8_t {
        romCommand, readRom, matchRom, function, readAddress, writeAddress, read, write, idle, challenge, answer
    };

    enum class Model : uint8_t { ds2761, ds2784 };

    explicit Ds2761(unsigned capacityMah, Model model = Model::ds2761);
    void SetBattery(const BatteryPower& battery);
    void SetCurrent(const BatteryPower& battery, bool chargerEnabled);

    void BusReset() { phase = Phase::romCommand; }
    // One byte each way. The reply is 0xff while the chip only listens.
    uint8_t Transfer(uint8_t input);
    // The next byte comes from the chip, whatever the host sends.
    bool Replying() const { return phase == Phase::readRom || phase == Phase::read || phase == Phase::answer; }

    bool StateValid() const {
        return phase <= Phase::answer && index <= memory.size() && (phase != Phase::matchRom || index < id.size()) &&
               (phase != Phase::challenge || index < challenge.size());
    }

    // In the saved state of the board.
    std::array<uint8_t, 256> memory{};
    uint32_t index = 0;
    Phase phase = Phase::romCommand;
    std::array<uint8_t, 8> challenge{};  // the DS2784's, for its next answer

private:
    bool Writable(uint32_t address) const;

    unsigned capacity;
    Model model;
    std::array<uint8_t, 8> id{0x30, 1};
};

// The chip's end of a bit-banged 1-Wire line. Times are guest nanoseconds.
class Ds2761Wire {
public:
    // The host pulls the line low or lets it go.
    void SetHost(Ds2761& chip, bool low, uint64_t now);
    bool Level(uint64_t now) const { return !hostLow && (now < chipLowFrom || now >= chipLowUntil); }

    template <typename T>
    void State(T& helper) {
        helper.Do64(lowSince).Do64(chipLowFrom).Do64(chipLowUntil)
            .Do(typename T::Pack8() << input << output << bits).DoBool(hostLow).DoBool(replying);
    }
    bool StateValid() const { return bits < 8; }

private:
    uint64_t lowSince = 0, chipLowFrom = 0, chipLowUntil = 0;
    uint8_t input = 0, output = 0xff, bits = 0;
    bool hostLow = false;
    bool replying = false;  // the byte under way comes from the chip
};
