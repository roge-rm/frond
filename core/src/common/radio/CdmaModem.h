#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "MessagingCalls.h"
#include "MessagingCentre.h"

namespace frondModem { class PppServer; }
namespace frondNet { class IpNetwork; }

namespace frondRadio {

class CdmaModem {
public:
    enum class Protocol { treo650, treo300, treo700p, centro };
    explicit CdmaModem(std::unique_ptr<frondNet::IpNetwork> network,
                       Protocol protocol = Protocol::treo650);
    ~CdmaModem();

    // File-backed machines attach their NAND after the modem is created.
    void SetCentroVariant(std::function<bool()> isVerizon) { verizonCentro = std::move(isVerizon); }
    void SetPower(bool enabled, uint64_t now);
    bool Powered() const { return powered; }
    bool Online() const { return powered && online; }
    uint32_t Signal() const { return signal; }
    void SetSignal(uint32_t value);
    template<typename Helper>
    bool SettingsState(Helper& helper, bool present) {
        if (present) helper.Do32(signal);
        else signal = 24;
        return signal <= 31;
    }
    void Receive(uint8_t byte, uint64_t now);
    void Service(uint64_t now);
    uint64_t NextCallEvent() const {
        if (!treo300CallAt || !treo300ConnectAt) return treo300CallAt | treo300ConnectAt;
        return std::min(treo300CallAt, treo300ConnectAt);
    }
    int Read();
    size_t BytesPending() const { return IoPaused() ? 0 : out.size(); }
    size_t DataBytesPending() const { return IoPaused() ? 0 : dataOut.size(); }
    void ReceiveData(uint8_t byte, uint64_t now);
    int ReadData();
    bool DataConnected() const { return dataActive; }
    // PPP has reached IPCP, so the guest has an address on the network.
    bool PacketDataUp() const;
    // Sends the Treo 300's unsolicited 1x status, as the network does on registration.
    void Treo300ReportOneX();
    // The local test line echoes the caller’s voice in 20 ms blocks.
    bool VoiceActive() const {
        return powered && (testCallActive || (protocol == Protocol::treo300 && treo300CallResult == 1 && !treo300CallAt));
    }
    template <typename Helper>
    bool UsbCallState(Helper& helper, bool present) {
        if (present) helper.DoBool(testCallActive);
        else testCallActive = false;
        return !testCallActive || Online();
    }
    void SendVoice(int16_t sample);
    int16_t ReceiveVoice();
    static constexpr uint32_t voiceRate = MessagingCentre::Calls::voiceRate;
    void SetTrace(bool enabled) { trace = enabled; }
    void RestoreLinks();
    void BeforeReset();
    void BeginIoCheckpoint() { ++ioCheckpoints; }
    void EndIoCheckpoint() { --ioCheckpoints; }
    bool IoPaused() const { return ioCheckpoints != 0; }

    template <typename Helper>
    bool State(Helper& helper) {
        helper.DoBool(powered).DoBool(online).DoBool(dataActive)
            .DoBool(escaped).DoBool(dropping).DoString(line, maxLine);
        if ((dataActive && (!powered || !online || !ppp)) || !BufferState(helper, frame, MaxFrame()))
            return false;
        return QueueState(helper, out) && QueueState(helper, dataOut);
    }

    template <typename Helper>
    bool Treo300State(Helper& helper) {
        helper.Do8(treo300EventSequence).DoBool(treo300Provisioning).Do8(treo300Nam);
        return treo300EventSequence != 255 && treo300Nam <= 1;
    }

    template <typename Helper>
    bool Treo300ProfileState(Helper& helper, bool present) {
        if (present) helper.Do8(treo300ProfileQueries);
        else treo300ProfileQueries = treo300EventSequence ? 2 : 0;
        return treo300ProfileQueries <= 2;
    }

    template <typename Helper>
    bool Treo300CallState(Helper& helper) {
        helper.Do8(treo300CallResult).Do64(treo300CallAt);
        return treo300CallResult <= 2 && (!treo300CallAt || treo300CallResult);
    }

