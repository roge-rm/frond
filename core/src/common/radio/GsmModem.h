#pragma once

#include <array>
#include <deque>
#include <memory>
#include <string>
#include <string_view>

#include "CaifFrame.h"
#include "CellularLink.h"
#include "Cmux.h"
#include "MessagingRouter.h"

namespace frondModem { class PppServer; }
namespace frondNet { class IpNetwork; }

namespace frondRadio {

// A local baseband. UART and radio time are provided by the board.
class GsmModem {
public:
    enum class Protocol { broadcom, deviceEmulator, netPad, wavecom, tiPmux, treo680 };
    explicit GsmModem(std::unique_ptr<frondNet::IpNetwork> network,
                      std::unique_ptr<CellularLink> link = {},
                      Protocol protocol = Protocol::broadcom);
    ~GsmModem();

    void SetPower(bool enabled, uint64_t now);
    bool Powered() const { return powered; }
    bool RadioEnabled() const { return powered && functionality == 1; }
    bool SimInserted() const { return simInserted; }
    bool SetSim(bool inserted) {
        if (powered) return false;
        simInserted = inserted;
        return true;
    }
    unsigned Signal() const { return signal; }
    void SetSignal(unsigned value) { signal = value; }
    template <typename Helper>
    bool SettingsState(Helper& helper, bool present) {
        if (present) helper.DoBool(simInserted).Do32(signal);
        else { simInserted = true; signal = 24; }
        return signal <= 31;
    }
    void Receive(uint8_t byte, uint64_t now);
    void Service(uint64_t now);
    bool PollPeer(uint64_t now);
    bool VoiceActive() const { return call == Call::Active; }
    bool Muted() const { return muted; }
    void SendVoice(int16_t sample);
    int16_t ReceiveVoice();
    static constexpr uint32_t voiceRate = 8000;
    bool PacketDataConnected() const;
    bool Pending() const { return !out.empty(); }
    size_t BytesPending() const { return out.size(); }
    int Read();
    bool SetMessagingRouter(std::shared_ptr<MessagingRouter> router, std::string_view number, MessagingCapabilities capabilities);
    void SetTrace(bool enabled) { trace = enabled; }

    template <typename Helper>
    bool State(Helper& helper) {
        auto startupValue = static_cast<uint8_t>(startup);
        auto callValue = static_cast<uint8_t>(call);
        std::string savedPhoneBook(phoneBook);
        helper.DoBool(powered).DoBool(multiplexed).Do32(functionality).DoBool(registered)
            .DoBool(attached).DoBool(echo).Do32(band).Do32(operatorFormat)
            .DoBool(callerIdEnabled).DoBool(callMonitoring).DoBool(smsDirect)
            .Do32(registrationMode).Do32(packetRegistrationMode).Do32(statusChannel)
            .Do8(startupValue).Do64(readyAt).Do64(nextStatusAt)
            .Do32(dataChannel).Do8(callValue).DoBool(incomingCall)
            .DoString(savedPhoneBook, 2).DoString(apn, maxLine).Do32(pcmMode).Do32(messageReference);
        if (functionality > 4 || pcmMode > 9 || statusChannel >= channelCount ||
            dataChannel >= channelCount || operatorFormat > 2 ||
            startupValue > static_cast<uint8_t>(Startup::Registered) ||
            callValue > static_cast<uint8_t>(Call::Active) || !mux.State(helper)) return false;
        if (protocol == Protocol::wavecom && !BufferState(helper, wavecomPacket, 2051)) return false;
        if (protocol == Protocol::tiPmux) {
            helper.Do32(tiSmsService);
            if (tiSmsService > 3 || statusChannel > 2 || dataChannel > 2 || packetRegistrationMode > 3 ||
                !BufferState(helper, pmuxPacket, pmuxPayload + 5)) return false;
            for (unsigned channel = 1; channel <= 2; ++channel) {
                helper.DoBool(pmuxReady[channel]);
                if (!BufferState(helper, pmuxWaiting[channel], pmuxQueueLimit)) return false;
            }
        }
        if (protocol == Protocol::deviceEmulator) {
            helper.Do8(caifChannel);
            if (caifChannel > 4 || !caif.State(helper)) return false;
        }
        startup = static_cast<Startup>(startupValue);
        call = static_cast<Call>(callValue);
        if (savedPhoneBook == "SM") phoneBook = "SM";
        else if (savedPhoneBook == "SD") phoneBook = "SD";
        else if (savedPhoneBook == "ME") phoneBook = "ME";
        else if (savedPhoneBook == "FD") phoneBook = "FD";
        else return false;

        for (unsigned channel = 0; channel < channelCount; ++channel) {
            helper.DoBool(open[channel]).Do32(smsLength[channel]);
            if (protocol == Protocol::netPad) helper.DoBool(channelEcho[channel]);
            if (smsLength[channel] > 176 || !BufferState(helper, lines[channel], maxLine)) return false;
        }
        for (auto& pdu : inbox)
            if (!BufferState(helper, pdu, 176)) return false;
        std::vector<uint8_t> queued(out.begin(), out.end());
        if (!BufferState(helper, queued, 1024 * 1024)) return false;
        out.assign(queued.begin(), queued.end());
        return true;
    }

