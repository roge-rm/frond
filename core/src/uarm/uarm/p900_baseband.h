#ifndef FROND_P900_BASEBAND_H
#define FROND_P900_BASEBAND_H

#include <array>
#include <cstdint>
#include <deque>
#include <set>
#include <vector>

#include "BatteryPower.h"
#include "p900_data.h"
#include "p900_phone.h"

class P900Baseband {
   public:
    struct Reply {
        std::array<uint8_t, 640> data{};
        unsigned size = 0;
    };
    enum class Protocol { p900, p800R1c02, p910R5b01 };
    Reply oseByte(uint8_t value, uint64_t clocks, Protocol protocol = Protocol::p900);
    Reply advance(uint64_t clocks);
    void setBluetoothAddress(const std::array<uint8_t, 6>& address) { bluetoothAddress = address; }
    // Queue a signal, unsolicited or the later answer to a request. The guest gets it the given delay after the clock.
    void indicate(uint16_t signal, const std::vector<uint8_t>& data, uint64_t clocks,
                  uint32_t delay = indicationClocks, uint8_t channel = 0x81, uint8_t service = 0);
    frondRadio::PhoneLine& phoneLine() { return phone.phoneLine(); }
    const frondRadio::PhoneLine& phoneLine() const { return phone.phoneLine(); }
    P900Data& dataPort() { return data; }
    void keepPhone(const P900Baseband& old, bool master) { phone.keepFrom(old.phone, master); }
    void setTrace(bool on) { trace = on; }
    void setOfflineSim(bool present) { offlineSim = present; }
    // The phone has halted for a restart. The owner resets the machine at once, so sessions don't keep this.
    // The P800 ends Power off and a restart with the same messages, and only a PC asks it to restart.
    bool restartAsked(bool pcCable) const {
        return halted && (!powerOff || (pcCable && pcMayRestart));
    }
    bool radioOn() const { return phoneOn; }
    unsigned signalStrength() const { return phone.signalStrength(); }
    void setSignal(unsigned value, uint64_t clocks);
    bool offlineSimPresent() const { return offlineSim; }
    void setBattery(const BatteryPower& setting) { battery = setting; }
    const BatteryPower& batterySetting() const { return battery; }
    uint32_t clocksToEvent(uint64_t clocks) const;
    template <typename A> void archivePhoneMode(A& a) { a.DoBool(phoneOn); }
    // The signals still waiting for the guest and the whole request being received.
    template <typename A> void archivePhone(A& a, uint64_t clocks) {
        phone.archive(a, clocks);
        a.DoVector(payload, 0xffff);
        uint32_t count = uint32_t(indications.size());
        a.Do32(count).Require(count <= maxIndications && (frameBytes <= 4 || payload.size() == frameBytes - 4),
                              "P-series phone state");
        if (!a.ok()) return;
        indications.resize(count);
        for (auto& entry : indications) {
            a.Do64(entry.at).DoVector(entry.packet, uint32_t(Reply{}.data.size()));
            a.Require(entry.packet.size() >= 7 && entry.at <= clocks + registrationClocks, "P-series phone signal");
            if (!a.ok()) return;
        }
        // Sessions from before the locks end here.
        if constexpr (A::loading) if (a.complete()) return tellPhoneBook(clocks);
        phone.archiveLocks(a);
        // Sessions from before the data port end here.
        if constexpr (A::loading) if (a.complete()) return tellPhoneBook(clocks);
        phone.archiveContext(a);
        data.archive(a, clocks);
        // A saved session doesn't keep the connection.
        if constexpr (A::loading) {
            endContext();
            tellCalls(clocks);
        }
        // Sessions from before the signal level end here.
        if constexpr (A::loading) if (a.complete()) return tellPhoneBook(clocks);
        phone.archiveSettings(a);
    }
    // Sessions from before the phone services register again when their phone was on.
    void restorePhone(uint64_t clocks) {
        if (phoneOn && offlineSim && phone.cardReady()) announceNetwork(true, clocks);
        // The part of a request already received wasn't saved, only its signal and first argument.
        if (frameBytes > 4) {
            payload.assign(frameBytes - 4, 0);
            for (unsigned i = 0; i < 2 && i < payload.size(); ++i) payload[i] = frame[4 + i];
            if (payload.size() > 2) payload[2] = firstArgument;
        }
        tellPhoneBook(clocks);
    }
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
    static constexpr uint32_t registrationClocks = 312'000'000; // 2 s at 156 MHz.
    static constexpr unsigned maxIndications = 64;
    static constexpr uint32_t indicationClocks = 312'000; // 2 ms between unsolicited signals.
    struct Indication {
        uint64_t at = 0;
        std::vector<uint8_t> packet;
    };
    static constexpr uint32_t lineClocks = uint32_t(frondRadio::PhoneLine::pollInterval / 1000 * 156);
    bool lineReady() const { return phoneOn && offlineSim && phone.cardReady() && phone.lineReady(); }
    void pollLine(uint64_t clocks);
    void tellCalls(uint64_t clocks);
    bool pending(uint16_t signal) const;
    void cancel(uint16_t signal);
    void endContext();
    // The phone in an older session still waits for the card's phone book.
    void tellPhoneBook(uint64_t clocks) {
        if (offlineSim && phone.cardReady()) indicate(0xc3de, phone.phoneBookState(), clocks);
    }
    void announceNetwork(bool registered, uint64_t clocks);
    void reportUnsupported(uint8_t service, uint16_t signal, uint8_t item);
    Reply receiveFrameByte(uint8_t value, uint64_t clocks, Protocol protocol);
    Reply request(uint8_t value, uint64_t clocks, Protocol protocol);
    P900Phone phone;
    P900Data data;
    std::set<uint32_t> reported;
    std::vector<uint8_t> payload;
    std::deque<Indication> indications; // In the order they are due.
    std::vector<uint8_t> traceFrame;
    bool trace = false;
    BatteryPower battery{BatteryPower::Mode::level, 75, false};
    std::array<uint8_t, 6> frame{};
    unsigned frameBytes = 0;
    uint8_t firstArgument = 0;
    std::array<uint8_t, 6> bluetoothAddress{};
    uint64_t startAt = 0;
    uint64_t nextLinePoll = 0;
    bool sawPrefix = false;
    bool linked = false;
    bool offlineSim = false;
    bool phoneOn = false;
    bool halted = false;
    bool powerOff = false;
    bool pcMayRestart = false;
};

#endif
