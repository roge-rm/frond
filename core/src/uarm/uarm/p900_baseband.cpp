#include "p900_baseband.h"

#include <algorithm>
#include <cstdio>
#include <limits>

namespace {
constexpr uint32_t startupDelayClocks = 1'560'000; // 10 ms at 156 MHz.
}

P900Baseband::Reply P900Baseband::oseByte(uint8_t value, uint64_t clocks, Protocol protocol) {
    if (linked) return receiveFrameByte(value, clocks, protocol);
    // elh4drv opens the OSE link with L1 and looks for LA in its receive FIFO.
    if (sawPrefix && value == '1') {
        linked = true;
        // Give the guest a separate receive window for the unsolicited startup signal.
        startAt = clocks + startupDelayClocks;
        return {{'L', 'A'}, 2};
    }
    sawPrefix = value == 'L';
    return {};
}

P900Baseband::Reply P900Baseband::receiveFrameByte(uint8_t value, uint64_t clocks, Protocol protocol) {
    if (!trace) return request(value, clocks, protocol);
    traceFrame.push_back(value);
    const auto reply = request(value, clocks, protocol);
    if (!frameBytes) {
        std::fprintf(stderr, "OSE >");
        for (auto b : traceFrame) std::fprintf(stderr, " %02x", b);
        std::fprintf(stderr, "\nOSE <");
        for (unsigned i = 0; i < reply.size; ++i) std::fprintf(stderr, " %02x", reply.data[i]);
        std::fprintf(stderr, "\n");
        traceFrame.clear();
    }
    return reply;
}

