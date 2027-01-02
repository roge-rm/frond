#ifndef FROND_NOKIA_ISI_H
#define FROND_NOKIA_ISI_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "BatteryPower.h"
#include "nokia_tone.h"
#include "net/IpNetwork.h"
#include "../../common/radio/PacketCall.h"
#include "../../common/radio/PhoneLine.h"

namespace frondRadio { class MmsService; }

// The phone side of Nokia's ISI messages. It takes a request and sends the answers and indications a phone
// would, whatever link carries them.
class NokiaIsi {
   public:
    using Send = void (*)(void* context, std::vector<uint8_t> message, uint64_t now);

    // Where a message keeps its fields. The length is low byte first and counts from toObject.
    static constexpr size_t media = 0, toDevice = 1, fromDevice = 2, resource = 3, length = 4, toObject = 6,
                            fromObject = 7, transaction = 8, messageId = 9, header = 10;

    // Times are in clocks of the given rate.
    explicit NokiaIsi(uint64_t clockHz);
    void setSender(Send callback, void* context);
    // The phone's own clock, in seconds since the start of 2000. Without one it says its time isn't set.
    void setClock(uint32_t seconds, uint64_t now) { clockSet = seconds - now / clockHz; }
    std::optional<uint32_t> clockAt(uint64_t now) const {
        return clockSet ? std::optional<uint32_t>(*clockSet + now / clockHz) : std::nullopt;
    }
    // Moves a set clock on. A running S60 hears of it and takes the new time.
    void forwardClock(uint64_t seconds, uint64_t now);

    // With the VirtualSim or with no SIM. Set it before the computer starts.
    void setSim(bool inserted) { sim = inserted; }
    static constexpr std::array<uint8_t, 6> defaultBluetoothAddress{0x30, 0x09, 0, 0, 0, 0x02};
    void setBluetoothAddress(const std::array<uint8_t, 6>& address) { bluetoothAddress = address; }
    void setWlanAddress(const std::array<uint8_t, 6>& address) { wlanAddress = address; }

