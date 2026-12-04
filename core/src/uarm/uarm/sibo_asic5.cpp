#include "sibo_asic5.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace sibo {
namespace {
constexpr unsigned clockDivider = 5;
constexpr uint32_t uartClock = Asic9::oscillatorHz / clockDivider;

uint32_t baudDivider(uint16_t counter) {
    // The count is the number of 16-clock ticks from the preset to 1.
    return ((0u - counter) & 0xffff) + 1;
}

constexpr uint8_t rtsBit = 0x02, dtrBit = 0x04;
}

void ThreeLink::connect(Asic9& board, unsigned serialChannel) {
    asic = &board;
    channel = serialChannel;
    clockEnabled = false;
    reset();
    if (!rom.empty()) asic->connectSerial(channel, this);
}

void ThreeLink::setRom(std::vector<uint8_t> image) {
    if (!image.empty() && image.size() != romBytes) throw std::invalid_argument("Expected a 128 KiB 3-Link ROM");
    rom = std::move(image);
    if (asic) asic->connectSerial(channel, hostRead || !rom.empty() ? this : nullptr);
}

bool ThreeLink::Attach(Read read, Write write, Active active, Detached detached, void* context) {
    if (reserved || hostRead || !read || !write) return false;
    hostRead = read;
    hostWrite = write;
    hostActive = active;
    hostDetached = detached;
    hostContext = context;
    asic->connectSerial(channel, this);
    return true;
}

void ThreeLink::Detach() {
    if (!hostRead) return;
    asic->advance(0);
    reset();
    inputs = 0;
    asic->connectSerial(channel, rom.empty() ? nullptr : this);
    auto detached = std::exchange(hostDetached, nullptr);
    auto* context = std::exchange(hostContext, nullptr);
    hostRead = nullptr;
    hostWrite = nullptr;
    hostActive = nullptr;
    if (detached) detached(context);
}

void ThreeLink::reset() {
    command = uartControl = interruptMask = peripheralControl = 0;
    romCounter = romLatch = romMiddle = romHigh = 0;
    writePortC = false;
    setPortMode(0);
    setOutputs(0);
    divisor = 0xffff;
    clearTransfer();
    lineChanged = false;
    updateInterrupt();
}

void ThreeLink::clearTransfer() {
    txByte = txHolding = rxShift = hostUartNone;
    txAt = rxAt = 0;
    rxFull = false;
    rxByte = rxError = 0;
}

void ThreeLink::setPortMode(uint8_t value) {
    if (ReceiverEnabled() && !(value & 1)) {
        ++disabled;
        clearTransfer();
        setOutputs(0);
    }
    portMode = value;
}

void ThreeLink::setOutputs(uint8_t value) {
    if ((outputs ^ value) & dtrBit) {
        if (value & dtrBit) ++dtrRises;
        else ++dtrDrops;
    }
    outputs = value;
}

uint8_t ThreeLink::interrupts() const {
    return (rxFull ? 1 : 0) | (txHolding == hostUartNone ? 2 : 0) | (lineChanged || rxError ? 4 : 0);
}

void ThreeLink::updateInterrupt() {
    if (!asic) return;
    const bool pending = interrupts() & interruptMask;
    if (expansion()) asic->externalInterrupt(channel - 1, pending);
    else asic->slaveInterrupt(pending);
}

bool ThreeLink::SetInputs(uint8_t asserted) {
    const uint8_t lines = (asserted >> 4 & 3) | (asserted >> 5 & 4);
    lineChanged |= inputs != lines;
    inputs = lines;
    updateInterrupt();
    return true;
}

bool ThreeLink::WantsInput() const {
    return clockEnabled && ReceiverEnabled() &&
           (scannerHandshake() ? !(outputs & rtsBit) && (interruptMask & 1) : outputs & rtsBit);
}

HostUartMode ThreeLink::Mode() const {
    const unsigned denominator = 16 * baudDivider(divisor);
    return {uartClock / denominator, uartControl, ReceiverEnabled(), ReceiverEnabled()};
}

bool ThreeLink::ModemSide(uint64_t& nowNs, bool& dtr) const {
    const uint64_t clocks = asic->peripheralClockCount();
    nowNs = uint64_t(__uint128_t(clocks) * 1000000000 / Asic9::oscillatorHz);
    dtr = outputs & dtrBit;
    return true;
}

bool ThreeLink::DtrEdges(uint32_t& drops, uint32_t& rises) const {
    drops = dtrDrops;
    rises = dtrRises;
    return true;
}

uint8_t ThreeLink::dataMask() const {
    return (1u << (5 + ((uartControl >> 1) & 3))) - 1;
}

uint64_t ThreeLink::characterClocks() const {
    const unsigned bits = 7 + ((uartControl >> 1) & 3) +
                          unsigned(bool(uartControl & 8)) + unsigned(bool(uartControl & 0x20));
    return uint64_t(bits) * 16 * baudDivider(divisor) * clockDivider;
}