P900Baseband::Reply P900Baseband::request(uint8_t value, uint64_t clocks, Protocol protocol) {
    constexpr unsigned headerBytes = 4;
    if (frameBytes < frame.size()) frame[frameBytes] = value;
    if (frameBytes == frame.size()) firstArgument = value;
    if (frameBytes == headerBytes) payload.clear();
    if (frameBytes >= headerBytes) payload.push_back(value);
    if (++frameBytes < headerBytes) return {};
    const unsigned payloadBytes = frame[1] | (unsigned(frame[2]) << 8);
    if (frameBytes < headerBytes + payloadBytes) return {};
    frameBytes = 0;
    const uint8_t argument = firstArgument;
    firstArgument = 0;

    const uint8_t service = frame[0];
    const uint8_t guest = frame[3];
    if (payloadBytes < 2 || guest <= 0x83) return {};
    const uint16_t signal = frame[4] | (uint16_t(frame[5]) << 8);

    // Reply with the guest's receive channel first. The UART driver consumes a trailing pad.
    if (service == 0x30 && signal == 0x137d && payloadBytes == 5) {
        // The phone plugin divides remaining capacity by full capacity.
        return {{guest, 5, 0, service, 0x7e, 0x13, 0, uint8_t(battery.Percent()), 100, 0}, 10};
    }
    // Supplementary service queries start with an item byte after the signal.
    if (service == 0x49 && signal == 0x0533) {
        if (protocol == Protocol::p800R1c02 && payloadBytes == 0x16 && argument == 0xa6) {
            // R1C02 expects a list of three-byte entries. The offline list is empty.
            return {{guest, 0x16, 0, service, 0xd3, 0x16, 0xa6, 1}, 0x1b};
        }
        if (payloadBytes == 8 && argument == 0x18 && !(phoneOn && offlineSim))
            return {{guest, 8, 0, service, 0x81, 0x16, 0x18, 1, 0, 0, 0, 0, 0}, 13};
        if (payloadBytes == 0x1c && argument == 0x73)
            return {{guest, 8, 0, service, 0xa3, 0x16, 0x73, 1, 0, 0, 0, 0, 0}, 13};
    }
    if (offlineSim && service == 0x49 && signal == 0x0533 &&
        payloadBytes == 0x31 && argument == 0x5e) {
        // The SIM operator parameters contain two empty names.
        return {{guest, 49, 0, service, 0xb8, 0x16, 0x5e, 1}, 54};
    }
    if (protocol == Protocol::p910R5b01 && service == 0x3a) {
        if (signal == 0x4fb4 && payloadBytes == 10) {
            Reply reply{{guest, 10, 0, service, 0x18, 0x50, 6, 0}, 15};
            // PortHandler uses display order. HCI carries the same address least significant byte first.
            std::reverse_copy(bluetoothAddress.begin(), bluetoothAddress.end(), reply.data.begin() + 8);
            return reply;
        }
        // The PCF87852 path requires a descriptor and reads only the second byte.
        if (signal == 0x4fb5 && payloadBytes == 104)
            return {{guest, 6, 0, service, 0x19, 0x50, 2, 0, 0, 0, 0}, 11};
    }
    if (service != 0x62 || (signal >= 0x4141 && signal <= 0x414c) || (signal >= 0x433a && signal <= 0x433d)) {
        const uint8_t cardState = phone.cardState();
        const bool registered = phoneOn && offlineSim && phone.cardReady() && !pending(0xc442);
        const auto model = protocol == Protocol::p800R1c02 ? "P800" : protocol == Protocol::p910R5b01 ? "P910i" : "P900";
        if (service == 0x42 && signal == 0x4301 && payloadBytes == 7) endContext();
        phone.countData(uint32_t(data.bytesSent()), uint32_t(data.bytesReceived()));
        const auto message = phone.request({service, signal, payload.data() + 2, payloadBytes - 2, model, guest}, offlineSim, registered);
        tellCalls(clocks);
        if (phoneOn && offlineSim && phone.cardState() != cardState) {
            if (phone.cardReady()) announceNetwork(true, clocks);
            // The phone reads an unlocked card at once, before it finds the network.
            cancel(0xc3bb);
            indicate(0xc3bb, {phone.cardState()}, clocks);
            if (phone.cardReady()) {
                cancel(0xc38a);
                indicate(0xc38a, {}, clocks);
                indicate(0xc3de, phone.phoneBookState(), clocks);
            }
        }
        if (message.signal == P900Phone::noReply) return {};
        Reply reply;
        const unsigned size = unsigned(message.data.size()) + 2;
        if (!message.signal || size + 5 > reply.data.size()) {
            reportUnsupported(service, signal, argument);
            return {};
        }
        const uint8_t header[]{guest, uint8_t(size), uint8_t(size >> 8), service,
                               uint8_t(message.signal), uint8_t(message.signal >> 8)};
        std::copy(std::begin(header), std::end(header), reply.data.begin());
        std::copy(message.data.begin(), message.data.end(), reply.data.begin() + sizeof(header));
        reply.size = size + 5;
        return reply;
    }
    // The dial number list has room for 13 entries. Only the default 112 is available without a SIM.
    if (signal == 0x413f && payloadBytes == 5 && argument == 0)
        return {{guest, 56, 0, service, 0xc9, 0x22, 0, 1, 0x11, 0xf2, 0xff}, 61};
    // The offline phone has no enabled network service flags.
    if (signal == 0x4331 && payloadBytes == 2)
        return {{guest, 9, 0, service, 0x3d, 0x17}, 14};
    if (signal == 0x4339 && payloadBytes == 2)
        return {{guest, 3, 0, service, 0x3e, 0x17, uint8_t(offlineSim)}, 8};
    if (signal == 0x4398 && payloadBytes == 2) {
        const uint16_t reply = protocol == Protocol::p800R1c02 ? 0x4e86 : 0x4f4e;
        return {{guest, 4, 0, service, uint8_t(reply), uint8_t(reply >> 8), 0, 0, 0}, 9};
    }
    // The phone's last message before it halts, for a restart and for Power off.
    if (signal == 0xc38e && payloadBytes == 2) {
        halted = true;
        pcMayRestart = protocol == Protocol::p800R1c02;
        return {};
    }
    // The stock Power menu sends mode 0, 3 or 4 for Phone on, Power off or Flight mode.
    if (signal == 0x4397 && payloadBytes == 3 && (value == 0 || value == 3 || value == 4)) {
        const uint8_t done[2]{uint8_t(protocol == Protocol::p800R1c02 ? 0x85 : 0x4d),
                              uint8_t(protocol == Protocol::p800R1c02 ? 0x4e : 0x4f)};
        // The mode the radio is in ends the wait of the battery and power server, which tells the programs.
        // After Power off the phone waits until the radio has stopped, then ends with 0xc38e.
        powerOff = value == 3;
        if (powerOff) indicate(0xc38c, {}, clocks);
        else indicate(0xc389, {value}, clocks);
        if (phoneOn != (value == 0)) {
            phoneOn = value == 0;
            if (!phoneOn) {
                phone.endCall();
                endContext();
                data.disconnect();
                tellCalls(clocks);
            }
            if (phoneOn) phone.turnedOn();
            if (offlineSim && (!phoneOn || phone.cardReady())) announceNetwork(phoneOn, clocks);
            const uint8_t phoneOnSignal = protocol == Protocol::p800R1c02 ? 0x14 : 0xdc;
            const uint8_t indication = phoneOnSignal + !phoneOn;
            if (value != 3)
                return {{guest, 3, 0, service, done[0], done[1], 0, 0, 0x82, 2, 0, 0x3a, indication, 0x50, 0}, 15};
        }
        // The radio is gone before it can answer Power off, and a reply panics the P800's shutdown.
        if (powerOff) return {};
        return {{guest, 3, 0, service, done[0], done[1], 0, 0}, 8};
    }
    // The phone's answer to the Bluetooth power signal needs no reply.
    if (signal == 0x5140 || signal == 0x5078) return {};
    reportUnsupported(service, signal, argument);
    return {};
}

void P900Baseband::reportUnsupported(uint8_t service, uint16_t signal, uint8_t item) {
    if (reported.insert(uint32_t(service) << 24 | uint32_t(signal) << 8 | item).second)
        std::fprintf(stderr, "P-series phone: service %02x request %04x item %02x is not supported\n",
                     unsigned(service), unsigned(signal), unsigned(item));
}