    void receive(const uint8_t* message, size_t size, uint64_t now);
    frondRadio::PhoneLine& phoneLine() { return line; }
    const frondRadio::PhoneLine& phoneLine() const { return line; }
    uint64_t radioDeadline() const;
    void pollRadio(uint64_t now, bool canSendData = true);
    void enablePacketData() { packetDataEnabled = true; }
    // The E90's S60 reads the clock reply's kind of time, and its battery changes go to every object that has
    // asked about the battery.
    void setSeries60() { series60 = true; }
    bool hasPacketPipe() const { return dataPipe.has_value(); }
    bool hasCircuitPipe() const { return circuitStage != CircuitStage::closed; }
    void setMms(std::shared_ptr<frondRadio::MmsService> service, std::string number);
    // The power key is on the phone's side. The computer hears of it by a message.
    void powerKey(bool down, uint64_t now);
    void setBattery(const BatteryPower& value, uint64_t now, bool refresh = false);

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
        line.HangUp();
        line.RestartSms();
        nextRadioPoll = nextSmsOffer = 0;
        smsObject.reset();
        disconnectedCall = false;
        resetData();
        resetCircuit();
        names.clear();
    }
    // Whether the phone is on. Saved apart from the rest, as older saves don't have it.
    bool isPowered() const { return powered; }
    void setPowered(bool on) { powered = on; }
    // What the phone remembers, for StateWriter and StateReader.
    template <class A> void archive(A& a);
    template <class A> void archiveRadio(A& a, uint64_t now) {
        bool subscribed = smsObject.has_value();
        uint8_t subscriber = smsObject.value_or(0);
        bool call = disconnectedCall || line.State() != frondRadio::PhoneLine::Call::Idle;
        a.DoBool(subscribed).Do8(subscriber).Do8(smsReference).Do8(callObject).DoBool(call).Do64(nextSmsOffer);
        a.Require(nextSmsOffer <= now + 5 * clockHz, "Nokia message retry");
        a.Require(line.State(a), "Nokia phone line");
        if constexpr (A::loading) {
            smsObject = subscribed ? std::optional<uint8_t>{subscriber} : std::nullopt;
            disconnectedCall = call;
        }
    }
    template <class A> void archivePacket(A& a) {
        auto pipe = dataPipe.value_or(DataPipe{});
        bool disconnected = disconnectPacket || internet != nullptr;
        a.Do8(pipe.object).Do8(pipe.manager).Do8(pipe.peerType).DoBool(pipe.enabled)
            .DoBool(contextCreated).DoBool(contextBound).DoBool(contextConfigured).Do8(packetObject)
            .DoVector(packetApn, 255).DoBool(disconnected);
        if constexpr (A::loading) {
            dataPipe = pipe;
            disconnectPacket = disconnected;
            internet.reset();
        }
    }
    template <class A> void archiveCircuit(A& a) {
        uint8_t stage = static_cast<uint8_t>(circuitStage);
        bool disconnected = disconnectCircuit || circuitCall.IsOpen();
        a.Do8(stage).Do8(circuitObject).DoString(circuitCommand, circuitCommandLimit).DoBool(disconnected);
        a.Require(stage >= uint8_t(CircuitStage::connecting) && stage <= uint8_t(CircuitStage::ready) &&
                      circuitObject != 0 && (!disconnected || stage == uint8_t(CircuitStage::ready)),
                  "Nokia circuit data pipe");
        if constexpr (A::loading) {
            circuitStage = static_cast<CircuitStage>(stage);
            circuitCall.Close();
            disconnectCircuit = disconnected;
        }
    }
    // Saved apart from the rest too.
    template <class A> void archiveTone(A& a) {
        bool owned = toneOwner.has_value();
        uint8_t object = toneOwner.value_or(0);
        a.DoBool(owned).Do8(object);
        if (owned) toneOwner = object;
        else toneOwner.reset();
        player.archive(a);
    }

    // All of the above and the rest of the phone side, for the E90. An open data call ends on load.
    template <class A> void archiveE90(A& a, uint64_t now) {
        archive(a);
        archiveTone(a);
        archiveRadio(a, now);
        a.DoEnum(battery.mode, 3).Do32(battery.percent).DoBool(battery.charging).DoBool(powered).Do8(attachMode)
            .Do64(nextRadioPoll);
        a.Require(battery.percent <= 100 && attachMode <= 1 && nextRadioPoll <= now + clockHz, "phone state");
        for (unsigned first = 0; first < 256; first += 64) {
            uint64_t bits = 0;
            for (const uint8_t object : energyObjects)
                if (object / 64 == first / 64) bits |= uint64_t(1) << (object % 64);
            a.Do64(bits);
            if constexpr (A::loading)
                for (unsigned bit = 0; bit < 64; ++bit) {
                    if (bits >> bit & 1) energyObjects.insert(uint8_t(first + bit));
                    else energyObjects.erase(uint8_t(first + bit));
                }
        }
        uint32_t count = uint32_t(names.size());
        a.Do32(count).Require(count <= maxNames, "phone names");
        if (!a.ok()) return;
        decltype(names) kept;
        auto entry = names.begin();
        for (uint32_t i = 0; i < count && a.ok(); ++i) {
            uint32_t name = 0;
            std::array<uint8_t, 4> target{};
            if (!A::loading) {
                name = entry->first;
                target = (entry++)->second;
            }
            a.Do32(name).DoBuffer(target.data(), target.size());
            kept[name] = target;
        }
        if (A::loading) names = std::move(kept);
        bool packet = hasPacketPipe(), circuit = hasCircuitPipe();
        a.DoBool(packet).DoBool(circuit).Do64(nextPacket).Do64(circuitDropAt);
        a.Require(nextPacket <= now + clockHz && circuitDropAt <= now + clockHz, "phone data pipe");
        if (packet) archivePacket(a);
        if (circuit) archiveCircuit(a);
        a.Require(!circuitDropAt || disconnectCircuit, "phone data pipe");
    }

   private:
    struct Request;
    void reply(const Request& request, uint8_t id, std::vector<uint8_t> data);
    void state(const Request& request);
    void call(const Request& request);
    void sms(const Request& request);
    void receiveSms(uint64_t now);
    void packet(const Request& request);
    void pipe(const Request& request);
    void nameService(const Request& request);
    void sendPacket(uint8_t service, uint8_t object, uint8_t id, std::vector<uint8_t> body, uint64_t now);
    void resetData();
    void resetCircuit();
    void circuitPipe(const Request& request);
    void circuitCommandByte(uint8_t byte, uint64_t now);
    void pollCircuit(uint64_t now, bool canSendData);
    void circuitText(std::string_view text, uint64_t now);
    void circuitSignals(bool carrier, uint64_t now);
    void circuitReady(uint64_t now);
    void pollData(uint64_t now, bool canSendData);
    void callStatus(uint8_t status, uint64_t now, std::string_view caller = {});
    uint64_t radioTime(uint64_t now) const;
    std::vector<uint8_t> timeData(uint64_t now) const;
    void clock(const Request& request);
    void memory(const Request& request);
    void security(const Request& request);
    void card(const Request& request);
    void registration(const Request& request);
    std::vector<uint8_t> registered() const;
    void audio(const Request& request);
    void sound(const Request& request);
    BatteryPower battery;
    bool series60 = false;
    std::set<uint8_t> energyObjects;
    void energy(const Request& request);
    void information(const Request& request);

    uint64_t clockHz;
    Send send = nullptr;
    void* sendContext = nullptr;
    std::optional<uint32_t> clockSet;
    std::array<uint8_t, 6> bluetoothAddress{};
    std::optional<std::array<uint8_t, 6>> wlanAddress;
    // The records the computer keeps in the phone's permanent memory, by group and number.
    std::map<uint16_t, std::vector<uint8_t>> records;
    std::map<uint8_t, uint8_t> settings;
    NokiaTone player;
    frondRadio::PhoneLine line;
    uint64_t nextRadioPoll = 0;
    uint8_t callObject = 0x4b;
    std::optional<uint8_t> smsObject;
    uint64_t nextSmsOffer = 0;
    uint8_t smsReference = 0;
    bool disconnectedCall = false;
    struct DataPipe {
        uint8_t object, manager, peerType;
        bool enabled = false;
    };
    std::optional<DataPipe> dataPipe;
    static constexpr size_t maxNames = 64;
    std::map<uint32_t, std::array<uint8_t, 4>> names;
    bool packetDataEnabled = false;
    bool contextCreated = false, contextBound = false, contextConfigured = false;
    bool disconnectPacket = false;
    uint8_t packetObject = 0;
    std::vector<uint8_t> packetApn;
    uint8_t attachMode = 0;
    uint64_t nextPacket = 0;
    std::unique_ptr<frondNet::IpNetwork> internet;
    enum class CircuitStage : uint8_t { closed, connecting, enabling, ready };
    CircuitStage circuitStage = CircuitStage::closed;
    uint8_t circuitObject = 0;
    static constexpr size_t circuitCommandLimit = 180;
    std::string circuitCommand;
    frondRadio::PacketCall circuitCall;
    uint64_t nextCircuitFrame = 0, circuitDropAt = 0;
    bool disconnectCircuit = false;
    std::shared_ptr<frondRadio::MmsService> mms;
    std::string mmsNumber;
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
