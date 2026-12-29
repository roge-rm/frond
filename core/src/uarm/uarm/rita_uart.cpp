#include "rita_uart.h"

#include <algorithm>
#include <limits>

void RitaUart::connect(Transmit callback, void* owner, unsigned port) {
    transmit = callback;
    context = owner;
    channel = port;
}

bool RitaUart::receive(uint8_t value) {
    if (!receiveSpace()) return false;
    if (rxWire.empty()) nextRx = clocks + byteClocks();
    rxWire.push_back(value);
    return true;
}

unsigned RitaUart::threshold() const {
    const unsigned levels[] = {rxLevel0, rxLevel1, rxLevel2, 60};
    return fifoControl & 1 ? levels[fifoControl >> 6] : 1;
}

uint64_t RitaUart::byteClocks() const {
    const unsigned bits = 1 + (5 + (lcr & 3)) + ((lcr & 4) ? 2 : 1) + ((lcr & 8) ? 1 : 0);
    // The UART clock base is provisional. The stock driver exposes the divisor.
    return (uint64_t(bits) * std::max(1u, unsigned(divisor)) * 156000000 + baudBase - 1) / baudBase;
}

uint8_t RitaUart::interrupt() const {
    if ((ier & 4) && (overrun || lineBreak)) return 6;
    if (ier & 1) {
        if (rx.size() >= threshold()) return 4;
        if (!rx.empty() && clocks - lastRx >= 4 * byteClocks()) return 12;
    }
    if ((ier & 2) && txIrq) return 2;
    return (ier & 8) && (modemStatus & 0xf) ? 0 : 1;
}

void RitaUart::advance(uint64_t now) {
    while (nextTx && nextTx <= now) {
        clocks = nextTx;
        const auto value = tx.front();
        tx.pop_front();
        nextTx = 0;
        if (mcr & 0x10) receive(value);
        else if (transmit) transmit(context, channel, value);
        if (tx.empty()) txIrq = true;
        else armTransmit();
    }
    while (!rxWire.empty() && nextRx <= now) {
        lastRx = nextRx;
        if (rx.size() < capacity()) rx.push_back(rxWire.front());
        else overrun = true;
        rxWire.pop_front();
        nextRx += byteClocks();
    }
    clocks = now;
}

void RitaUart::pauseClock(uint64_t now) {
    const uint64_t pause = now - clocks;
    if (nextTx) nextTx += pause;
    if (!rxWire.empty()) nextRx += pause;
    lastRx += pause;
    clocks = now;
}

uint32_t RitaUart::clocksToEvent() const {
    uint64_t until = std::numeric_limits<uint32_t>::max();
    if (nextTx) until = std::min(until, nextTx - clocks);
    if (!rxWire.empty()) until = std::min(until, nextRx - clocks);
    if ((ier & 1) && !rx.empty() && rx.size() < threshold() && clocks - lastRx < 4 * byteClocks())
        until = std::min(until, lastRx + 4 * byteClocks() - clocks);
    return static_cast<uint32_t>(until);
}

uint8_t RitaUart::read(unsigned reg) {
    if ((lcr & 0x80) && reg < 2) return divisor >> (8 * reg);
    switch (reg) {
        case 0: {
            if (rx.empty()) return 0;
            const auto value = rx.front();
            rx.pop_front();
            lastRx = clocks;
            return value;
        }
        case 1: return ier;
        case 2: {
            const auto status = interrupt();
            if (status == 2) txIrq = false;
            return status | ((fifoControl & 1) ? 0xc0 : 0);
        }
        case 3: return lcr;
        case 4: return mcr;
        case 5: {
            const uint8_t status = (tx.empty() ? 0x60 : 0) | (rx.empty() ? 0 : 1) |
                                   (overrun ? 2 : 0) | (lineBreak ? 0x18 : 0);
            overrun = lineBreak = false;
            return status;
        }
        case 6: {
            const auto status = modemStatus;
            modemStatus &= 0xf0;
            return status;
        }
        default: return scratch;
    }
}

void RitaUart::write(unsigned reg, uint8_t value) {
    if ((lcr & 0x80) && reg < 2) {
        const unsigned shift = 8 * reg;
        const uint16_t updated = (divisor & ~(0xffu << shift)) | (uint16_t(value) << shift);
        // Restart the character timeout when the receive clock changes.
        if (restartRxTimeout && updated != divisor && !rx.empty()) lastRx = clocks;
        divisor = updated;
        return;
    }
    switch (reg) {
        case 0:
            if (tx.size() == capacity()) break;
            tx.push_back(value);
            armTransmit();
            txIrq = false;
            break;
        case 1:
            if (!(ier & 2) && (value & 2) && tx.empty()) txIrq = true;
            ier = value & 0xf;
            break;
        case 2:
            if (((fifoControl ^ value) & 1) || (value & 2)) rx.clear();
            if (((fifoControl ^ value) & 1) || (value & 4)) {
                // An empty FIFO has nothing to tell again.
                if (!tx.empty()) txIrq = true;
                tx.clear();
                nextTx = 0;
            }
            fifoControl = value & 0xc1;
            break;
        case 3: lcr = value; break;
        case 4: mcr = value & 0x3f; updateModem(); break;
        case 7: scratch = value; break;
        default: break;
    }
}


void RitaUart::armTransmit() {
    if (!tx.empty() && !nextTx && (!(mcr & 0x20) || (modemStatus & 0x10)))
        nextTx = clocks + byteClocks();
}

void RitaUart::discardExternalInput() {
    // Keep data already visible to the reader and bytes from internal loopback.
    if (mcr & 0x10) return;
    rxWire.clear();
    nextRx = 0;
}

void RitaUart::setInputs(uint8_t levels) {
    inputs = levels & 0xf0;
    updateModem();
}

void RitaUart::updateModem() {
    const uint8_t levels = mcr & 0x10
        ? ((mcr & 1) << 5) | ((mcr & 2) << 3) | ((mcr & 4) << 4) | ((mcr & 8) << 4)
        : inputs;
    const uint8_t change = ((modemStatus ^ levels) >> 4) & 0x0b;
    const uint8_t ringEnd = ((modemStatus & 0x40) && !(levels & 0x40)) ? 4 : 0;
    modemStatus = levels | (modemStatus & 0xf) | change | ringEnd;
    armTransmit();
}
