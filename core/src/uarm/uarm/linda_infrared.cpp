#include "linda_infrared.h"

#include <utility>

namespace {
constexpr unsigned irRx = 13;
constexpr unsigned irTx = 14;
constexpr uint32_t baudClock = 13'000'000;
constexpr unsigned fifoSize = 16;
}  // namespace

LindaInfrared::LindaInfrared(const uint64_t& clocks, std::function<void(unsigned, bool)> signal)
    : clocks(clocks), interrupt(std::move(signal)) {}

uint64_t LindaInfrared::Time() {
    return clocks / 52 * 1000 + clocks % 52 * 1000 / 52;
}

bool LindaInfrared::SetHooks(const SerialHostHooks* hooks) {
    if (hooks && (peer.read || !hooks->read || !hooks->write || !hooks->pending)) return false;
    // A new peer missed the start bit. The UART still finishes the character on time.
    transmitToPeer = false;
    peer = hooks ? *hooks : SerialHostHooks{};
    rxAt = UINT64_MAX;
    Kick();
    return true;
}

bool LindaInfrared::ReceiveEnabled() { return enabled() && listening; }

HostUartMode LindaInfrared::Mode() {
    return {divisor ? (baudClock + divisor / 2) / divisor : 0, control, ReceiveEnabled(),
            enabled() && !listening};
}

void LindaInfrared::pins(uint32_t portB, uint32_t portC) {
    const bool power = !(portB & 0x80) && (portC & 0x40000);
    const bool receive = portC & 0x10000;
    if (powered == power && listening == receive) return;
    powered = power;
    listening = receive;
    update();
}

void LindaInfrared::update() {
    if (!ReceiveEnabled()) {
        rxAt = UINT64_MAX;
        received.clear();
    }
    if (!enabled()) txAt = UINT64_MAX;
    interrupt(irRx, !received.empty());
    interrupt(irTx, enabled() && !listening && txAt == UINT64_MAX);
    if (peer.modeChanged) peer.modeChanged(peer.context);
    Kick();
}

void LindaInfrared::Kick() {
    // SIR uses 8N1 at one quarter of the CPU clock.
    if (ReceiveEnabled() && rxAt == UINT64_MAX && received.size() < fifoSize &&
        peer.pending && peer.pending(peer.context))
        rxAt = clocks + 40ull * divisor;
}

void LindaInfrared::advance() {
    if (txAt != UINT64_MAX && clocks >= txAt) {
        txAt = UINT64_MAX;
        if (transmitToPeer && peer.write) peer.write(transmit, peer.context);
        interrupt(irTx, enabled() && !listening);
    }
    if (rxAt != UINT64_MAX && clocks >= rxAt) {
        rxAt = UINT64_MAX;
        const auto value = peer.read(peer.context);
        if (value != hostUartNone) {
            received.push_back(uint8_t(value));
            interrupt(irRx, true);
            Kick();
        }
    }
}

uint32_t LindaInfrared::read(unsigned offset) {
    switch (offset) {
        case 0xc004: return divisor;
        case 0xc008: return control;
        case 0xc014:
        case 0xc018: return txAt != UINT64_MAX;
        case 0xc01c: {
            if (received.empty()) return 0;
            const auto value = received.front();
            received.pop_front();
            interrupt(irRx, !received.empty());
            Kick();
            return value;
        }
        case 0xc020: return received.size();
        default: return 0;
    }
}

void LindaInfrared::write(unsigned offset, uint32_t value, uint32_t mask) {
    switch (offset) {
        case 0xc004: divisor = (divisor & ~mask) | (value & mask); break;
        case 0xc008: control = (control & ~mask) | (value & mask); break;
        case 0xc010:
            if (enabled() && !listening && txAt == UINT64_MAX && (mask & 0xff)) {
                transmit = uint8_t(value);
                transmitToPeer = peer.write != nullptr;
                txAt = clocks + 40ull * divisor;
                interrupt(irTx, false);
            }
            return;
        default: return;
    }
    update();
}