void ThreeLink::startReceive(uint64_t now) {
    if (!rxAt && WantsInput() && hostRead && (!hostActive || hostActive(hostContext))) {
        rxShift = hostRead(hostContext);
        if (rxShift != hostUartNone) rxAt = now + characterClocks();
    }
}

void ThreeLink::Kick() {
    if (!WantsInput() || rxAt) return;
    asic->advance(0);
    startReceive(asic->synchronizedClocks());
    asic->serialTimingChanged();
}

uint64_t ThreeLink::serialEvent() const {
    const auto none = std::numeric_limits<uint64_t>::max();
    return clockEnabled ? std::min(txAt ? txAt : none, rxAt ? rxAt : none) : none;
}

void ThreeLink::setSerialClock(bool enabled, uint64_t now) {
    if (clockEnabled == enabled) return;
    // While stopped, keep the remaining clocks instead of a board-clock deadline.
    if (txAt) txAt = enabled ? txAt + now : txAt - now;
    if (rxAt) rxAt = enabled ? rxAt + now : rxAt - now;
    clockEnabled = enabled;
}

void ThreeLink::advanceSerial(uint64_t now) {
    while (serialEvent() <= now) {
        if (txAt && txAt <= now && (!rxAt || txAt <= rxAt)) {
            if (hostWrite) hostWrite(txByte, hostContext);
            txByte = std::exchange(txHolding, hostUartNone);
            txAt = txByte == hostUartNone ? 0 : txAt + characterClocks();
        } else {
            const auto end = std::exchange(rxAt, 0);
            if (rxFull) rxError = 0x40;
            else {
                rxByte = rxShift & dataMask();
                rxFull = true;
            }
            startReceive(end);
        }
    }
    updateInterrupt();
}

void ThreeLink::transmit(Frame frame, uint8_t value) {
    if (frame == Frame::null) {
        reset();
    } else if (frame == Frame::control) {
        command = value;
        if (command == 0x83 || command == 0x93) writePortC = false;
    } else if ((command & 0xe0) == 0x80) {
        const uint64_t now = clockEnabled ? asic->synchronizedClocks() : 0;
        switch (command & 15) {
        case 0:
            if (!rom.empty() && !ReceiverEnabled() && counterMode()) ++romCounter;
            break;
        case 1:
            if (expansion()) peripheralControl = value;
            else if (latchMode()) romLatch = value;
            break;
        case 2: setPortMode(value); break;
        case 3:
            if (ReceiverEnabled()) {
                setOutputs(value & (rtsBit | dtrBit));
            } else if (!rom.empty() && !writePortC) {
                romMiddle = value;
                if (counterMode()) romCounter = 0;
                // A multi-write starts with port D. Later bytes drive port C, which is not wired to the ROM.
                writePortC = command == 0x93;
            }
            break;
        case 6: interruptMask = value; break;
        case 7:
            // The 3-Link wires active-low CS1 to the ROM's A16.
            romHigh = !(value & 2);
            break;
        case 8: uartControl = value & 0x3f; break;
        case 9:
            if (!ReceiverEnabled()) break;
            if (!txAt) {
                txByte = value & dataMask();
                txAt = now + characterClocks();
            } else if (txHolding == hostUartNone) {
                txHolding = value & dataMask();
            }
            break;
        case 10: divisor = (divisor & 0xff00) | value; break;
        case 11: divisor = (divisor & 0x00ff) | (uint16_t(value) << 8); break;
        }
        // The host starts RX after dropping any bytes queued before a port disable.
        updateInterrupt();
    }
}

uint8_t ThreeLink::receive() {
    // The stock System recognises the 3-Link by its ROM and RS232 type bits.
    if (command == 0x43) return expansion() ? 0x0d : 0x05;
    if ((command & 0xe0) != 0xc0) return 0;
    switch (command & 15) {
    case 0:
        if (!ReceiverEnabled() && !rom.empty()) {
            const uint8_t low = latchMode() ? romLatch : romCounter;
            if (counterMode()) ++romCounter;
            return rom[(unsigned(romHigh) << 16) | (unsigned(romMiddle) << 8) | low];
        }
        return 0;
    case 1: return expansion() ? peripheralControl : latchMode() ? romLatch : 0;
    case 2:
        if (!rom.empty() && !ReceiverEnabled() && counterMode()) ++romCounter;
        return romCounter;
    case 6: return interruptMask;
    case 7: return interrupts() & interruptMask;
    case 8: {
        // The ASIC sees CTS, DSR and DCD as active-low inputs.
        uint8_t modem = inputs ^ 7;
        if (scannerHandshake()) modem = (modem & ~1) | (rxAt ? 0 : 1);
        const uint8_t status = modem | (txHolding == hostUartNone ? 0x08 : 0) |
                               (txAt ? 0x10 : 0) | (rxFull ? 0x20 : 0) | rxError;
        rxError = 0;
        lineChanged = false;
        updateInterrupt();
        return status;
    }
    case 9:
        rxFull = false;
        updateInterrupt();
        return rxByte;
    }
    return 0;
}

}