    // The 1x profile store and a #777 call being set up.
    template <typename Helper>
    bool Treo300DataState(Helper& helper, bool present) {
        if (!present) {
            Treo300FactoryProfiles();
            treo300ConnectAt = 0;
            return true;
        }
        helper.Do64(treo300ConnectAt).Do8(treo300ActiveProfile);
        for (size_t i = 0; i < treo300ProfileCount; ++i) {
            helper.DoBool(treo300ProfileValid[i]).DoBool(treo300ProfileLocked[i]);
            helper.DoBuffer(treo300Profiles[i].data(), treo300ProfileSize);
        }
        return treo300ActiveProfile < treo300ProfileCount && (!treo300ConnectAt || (online && !dataActive));
    }

private:
    template <typename Helper>
    static bool QueueState(Helper& helper, std::deque<uint8_t>& out) {
        std::vector<uint8_t> queued(out.begin(), out.end());
        if (!BufferState(helper, queued, maxOutput)) return false;
        out.assign(queued.begin(), queued.end());
        return true;
    }

    template <typename Helper>
    static bool BufferState(Helper& helper, std::vector<uint8_t>& bytes, uint32_t limit) {
        uint32_t size = bytes.size();
        helper.Do32(size);
        if (size > limit) return false;
        bytes.resize(size);
        if (size) helper.DoBuffer(bytes.data(), size);
        return true;
    }

    void Command(const uint8_t* bytes, size_t size);
    void Treo300CallEvent(uint8_t command, uint8_t reason);
    void Treo300Event(uint16_t group, uint8_t command, const uint8_t* data, size_t size);
    void Treo300Command(const uint8_t* bytes, size_t size, uint64_t now);
    void Treo300ProfileCommand(const uint8_t* bytes, size_t size);
    void Treo300ProfileReply(uint8_t token, uint8_t sequence, uint8_t command, uint8_t status, uint8_t index);
    void Treo300FactoryProfiles();
    void SendFrame(const uint8_t* header, size_t headerSize, const uint8_t* bytes, size_t size);
    void Treo300Send(uint8_t token, uint8_t sequence, uint16_t group, uint8_t command,
                     const uint8_t* data, size_t size);
    void AtByte(uint8_t byte, uint64_t now);
    static std::optional<std::string> DialString(const std::string& line);
    void ConnectData(uint64_t now);
    void Text(std::string_view text);
    void DataStatus(uint8_t state);
    void ServiceStatus(uint8_t kind);
    uint8_t SignalMagnitude() const;
    void ReportSignal();
    void DisconnectData();
    void Send(std::initializer_list<uint8_t> bytes);
    void Send(const uint8_t* bytes, size_t size);

    // The 700p sends a 273-byte voice request before framing.
    size_t MaxFrame() const { return protocol == Protocol::treo650 ? 192 : 1024; }
    static constexpr size_t maxLine = 256, maxOutput = 32768;
    const Protocol protocol;
    std::function<bool()> verizonCentro;
    std::unique_ptr<frondNet::IpNetwork> network;
    std::unique_ptr<frondModem::PppServer> ppp;
    std::vector<uint8_t> frame;
    std::string line;
    std::deque<uint8_t> out, dataOut;
    bool testCallActive = false;
    bool powered = false, online = false, trace = false, escaped = false, dropping = false;
    bool dataActive = false;
    uint32_t signal = 24;
    uint8_t treo300EventSequence = 0, treo300Nam = 0, treo300CallResult = 0;
    uint64_t treo300CallAt = 0, treo300ConnectAt = 0;
    // A 1x packet call takes about this long (ns) from origination to the traffic channel.
    static constexpr uint64_t treo300CallSetup = 1'500'000'000;
    uint8_t treo300ProfileQueries = 0;
    bool treo300Provisioning = false;
    // Treo 300 1x data profiles as the radio stores them: name, NAI, passwords, addresses and
    // dial string in the layout of a profile read reply after its status and index bytes.
    static constexpr size_t treo300ProfileCount = 11, treo300ProfileSize = 202;
    std::array<std::array<uint8_t, treo300ProfileSize>, treo300ProfileCount> treo300Profiles{};
    std::array<bool, treo300ProfileCount> treo300ProfileValid{};
    std::array<bool, treo300ProfileCount> treo300ProfileLocked{};
    uint8_t treo300ActiveProfile = 1;
    uint64_t nextNetworkPoll = 0;
    unsigned ioCheckpoints = 0;
    MessagingCentre::Calls calls;
};

}
