#include "linda_cable_uart.h"

#include <algorithm>
#include <utility>

namespace {
constexpr unsigned artRx = 15;
constexpr unsigned artTx = 16;
constexpr unsigned receiveCapacity = 16;
// The stock baud table divides 26 MHz. The CPU clock is 52 MHz.
constexpr uint32_t baudClock = 26'000'000;
uint32_t merge(uint32_t previous, uint32_t value, uint32_t mask) {
    return (previous & ~mask) | (value & mask);
}
}  // namespace

LindaCableUart::LindaCableUart(Interrupt signal) : interrupt(std::move(signal)) {}

uint32_t LindaCableUart::read(unsigned offset) {
    switch (offset) {
        case 0xc044: return divisor;
        case 0xc048: return control;
        case 0xc04c: return trigger;
        case 0xc054: case 0xc058: return txAt != UINT64_MAX;
        case 0xc05c: {
            if (receive.empty()) return 0;
            const uint8_t byte = receive.front();
            receive.pop_front();
            interrupt(artRx, !receive.empty());
            armReceive(clocks);
            return byte;
        }
        case 0xc060: return receive.size();
        case 0xc064: return modem;
        default: return 0;
    }
}

void LindaCableUart::write(unsigned offset, uint32_t value, uint32_t mask) {
    const bool wasEnabled = ReceiverEnabled();
    switch (offset) {
        case 0xc044: divisor = merge(divisor, value, mask); break;
        case 0xc048: control = merge(control, value, mask); break;
        case 0xc04c:
            trigger = merge(trigger, value, mask);
            if (!trigger) interrupt(artTx, false);
            return;
        case 0xc050:
            if (!wasEnabled || !(mask & 0xff) || txAt != UINT64_MAX) return;
            transmit = uint8_t(value);
            transmitToPeer = writePeer != nullptr;
            txAt = clocks + characterClocks();
            interrupt(artTx, false);
            return;
        case 0xc064: modem = merge(modem, value, mask); return;
        default: return;
    }
    if (wasEnabled && !ReceiverEnabled()) {
        ++disabled;
        rxAt = txAt = UINT64_MAX;
        receive.clear();
        interrupt(artRx, false);
        interrupt(artTx, false);
    }
    armReceive(clocks);
}

void LindaCableUart::advance(uint64_t now) {
    clocks = now;
    if (txAt <= now && txAt != UINT64_MAX) {
        txAt = UINT64_MAX;
        interrupt(artTx, true);
        if (transmitToPeer && writePeer) writePeer(transmit, peer);
    }
    while (rxAt <= now && rxAt != UINT64_MAX) {
        const uint64_t previous = rxAt;
        rxAt = UINT64_MAX;
        const auto byte = readPeer(peer);
        if (byte < hostUartNone) {
            receive.push_back(uint8_t(byte));
            interrupt(artRx, true);
            armReceive(previous);
        }
    }
    armReceive(now);
}

uint64_t LindaCableUart::nextEvent() const { return std::min(rxAt, txAt); }

uint32_t LindaCableUart::portBInputs(uint32_t value) const {
    // Euart1 reads DSR on bit 0 with inverted polarity.
    return (value & ~1u) | !(inputs & hostUartDsr);
}

bool LindaCableUart::Attach(Read read, Write write, Active active, Detached detached, void* context) {
    if (readPeer || !read || !write || !active) return false;
    readPeer = read;
    writePeer = write;
    peerPending = active;
    detachedPeer = detached;
    peer = context;
    return true;
}

void LindaCableUart::Detach() {
    const auto callback = detachedPeer;
    void* context = peer;
    readPeer = nullptr;
    // Finish the character on the UART, but a new peer missed its start bit.
    transmitToPeer = false;
    writePeer = nullptr;
    peerPending = nullptr;
    detachedPeer = nullptr;
    peer = nullptr;
    rxAt = UINT64_MAX;
    inputs = 0;
    if (callback) callback(context);
}

bool LindaCableUart::SetInputs(uint8_t asserted) {
    inputs = asserted;
    return true;
}

bool LindaCableUart::WantsInput() const { return ReceiverEnabled() && receive.size() < receiveCapacity; }
bool LindaCableUart::ReceiverEnabled() const { return divisor && control; }
uint32_t LindaCableUart::DisableCount() const { return disabled; }
void LindaCableUart::Kick() { armReceive(clocks); }

HostUartMode LindaCableUart::Mode() const {
    const bool enabled = ReceiverEnabled();
    return {enabled ? (baudClock + divisor / 2) / divisor : 0, control, enabled, enabled};
}

uint64_t LindaCableUart::characterClocks() const {
    const unsigned dataBits = 5 + ((control >> 7) & 3);
    const unsigned bits = 2 + dataBits + bool(control & 8) + bool(control & 0x70);
    return uint64_t(divisor) * 2 * bits;
}

void LindaCableUart::armReceive(uint64_t from) {
    if (rxAt == UINT64_MAX && WantsInput() && peerPending && peerPending(peer))
        rxAt = from + characterClocks();
}
