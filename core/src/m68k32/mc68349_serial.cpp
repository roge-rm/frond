#include "mc68349_serial.h"

namespace Mc68349 {
namespace {

constexpr unsigned standardBaudTimesTwo[2][16]{
    {100, 220, 269, 400, 600, 1200, 2400, 2100, 4800, 9600, 14400, 19200, 76800, 153600},
    {150, 220, 269, 300, 600, 1200, 2400, 4000, 4800, 9600, 3600, 19200, 38400, 76800},
};
constexpr uint64_t oneSecond = uint64_t{1} << 32;
constexpr uint8_t characterMask(uint8_t mode) {
    return 0xffu >> (3 - (mode & 3));
}

}  // namespace

uint8_t Serial::status(unsigned index) const {
    const auto& channel = channels[index];
    uint8_t result = channel.overrun ? 0x10 : 0;
    if (channel.count) result |= 1;
    if (channel.count == channel.fifo.size()) result |= 2;
    if (channel.transmitter && !channel.holding) result |= 4;
    if (channel.transmitter && !channel.holding && !channel.shifting && !channel.sendBreak) result |= 8;
    if (channel.mode1 & 0x20)
        result |= channel.receiveErrors;
    else if (channel.count)
        result |= channel.fifo[channel.head].errors;
    return result;
}

uint8_t Serial::interruptStatus() const {
    uint8_t result = (inputChanges & auxiliary & 3) ? 0x80 : 0;
    for (unsigned index = 0; index < channels.size(); ++index) {
        const auto& channel = channels[index];
        const auto flags = status(index);
        const unsigned shift = index * 4;
        if (flags & 4) result |= 1u << shift;
        if (flags & ((channel.mode1 & 0x40) ? 2 : 1)) result |= 2u << shift;
        if (channel.breakReceived) result |= 4u << shift;
    }
    return result;
}

uint8_t Serial::read(unsigned offset) {
    switch (offset) {
        case 0: return module >> 8;
        case 1: return module;
        case 4: return level;
        case 5: return vector;
        case 0x14: {
            const uint8_t status = (inputPins & 3) | (inputChanges << 4);
            inputChanges = 0;
            return status;
        }
        case 0x15: return interruptStatus();
        case 0x1d: return inputPins & 0x0f;
        case 0x20: case 0x21: return channels[offset - 0x20].mode2;
    }
    if ((offset & 0x17) > 0x13 || offset < 0x10) return 0;
    const unsigned index = (offset >> 3) & 1;
    auto& channel = channels[index];
    switch (offset & 7) {
        case 0: return channel.mode1;
        case 1: return status(index);
        case 3: {
            if (!channel.count) return 0;
            const auto value = channel.fifo[channel.head].value;
            channel.head = (channel.head + 1) % channel.fifo.size();
            --channel.count;
            return value;
        }
        default: return 0;
    }
}

void Serial::command(unsigned index, uint8_t value) {
    auto& channel = channels[index];
    const bool wasEnabled = receiver(index);
    if (value & 1) channel.receiver = true;
    if (value & 2) channel.receiver = false;
    if (value & 4) channel.transmitter = true;
    if (value & 8) channel.transmitter = false;
    switch ((value >> 4) & 7) {
        case 2:
            channel.receiver = false;
            channel.head = channel.count = 0;
            break;
        case 3:
            channel.transmitter = false;
            channel.sendBreak = false;
            channel.holding.reset();
            channel.shifting.reset();
            break;
        case 4: channel.receiveErrors = 0; channel.overrun = false; break;
        case 5: channel.breakReceived = false; break;
        case 6: channel.sendBreak = true; break;
        case 7: channel.sendBreak = false; break;
    }
    noteReceiverChange(index, wasEnabled);
    startTransmit(index);
}

void Serial::write(unsigned offset, uint8_t value) {
    switch (offset) {
        case 0: {
            const bool wasEnabledA = receiver(0);
            const bool wasEnabledB = receiver(1);
            module = mergeRegister(module, uint16_t(value) << 8, 0xf000);
            noteReceiverChange(0, wasEnabledA);
            noteReceiverChange(1, wasEnabledB);
            return;
        }
        case 1: module = mergeRegister(module, value, 0x008f); return;
        case 4: level = value & 7; return;
        case 5: vector = value; return;
        case 0x14: auxiliary = value; return;
        case 0x15: interruptMask = value & 0xf7; return;
        case 0x1d: outputControl = value; return;
        case 0x1e: outputLatch |= value & 0x3f; return;
        case 0x1f: outputLatch &= ~value; return;
        case 0x20: case 0x21: {
            const unsigned index = offset - 0x20;
            const bool wasEnabled = receiver(index);
            channels[index].mode2 = value;
            noteReceiverChange(index, wasEnabled);
            return;
        }
    }
    if ((offset & 0x17) > 0x13 || offset < 0x10) return;
    const unsigned index = (offset >> 3) & 1;
    auto& channel = channels[index];
    switch (offset & 7) {
        case 0: channel.mode1 = value; break;
        case 1:
            channel.clock = value;
            startTransmit(index);
            break;
        case 2: command(index, value); return;
        case 3:
            if (!channel.transmitter) break;
            channel.holding = value & characterMask(channel.mode1);
            startTransmit(index);
            break;
    }
}

void Serial::setInputPins(uint8_t pins) {
    inputChanges |= (inputPins ^ pins) & 3;
    inputPins = pins;
    for (unsigned index = 0; index < channels.size(); ++index) startTransmit(index);
}

void Serial::setCts(unsigned index, bool asserted) {
    const uint8_t bit = 1u << index;
    setInputPins((inputPins & ~bit) | (asserted ? 0 : bit));
}

bool Serial::external(unsigned index) const { return (channels[index].mode2 & 0xc0) == 0; }
bool Serial::receiver(unsigned index) const {
    return !stopped() && external(index) && channels[index].receiver;
}
bool Serial::transmitter(unsigned index) const {
    return !stopped() && external(index) && channels[index].transmitter;
}
bool Serial::receiveRoom(unsigned index) const {
    const auto& channel = channels[index];
    return receiver(index) && !(outputPins() & (1u << index)) && channel.count < channel.fifo.size();
}
uint16_t Serial::format(unsigned index) const {
    return (uint16_t(channels[index].mode1) << 8) | channels[index].mode2;
}

void Serial::setRead(unsigned index, void* context, uint_fast16_t (*callback)(void*)) {
    auto& input = hostInputs[index];
    input.context = context;
    input.read = callback;
    input.pending.reset();
    input.remaining = 0;
}

void Serial::noteReceiverChange(unsigned index, bool wasEnabled) {
    if (!wasEnabled || receiver(index)) return;
    auto& input = hostInputs[index];
    ++input.disables;
    input.pending.reset();
}

void Serial::setTransmit(void* context, void (*callback)(void*, unsigned, uint8_t)) {
    transmitContext = context;
    transmitCallback = callback;
}

void Serial::receive(unsigned index, uint8_t value, uint8_t errors) {
    auto& channel = channels.at(index);
    if (stopped() || !channel.receiver) return;
    errors &= 0xe0;
    if (errors & 0x80) channel.breakReceived = true;
    if (channel.count == channel.fifo.size()) {
        channel.overrun = true;
        return;
    }
    channel.fifo[(channel.head + channel.count) % channel.fifo.size()] =
        {uint8_t(value & characterMask(channel.mode1)), errors};
    channel.receiveErrors |= errors;
    ++channel.count;
}

unsigned Serial::baudTimesTwo(unsigned index, bool transmit) const {
    const auto& channel = channels.at(index);
    const unsigned selection = transmit ? (channel.clock & 15) : (channel.clock >> 4);
    return standardBaudTimesTwo[auxiliary >> 7][selection];
}

void Serial::startTransmit(unsigned index) {
    auto& channel = channels[index];
    const auto baud = baudTimesTwo(index, true);
    if (!channel.transmitter || channel.shifting || !channel.holding || !baud || channel.sendBreak ||
        ((channel.mode2 & 0x10) && (inputPins & (1u << index))))
        return;

    channel.shifting = channel.holding;
    channel.holding.reset();
    channel.remaining = frameTime(index, baud);
}

uint64_t Serial::frameTime(unsigned index, unsigned baud) const {
    const auto& channel = channels[index];
    const unsigned parityBits = (channel.mode1 & 0x18) == 0x10 ? 0 : 1;
    const unsigned baseStop = (channel.mode2 & 8) ? 25 : (channel.mode1 & 3) ? 9 : 17;
    const unsigned stopSixteenths = (channel.mode2 & 7) + baseStop;
    const unsigned frameSixteenths = (6 + (channel.mode1 & 3) + parityBits) * 16 + stopSixteenths;
    return (oneSecond * frameSixteenths + 8 * baud - 1) / (8 * baud);
}

void Serial::advanceReceive(unsigned index, uint64_t elapsed) {
    auto& input = hostInputs[index];
    if (!input.read || !receiver(index)) return;
    const auto baud = baudTimesTwo(index, false);
    if (!baud) return;
    for (;;) {
        if (!input.pending) {
            if (!receiveRoom(index)) return;
            const auto byte = input.read(input.context);
            if (byte > 0xff) return;
            input.pending = uint8_t(byte);
            input.remaining = frameTime(index, baud);
        }
        if (elapsed < input.remaining) {
            input.remaining -= elapsed;
            return;
        }
        elapsed -= input.remaining;
        receive(index, *input.pending);
        input.pending.reset();
    }
}

void Serial::advance(uint64_t elapsed) {
    if (stopped()) return;
    advanceReceive(0, elapsed);
    advanceReceive(1, elapsed);
    for (unsigned index = 0; index < channels.size(); ++index) {
        auto& channel = channels[index];
        auto budget = elapsed;
        while (channel.shifting && budget >= channel.remaining) {
            budget -= channel.remaining;
            const auto value = *channel.shifting;
            channel.shifting.reset();
            if ((channel.mode2 & 0xc0) == 0x80)
                receive(index, value);
            else if (transmitCallback)
                transmitCallback(transmitContext, index, value);
            startTransmit(index);
        }
        if (channel.shifting) channel.remaining -= budget;
    }
}

void Serial::resetChannels() {
    channels = {};
    for (auto& input : hostInputs) {
        input.pending.reset();
        input.remaining = 0;
        ++input.disables;
    }
    level = auxiliary = interruptMask = inputChanges = outputControl = outputLatch = 0;
    vector = 15;
}

uint8_t Serial::outputPins() const {
    uint8_t latch = outputLatch;
    for (unsigned index = 0; index < channels.size(); ++index) {
        const auto& channel = channels[index];
        const uint8_t bit = 1u << index;
        if ((channel.mode1 & 0x80) && !(channel.mode2 & 0x20)) {
            if (channel.count == channel.fifo.size()) latch &= ~bit;
            else latch |= bit;
        }
    }
    return ~latch & 0x3f;
}

Interrupt Serial::interrupt() const {
    if (stopped() || !(interruptStatus() & interruptMask)) return {};
    return {level, uint8_t(module & 15), vector};
}

}  // namespace Mc68349