void P900Baseband::announceNetwork(bool registered, uint64_t clocks) {
    const auto messages = phone.networkStatus(registered);
    // A registration still on its way is off when the radio goes off.
    if (!registered)
        for (const auto& old : phone.networkStatus(true)) cancel(old.signal);
    // The network takes a moment to find.
    for (const auto& message : messages)
        indicate(message.signal, message.data, clocks, registered ? registrationClocks : indicationClocks);
}

void P900Baseband::setSignal(unsigned value, uint64_t clocks) {
    if (!phone.setSignal(value) || !phoneOn || !offlineSim || !phone.cardReady()) return;
    if (pending(0xc442)) {
        // The network isn't there yet. Its first signal level is the new one.
        for (auto& entry : indications)
            if (entry.packet[4] == 0x8f && entry.packet[5] == 0xc3) entry.packet[6] = phone.signalBars();
        return;
    }
    cancel(0xc38f);
    indicate(0xc38f, {phone.signalBars(), 0}, clocks);
}

bool P900Baseband::pending(uint16_t signal) const {
    return std::any_of(indications.begin(), indications.end(), [signal](const Indication& entry) {
        return entry.packet[4] == uint8_t(signal) && entry.packet[5] == uint8_t(signal >> 8);
    });
}

void P900Baseband::pollLine(uint64_t clocks) {
    if (!lineReady() || clocks < nextLinePoll) return;
    nextLinePoll = clocks + lineClocks;
    if (pending(0xc442)) return;
    tellCalls(clocks);
    const auto sms = phone.incomingSms(clocks);
    if (sms.signal) indicate(sms.signal, sms.data, clocks);
}

void P900Baseband::tellCalls(uint64_t clocks) {
    // The phone looks up a call's price when it ends and misses the end of the last call while it does.
    // Nothing else about calls is told until it has heard that.
    if (pending(0xc3b0)) return;
    for (const auto& message : phone.callEvents(clocks))
        indicate(message.signal, message.data, clocks, message.delay, message.channel ? message.channel : 0x81, message.service);
}

void P900Baseband::cancel(uint16_t signal) {
    indications.erase(std::remove_if(indications.begin(), indications.end(), [signal](const Indication& entry) {
        return entry.packet[4] == uint8_t(signal) && entry.packet[5] == uint8_t(signal >> 8);
    }), indications.end());
}

void P900Baseband::endContext() {
    if (!phone.contextActive()) return;
    cancel(P900Phone::contextDone);
    cancel(P900Phone::contextEvent);
    phone.endContext();
}

void P900Baseband::indicate(uint16_t signal, const std::vector<uint8_t>& data, uint64_t clocks, uint32_t delay,
                             uint8_t channel, uint8_t service) {
    if (indications.size() >= maxIndications || data.size() + 7 > Reply{}.data.size()) return;
    const unsigned size = unsigned(data.size()) + 2;
    Indication entry{clocks + delay, {channel, uint8_t(size), uint8_t(size >> 8), service, uint8_t(signal), uint8_t(signal >> 8)}};
    entry.packet.insert(entry.packet.end(), data.begin(), data.end());
    entry.packet.push_back(0);
    const auto later = std::upper_bound(indications.begin(), indications.end(), entry.at,
                                        [](uint64_t at, const Indication& other) { return at < other.at; });
    indications.insert(later, std::move(entry));
}

P900Baseband::Reply P900Baseband::advance(uint64_t clocks) {
    if (startAt && clocks >= startAt) {
        startAt = 0;
        phone.restarted();
        data.reset();
        // OSE notification header, little-endian Ereq StartSignal and UART link pad.
        return {{0x81, 2, 0, 0, 0x84, 0xc3, 0}, 7};
    }
    pollLine(clocks);
    if (indications.empty() || clocks < indications.front().at) return {};
    Reply reply;
    const auto packet = std::move(indications.front().packet);
    indications.pop_front();
    std::copy(packet.begin(), packet.end(), reply.data.begin());
    reply.size = unsigned(packet.size());
    // Leave the guest a gap before the next one.
    for (auto& entry : indications) entry.at = std::max(entry.at, clocks + indicationClocks);
    if (trace) {
        std::fprintf(stderr, "OSE !");
        for (unsigned i = 0; i < reply.size; ++i) std::fprintf(stderr, " %02x", reply.data[i]);
        std::fprintf(stderr, "\n");
    }
    return reply;
}

uint32_t P900Baseband::clocksToEvent(uint64_t clocks) const {
    uint64_t next = startAt;
    if (!indications.empty() && (!next || indications.front().at < next)) next = indications.front().at;
    if (lineReady() && (!next || nextLinePoll < next)) next = std::max<uint64_t>(nextLinePoll, 1);
    if (data.active() && (!next || data.nextPoll() < next)) next = std::max<uint64_t>(data.nextPoll(), 1);
    if (!next) return std::numeric_limits<uint32_t>::max();
    return next > clocks ? static_cast<uint32_t>(next - clocks) : 1;
}