    // A Wavecom circuit data call being set up (Treo GSM chunk version 3); older saves have none.
    template <typename Helper>
    bool CircuitDataState(Helper& helper, bool present) {
        if (!present) {
            circuitConnectAt = 0;
            circuitChannel = 0;
            return true;
        }
        helper.Do64(circuitConnectAt).Do32(circuitChannel);
        return circuitChannel < channelCount && (!circuitConnectAt || !dataChannel);
    }

    void RestoreLinks();
    void BeforeReset();
    void BeginIoCheckpoint() { ++ioCheckpoints; }
    void EndIoCheckpoint() { --ioCheckpoints; }
    bool IoPaused() const { return ioCheckpoints != 0; }

private:
    template <typename Helper, typename Buffer>
    static bool BufferState(Helper& helper, Buffer& bytes, uint32_t limit) {
        uint32_t size = bytes.size();
        helper.Do32(size);
        if (size > limit) return false;
        bytes.resize(size);
        if (size) helper.DoBuffer(bytes.data(), size);
        return true;
    }

    void Frame(const CmuxFrame& frame, uint64_t now);
    void NotifyTiRegistration(unsigned channel);
    std::string TiPacketRegistration(bool query) const;
    void FlushPmux(unsigned channel);
    void ReceivePmux(uint8_t byte, uint64_t now);
    void SendPmux(unsigned channel, uint8_t type, bool ready, const uint8_t* bytes, size_t size);
    void ReceiveWavecom(uint8_t byte, uint64_t now);
    void SendWavecom(uint8_t type, const uint8_t* data, size_t size, uint8_t subtype = 0);
    void WavecomCarrier(bool ready);
    void CaifPacket(const CaifFrame::Bytes& frame, uint64_t now);
    void SendCaif(uint8_t channel, const uint8_t* data, size_t size);
    void Control(const CmuxFrame& frame);
    void AtByte(unsigned channel, uint8_t byte, uint64_t now);
    void AtCommand(unsigned channel, std::string_view command, uint64_t now);
    bool ApplySetting(std::string_view command);
    void Text(unsigned channel, std::string_view text);
    void Result(unsigned channel, std::string_view extra = {});
    void Send(unsigned channel, uint8_t control, const uint8_t* payload, size_t size, bool response);
    void HangUp();
    bool CanAcceptSms(const std::vector<uint8_t>& pdu) const;
    bool PollMessage(const CellularPacket& packet, uint64_t now);
    void SmsByte(unsigned channel, uint8_t byte, uint64_t now);
    std::string IncomingSmsHex(const std::vector<uint8_t>& pdu) const;
    bool SmsCommand(unsigned channel, std::string_view command);
    std::string_view LocalNumber() const;
    bool CallCommand(unsigned channel, std::string_view command, uint64_t now);
    void Ring(uint64_t now);
    void CallStatus(unsigned state, std::string_view number = {});
    void EndCall(bool tellPeer);
    void DisconnectPeer();
    std::string DescribeCall() const;

