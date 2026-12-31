#ifndef FROND_P900_DATA_H
#define FROND_P900_DATA_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "radio/PacketCall.h"

namespace frondRadio { class MmsService; }

// The P-series data port: the ESP frames of eesp.ldd with the channels of ecmux.csy in them. A channel carries PPP.
class P900Data {
   public:
    P900Data();
    void setNetwork(frondRadio::PacketCall::MakeNetwork make) { call.SetNetwork(std::move(make)); }
    // The multimedia message centre at 10.0.2.5, for the phone with that number.
    void setMms(std::shared_ptr<frondRadio::MmsService> service, std::string number);
    void receive(uint8_t value, uint64_t clocks);
    // The bytes for the phone, no more than fit.
    std::vector<uint8_t> advance(uint64_t clocks, size_t space);
    bool active() const { return channelOpen || !output.empty() || !control.empty(); }
    uint64_t nextPoll() const { return pollAt; }
    uint64_t bytesSent() const { return sent; }
    uint64_t bytesReceived() const { return received; }
    // The connection is over, so the phone sees the carrier go.
    void disconnect();
    void reset();
    static constexpr uint32_t pollClocks = 156'000; // 1 ms at 156 MHz.
    template <typename A> void archive(A& a, uint64_t clocks) {
        a.DoVector(frame, maxFrame).DoVector(output, maxOutput).DoVector(control, maxOutput)
            .DoBool(channelOpen).DoBool(ready).Do8(channel).Do64(nextFrame).Do64(nextData).Do64(sent).Do64(received);
        a.Require(channel < 16 && nextFrame <= clocks + ackClocks && nextData <= clocks + ackClocks, "P-series data port");
        for (size_t at = 0; at < control.size(); at += 3u + control[at + 1])
            if (at + 1 >= control.size() || at + 3 + control[at + 1] > control.size()) {
                a.Require(false, "P-series data port frames");
                break;
            }
        if constexpr (A::loading) {
            // The connection doesn't outlive a saved session.
            call.Close();
            pollAt = clocks;
            if (channelOpen) disconnect();
        }
    }

   private:
    void takeFrame(uint64_t clocks);
    void tellChannel(uint8_t type, uint8_t value);
    void startFrame(const std::vector<uint8_t>& bytes, uint64_t clocks);
    static constexpr unsigned maxFrame = 257, maxPayload = 200;
    static constexpr uint32_t maxOutput = 4096;
    static constexpr uint32_t ackClocks = 156'000'000; // 1 s.
    // The phone needs a moment to ask for the next frame. One that comes before that ends the connection.
    static constexpr uint32_t gapClocks = 780'000; // 5 ms.
    static constexpr uint32_t byteClocks = 23'284; // GPRS with four slots down, 53.6 kbit/s.
    frondRadio::PacketCall call;
    std::vector<uint8_t> frame, output;
    std::vector<uint8_t> control; // Whole frames about the channel that wait for their turn.
    bool channelOpen = false;
    bool ready = false; // The phone has room for more.
    uint8_t channel = 0;
    uint64_t nextFrame = 0; // Moves up when the last frame is acknowledged.
    uint64_t nextData = 0;
    uint64_t pollAt = 0;
    uint64_t sent = 0, received = 0;
};

#endif
