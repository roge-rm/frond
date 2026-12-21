#ifndef FROND_NEWTON_MNP_LINK_H
#define FROND_NEWTON_MNP_LINK_H

#include <array>
#include <chrono>
#include <deque>
#include <string>
#include <vector>

#include "sync/SyncStream.h"

namespace frondNewton {

// Stop-and-wait MNP class 2 byte stream, with the fixed LT/LA headers used by Newton.
class MnpLink final : public frondSync::SyncStream {
   public:
    explicit MnpLink(frondSync::SyncStream& wire) : wire(wire) {}
    bool Accept(int timeoutMs);
    long Read(uint8_t* out, size_t max, int timeoutMs) override;
    bool Write(const uint8_t* data, size_t size) override;
    void Abort() override { wire.Abort(); }
    bool Disconnect();
    const std::string& Error() const { return error; }

   private:
    using Clock = std::chrono::steady_clock;
    using Packet = std::vector<uint8_t>;
    enum class State { sync, escape, start, body, bodyEscape, crcLow, crcHigh };
    bool Send(const Packet& packet);
    int Receive(Packet& packet, Clock::time_point deadline);
    bool Handle(const Packet& packet);
    bool WaitForAck(const Packet& packet, uint8_t sequence);
    int GetByte(Clock::time_point deadline);
    bool Fail(std::string message);

    frondSync::SyncStream& wire;
    std::array<uint8_t, 512> input{};
    size_t nextInput{}, endInput{};
    std::deque<uint8_t> pending;
    State state{State::sync};
    Packet frame;
    uint16_t crc{};
    bool validLow{};
    uint8_t sent{}, received{};
    size_t maxPayload{64};
    bool connected{}, ended{};
    std::string error;
};

}  // namespace frondNewton

#endif
