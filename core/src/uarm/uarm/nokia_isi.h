#ifndef FROND_NOKIA_ISI_H
#define FROND_NOKIA_ISI_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <optional>
#include <vector>

#include "nokia_tone.h"

// The phone side of Nokia's ISI messages. It takes a request and sends the answers and indications a phone
// would, whatever link carries them. It has no radio.
class NokiaIsi {
   public:
    using Send = void (*)(void* context, std::vector<uint8_t> message, uint64_t now);

    // Where a message keeps its fields. The length is low byte first and counts from toObject.
    static constexpr size_t media = 0, toDevice = 1, fromDevice = 2, resource = 3, length = 4, toObject = 6,
                            fromObject = 7, transaction = 8, messageId = 9, header = 10;

    // Times are in clocks of the given rate.
    explicit NokiaIsi(uint64_t clockHz) : clockHz(clockHz) {}
    void setSender(Send callback, void* context);
    // The phone's own clock, in seconds since the start of 2000. Without one it says its time isn't set.
    void setClock(uint32_t seconds, uint64_t now) { clockSet = seconds - now / clockHz; }

    // With the VirtualSim or with no SIM. Set it before the computer starts.
    void setSim(bool inserted) { sim = inserted; }

    void receive(const uint8_t* message, size_t size, uint64_t now);
    // The power key is on the phone's side. The computer hears of it by a message.
    void powerKey(bool down, uint64_t now);

    // What the phone plays by itself, on the loudspeaker. toneEnded tells the computer it's over.
    NokiaTone& tone() { return player; }
    const NokiaTone& tone() const { return player; }
    void toneEnded(uint64_t now);

    // Clocks count from 0 again and the phone is on. The memory, the settings and the time stay.
    void restart(uint64_t now) {
        if (clockSet) *clockSet += uint32_t(now / clockHz);
        powered = true;
        player.stop();
        toneOwner.reset();
    }
    // Whether the phone is on. Saved apart from the rest, as older saves don't have it.
    bool isPowered() const { return powered; }
    void setPowered(bool on) { powered = on; }
    // What the phone remembers, for StateWriter and StateReader.
    template <class A> void archive(A& a);
    // Saved apart from the rest too.
    template <class A> void archiveTone(A& a) {
        bool owned = toneOwner.has_value();
        uint8_t object = toneOwner.value_or(0);
        a.DoBool(owned).Do8(object);
        if (owned) toneOwner = object;
        else toneOwner.reset();
        player.archive(a);
    }

   private:
    struct Request;
    void reply(const Request& request, uint8_t id, std::vector<uint8_t> data);
    void state(const Request& request);
    void clock(const Request& request);
    void memory(const Request& request);
    void security(const Request& request);
    void card(const Request& request);
    void registration(const Request& request);
    std::vector<uint8_t> registered() const;
    void audio(const Request& request);
    void sound(const Request& request);
    void energy(const Request& request);
    void information(const Request& request);

    uint64_t clockHz;
    Send send = nullptr;
    void* sendContext = nullptr;
    std::optional<uint32_t> clockSet;
    // The records the computer keeps in the phone's permanent memory, by group and number.
    std::map<uint16_t, std::vector<uint8_t>> records;
    std::map<uint8_t, uint8_t> settings;
    NokiaTone player;
    // The object that asked for the tone playing.
    std::optional<uint8_t> toneOwner;
    bool sim = false;
    // Off, the computer still runs and the cover stays dark.
    bool powered = true;
};

template <class A> void NokiaIsi::archive(A& a) {
    bool set = clockSet.has_value();
    uint32_t time = clockSet.value_or(0), count = uint32_t(records.size()), pairs = uint32_t(settings.size());
    a.DoBool(sim).DoBool(set).Do32(time).Do32(count).Require(count <= 0x10000, "phone memory");
    if (!a.ok()) return;
    if (set) clockSet = time;
    else clockSet.reset();
    decltype(records) keptRecords;
    auto record = records.begin();
    for (uint32_t i = 0; i < count && a.ok(); ++i) {
        uint16_t number = 0;
        std::vector<uint8_t> bytes;
        if (!A::loading) {
            number = record->first;
            bytes = (record++)->second;
        }
        a.Do16(number).DoVector(bytes, 256);
        keptRecords[number] = std::move(bytes);
    }
    a.Do32(pairs).Require(pairs <= 256, "phone settings");
    decltype(settings) keptSettings;
    auto pair = settings.begin();
    for (uint32_t i = 0; i < pairs && a.ok(); ++i) {
        uint8_t setting = 0, value = 0;
        if (!A::loading) {
            setting = pair->first;
            value = (pair++)->second;
        }
        a.Do8(setting).Do8(value);
        keptSettings[setting] = value;
    }
    records = std::move(keptRecords);
    settings = std::move(keptSettings);
}

#endif