    static constexpr unsigned maxPayload = 31, maxLine = 512;
    static constexpr unsigned channelCount = 64;
    static constexpr unsigned rawDataChannel = channelCount - 1;
    bool RawData() const { return protocol == Protocol::wavecom && dataChannel == rawDataChannel; }
    // N1 in the netPad EPOC multiplexer defaults.
    static constexpr unsigned netPadPayload = 20;
    static constexpr unsigned pmuxPayload = 256;
    static constexpr unsigned pmuxQueueLimit = 4096;
    unsigned PayloadLimit() const {
        if (protocol == Protocol::tiPmux) return pmuxPayload;
        return protocol == Protocol::netPad ? netPadPayload : maxPayload;
    }
    std::unique_ptr<frondNet::IpNetwork> network;
    std::unique_ptr<CellularLink> link;
    std::shared_ptr<MessagingRouter> messaging;
    std::string messagingNumber;
    MessagingCapabilities messagingCapabilities;
    std::unique_ptr<frondModem::PppServer> ppp;
    const Protocol protocol;
    Cmux mux{PayloadLimit()};
    CaifFrame caif;
    std::vector<uint8_t> wavecomPacket, pmuxPacket;
    std::array<bool, 3> pmuxReady{};
    std::array<std::vector<uint8_t>, 3> pmuxWaiting;
    unsigned tiSmsService = 3;
    uint8_t caifChannel = 0;
    std::array<std::string, channelCount> lines;
    std::array<unsigned, channelCount> smsLength{};
    std::array<std::vector<uint8_t>, 20> inbox;
    unsigned messageReference = 0;
    std::array<bool, channelCount> open{}, channelEcho{};
    std::deque<uint8_t> out;
    bool powered = false;
    bool multiplexed = false;
    unsigned functionality = 0;
    bool registered = false, simInserted = true;
    unsigned signal = 24;
    bool attached = false;
    bool echo = false;
    bool trace = false;
    unsigned ioCheckpoints = 0;
    uint64_t readyAt = 0;
    uint64_t nextStatusAt = 0;
    unsigned statusChannel = 0;
    enum class Startup { None, ModuleReady, EmergencyReady, AtReady, SimInserted, Registered };
    Startup startup = Startup::None;
    uint64_t nextNetworkPoll = 0;
    unsigned dataChannel = 0;
    unsigned band = 2;
    unsigned operatorFormat = 0;
    bool callerIdEnabled = false;
    bool callMonitoring = false;
    bool smsDirect = false;
    std::string_view phoneBook = "SM";
    unsigned registrationMode = 0;
    unsigned packetRegistrationMode = 0;
    std::string apn = "frond";
    enum class Call { Idle, Outgoing, Incoming, Active };
    Call call = Call::Idle;
    bool incomingCall = false;
    bool peerCall = false;
    uint64_t nextPeerPoll = 0, nextMessagePoll = 0;
    uint64_t nextRing = 0;
    uint64_t callDeadline = 0;
    // A GSM data call takes a few seconds to set up; the Modem Manager also flushes its input
    // right after the dial line, so an instant CONNECT would be lost.
    static constexpr uint64_t circuitCallSetup = 3'000'000'000;
    uint64_t circuitConnectAt = 0;
    unsigned circuitChannel = 0;
    // "+++" with a second of quiet on each side leaves a circuit data call for commands, the call
    // still up (ATO goes back, ATH ends it). Not saved: a session load ends the call.
    static constexpr uint64_t escapeGuard = 1'000'000'000;
    bool onlineCommand = false;
    unsigned escapePluses = 0;
    uint64_t lastDataByteAt = 0, escapeAt = 0;
    void EscapeByte(uint8_t byte, uint64_t now);
    void ClearEscape() {
        onlineCommand = false;
        escapePluses = 0;
        lastDataByteAt = escapeAt = 0;
    }
    unsigned pcmMode = 0;
    // +CMUT, not saved: a call doesn't outlive a session load.
    bool muted = false;
    std::vector<uint8_t> voiceTransmit;
    std::deque<int16_t> voiceReceive;
};

}
