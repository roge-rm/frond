#include "p900_data.h"

#include <algorithm>

#include "net/SlirpIp.h"

namespace {
// Frame kinds. The phone sends one with a length unless it is an acknowledgement.
constexpr uint8_t dataFrame = 1, acknowledgement = 0x10, statusReply = 0x20;
// Control messages have bit 3 set. The phone and the baseband number them differently.
constexpr uint8_t openChannel = 8, closeChannel = 0xb, channelSignals = 0xc;
constexpr uint8_t channelOpened = 9, channelClosed = 0xa;
// The phone's lines, and the baseband's in the upper half of a byte.
constexpr uint8_t requestToSend = 4, terminalReady = 8;
constexpr uint8_t carrier = 4, allSignals = 7; // With clear to send and data set ready.

uint64_t nanoseconds(uint64_t clocks) { return clocks / 156 * 1000; }
}

P900Data::P900Data() : call([] { return std::make_unique<frondNet::SlirpIp>(); }) {}

void P900Data::setMms(std::shared_ptr<frondRadio::MmsService> service, std::string number) {
    setNetwork([service = std::move(service), number = std::move(number)] {
        auto network = std::make_unique<frondNet::SlirpIp>();
        network->SetMmsService(service, number);
        return network;
    });
}

void P900Data::reset() {
    call.Close();
    frame.clear();
    output.clear();
    control.clear();
    channelOpen = ready = false;
    nextFrame = nextData = 0;
}

void P900Data::receive(uint8_t value, uint64_t clocks) {
    if (frame.empty() && value != dataFrame && value != acknowledgement && value != statusReply) return;
    frame.push_back(value);
    if (frame.size() < 2) return;
    if (frame[0] == acknowledgement) {
        nextFrame = clocks + gapClocks;
        frame.clear();
    } else if (frame.size() == 2u + frame[1]) {
        if (frame[0] == dataFrame) {
            output.insert(output.end(), {acknowledgement, 0, 0});
            if (frame[1]) takeFrame(clocks);
        }
        frame.clear();
    }
    pollAt = clocks;
}

void P900Data::takeFrame(uint64_t clocks) {
    const uint8_t type = frame[2] & 15, number = frame[2] >> 4;
    if (!(type & 8)) {
        if (!channelOpen || number != channel) return;
        sent += frame.size() - 3;
        call.Send(frame.data() + 3, frame.size() - 3, nanoseconds(clocks));
        return;
    }
    const uint8_t lines = frame.size() > 3 ? frame[3] : 0;
    if (type == openChannel) {
        channel = number;
        call.Close();
        call.Open(nanoseconds(clocks));
        channelOpen = true;
        ready = lines & requestToSend;
        sent = received = 0;
        nextFrame = clocks + gapClocks;
        tellChannel(channelOpened, allSignals << 4);
    } else if (number == channel && channelOpen && type == closeChannel) {
        call.Close();
        channelOpen = false;
        tellChannel(channelClosed, 0);
    } else if (number == channel && channelOpen && type == channelSignals) {
        ready = lines & requestToSend;
        if (!(lines & terminalReady)) call.Close();
    }
}

void P900Data::disconnect() {
    call.Close();
    // The lines that change, and none of them on.
    if (channelOpen) tellChannel(channelSignals, carrier);
}

void P900Data::tellChannel(uint8_t type, uint8_t value) {
    // The link pads what it receives.
    if (control.size() + 5 <= maxOutput) control.insert(control.end(), {dataFrame, 2, uint8_t(channel << 4 | type), value, 0});
}

void P900Data::startFrame(const std::vector<uint8_t>& bytes, uint64_t clocks) {
    output.insert(output.end(), bytes.begin(), bytes.end());
    nextFrame = clocks + ackClocks;
}

std::vector<uint8_t> P900Data::advance(uint64_t clocks, size_t space) {
    pollAt = clocks + pollClocks;
    const uint64_t now = nanoseconds(clocks);
    call.Service(now);
    if (output.empty() && clocks >= nextFrame) {
        if (!control.empty()) {
            const auto end = control.begin() + 3 + control[1];
            startFrame({control.begin(), end}, clocks);
            control.erase(control.begin(), end);
        } else if (call.IsOpen() && ready && clocks >= nextData) {
            std::vector<uint8_t> bytes(4 + maxPayload);
            const size_t size = call.Receive(bytes.data() + 3, maxPayload - 1, now);
            if (size) {
                bytes[0] = dataFrame;
                bytes[1] = uint8_t(1 + size);
                bytes[2] = uint8_t(channel << 4);
                bytes.resize(4 + size);
                bytes.back() = 0;
                received += size;
                startFrame(bytes, clocks);
                nextData = clocks + size * byteClocks;
            } else if (!call.Carrier(now)) disconnect();
        }
    }
    const size_t size = std::min(space, output.size());
    std::vector<uint8_t> bytes(output.begin(), output.begin() + size);
    output.erase(output.begin(), output.begin() + size);
    return bytes;
}
