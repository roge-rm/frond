#ifndef FROND_P900_BASEBAND_H
#define FROND_P900_BASEBAND_H

#include <array>
#include <cstdint>

#include "BatteryPower.h"

class P900Baseband {
   public:
    struct Reply {
        std::array<uint8_t, 61> data{};
        unsigned size = 0;
    };
    enum class Protocol { p900, p800R1c02, p910R5b01 };
    Reply oseByte(uint8_t value, uint64_t clocks, Protocol protocol = Protocol::p900);
    Reply advance(uint64_t clocks);
    void setBluetoothAddress(const std::array<uint8_t, 6>& address) { bluetoothAddress = address; }
    void setOfflineSim(bool present) { offlineSim = present; }
    bool offlineSimPresent() const { return offlineSim; }
    void setBattery(const BatteryPower& setting) { battery = setting; }
    const BatteryPower& batterySetting() const { return battery; }
    uint32_t clocksToEvent(uint64_t clocks) const;
    template <typename A> void archivePhoneMode(A& a) { a.DoBool(phoneOn); }
    template <typename A> void archive(A& a, uint64_t clocks) {
        // The upper byte was zero in earlier states and now holds the first argument.
        uint32_t frameProgress = frameBytes | (uint32_t(firstArgument) << 24);
        a.DoBuffer(frame.data(), frame.size()).Do32(frameProgress).Do64(startAt)
            .DoBool(sawPrefix).DoBool(linked);
        frameBytes = frameProgress & 0x00ffffff;
        firstArgument = frameProgress >> 24;
        a.Require(frameBytes > frame.size() || firstArgument == 0, "OSE first argument");
        a.Require(frameBytes < 4 || frameBytes < 4u + frame[1] + (unsigned(frame[2]) << 8),
                  "OSE frame position");
        a.Require(!startAt || (linked && startAt > clocks && startAt - clocks <= 1'560'000),
                  "OSE deadline");
    }

   private:
    Reply receiveFrameByte(uint8_t value, Protocol protocol);
    BatteryPower battery{BatteryPower::Mode::level, 75, false};
    std::array<uint8_t, 6> frame{};
    unsigned frameBytes = 0;
    uint8_t firstArgument = 0;
    std::array<uint8_t, 6> bluetoothAddress{};
    uint64_t startAt = 0;
    bool sawPrefix = false;
    bool linked = false;
    bool offlineSim = false;
    bool phoneOn = false;
};

#endif
