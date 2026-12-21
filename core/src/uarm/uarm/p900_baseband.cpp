#include "p900_baseband.h"

#include <algorithm>
#include <limits>

namespace {
constexpr uint32_t startupDelayClocks = 1'560'000; // 10 ms at 156 MHz.
}

P900Baseband::Reply P900Baseband::oseByte(uint8_t value, uint64_t clocks, Protocol protocol) {
    if (linked) return receiveFrameByte(value, protocol);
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

P900Baseband::Reply P900Baseband::receiveFrameByte(uint8_t value, Protocol protocol) {
    constexpr unsigned headerBytes = 4;
    if (frameBytes < frame.size()) frame[frameBytes] = value;
    if (frameBytes == frame.size()) firstArgument = value;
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
        if (protocol == Protocol::p910R5b01 && offlineSim && payloadBytes == 0x10 && argument == 0x0c) {
            // R5B01 reads ten supplementary service bytes. The offline card enables none.
            return {{guest, 0x10, 0, service, 0x9e, 0x16, 0x0c, 1}, 0x15};
        }
        if (payloadBytes == 8 && argument == 0x18)
            return {{guest, 8, 0, service, 0x81, 0x16, 0x18, 1, 0, 0, 0, 0, 0}, 13};
        if (payloadBytes == 0x1c && argument == 0x73)
            return {{guest, 8, 0, service, 0xa3, 0x16, 0x73, 1, 0, 0, 0, 0, 0}, 13};
    }
    if (offlineSim && service == 0x49 && signal == 0x0533 &&
        payloadBytes == 0x31 && argument == 0x5e) {
        // The SIM operator parameters contain two empty names.
        return {{guest, 49, 0, service, 0xb8, 0x16, 0x5e, 1}, 54};
    }
    if (offlineSim && service == 0x69 && signal == 0x12fa && payloadBytes == 8 && argument == 0) {
        // The offline card supplies no phonebook state beyond the three zero entries.
        return {{guest, 8, 0, service, 0x81, 0x12, 0, 1}, 13};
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
    if (service != 0x62) return {};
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
    // The stock Power menu sends mode 0, 3 or 4 for Phone on, Power off or Flight mode.
    if (signal == 0x4397 && payloadBytes == 3 && (value == 0 || value == 3 || value == 4)) {
        if (phoneOn != (value == 0)) {
            phoneOn = value == 0;
            const uint8_t phoneOnSignal = protocol == Protocol::p800R1c02 ? 0x14 : 0xdc;
            const uint8_t indication = phoneOnSignal + !phoneOn;
            if (value != 3)
                return {{guest, 3, 0, service, 0x4d, 0x4f, 0, 0, 0x82, 2, 0, 0x3a, indication, 0x50, 0}, 15};
        }
        return {{guest, 3, 0, service, 0x4d, 0x4f, 0, 0}, 8};
    }
    return {};
}

P900Baseband::Reply P900Baseband::advance(uint64_t clocks) {
    if (!startAt || clocks < startAt) return {};
    startAt = 0;
    // OSE notification header, little-endian Ereq StartSignal and UART link pad.
    return {{0x81, 2, 0, 0, 0x84, 0xc3, 0}, 7};
}

uint32_t P900Baseband::clocksToEvent(uint64_t clocks) const {
    return startAt ? static_cast<uint32_t>(startAt - clocks) : std::numeric_limits<uint32_t>::max();
}
