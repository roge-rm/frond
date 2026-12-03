#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace frondModem { class PppServer; }
namespace frondNet { class IpNetwork; }

namespace frondRadio {

class CdmaModem {
public:
    explicit CdmaModem(std::unique_ptr<frondNet::IpNetwork> network);
    ~CdmaModem();

    void SetPower(bool enabled, uint64_t now);
    bool Powered() const { return powered; }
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
    int Read();
    void ReceiveData(uint8_t byte, uint64_t now);
    int ReadData();
    bool DataConnected() const { return dataActive; }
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
        if ((dataActive && (!powered || !online || !ppp)) || !BufferState(helper, frame, maxFrame))
            return false;
        return QueueState(helper, out) && QueueState(helper, dataOut);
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
    void AtByte(uint8_t byte, uint64_t now);
    void Text(std::string_view text);
    void DataStatus(uint8_t state);
    void ServiceStatus(uint8_t kind);
    uint8_t SignalMagnitude() const;
    void ReportSignal();
    void DisconnectData();
    void Send(std::initializer_list<uint8_t> bytes);
    void Send(const uint8_t* bytes, size_t size);

    static constexpr size_t maxFrame = 192, maxLine = 256, maxOutput = 32768;
    std::unique_ptr<frondNet::IpNetwork> network;
    std::unique_ptr<frondModem::PppServer> ppp;
    std::vector<uint8_t> frame;
    std::string line;
    std::deque<uint8_t> out, dataOut;
    bool powered = false, online = false, trace = false, escaped = false, dropping = false;
    bool dataActive = false;
    uint32_t signal = 24;
    uint64_t nextNetworkPoll = 0;
    unsigned ioCheckpoints = 0;
};

}
