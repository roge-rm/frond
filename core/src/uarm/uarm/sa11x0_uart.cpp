#include "soc_SA11x0.h"
#include "HostUartPort.h"

#include <algorithm>

namespace {
constexpr uint64_t billion = 1'000'000'000, clockHz = 3'686'400;
constexpr unsigned txDepth = 8, rxDepth = 12, sspDepth = 8;

bool serialReg(unsigned index, uint32_t mask, uint32_t* regs, bool write, uint32_t& value) {
    if (write) regs[index] = value & mask;
    else value = regs[index];
    return true;
}
}

uint64_t Sa11x0::Uart::byteNs() const {
    const unsigned bits = 9 + !!(control[0] & 8) + !!(control[0] & 4) + !!(control[0] & 1);
    return (bits * 16 * divisor() * billion + clockHz - 1) / clockHz;
}

void Sa11x0::Uart::start() {
    if (txLeft || tx.empty() || (control[3] & 6) != 2) return;
    shifter = tx.front();
    tx.pop_front();
    txLeft = byteNs();
}

bool Sa11x0::Uart::receive(uint8_t byte) {
    if (!(control[3] & 1)) return false;
    if (rx.size() == rxDepth) {
        overrun = true;
        return false;
    }
    rx.push_back(byte);
    rxIdle = 3 * byteNs();
    idle = false;
    return true;
}

uint32_t Sa11x0::Uart::status() const {
    return ((control[3] & 2) && tx.size() <= 4 ? 1 : 0) |
           ((control[3] & 1) && rx.size() >= 8 ? 2 : 0) |
           (idle ? 4 : 0) | (overrun ? 32 : 0);
}

bool Sa11x0::Uart::interrupt() const {
    const uint32_t flags = status();
    return (flags & 32) || ((control[3] & 0x10) && (flags & 1)) ||
           ((control[3] & 8) && (flags & 6));
}

bool Sa11x0::Uart::access(unsigned reg, bool write, uint32_t& value) {
    switch (reg) {
        case 0: return serialReg(0, 0x7f, control, write, value);
        case 4: return serialReg(1, 0x0f, control, write, value);
        case 8: return serialReg(2, 0xff, control, write, value);
        case 12:
            serialReg(3, 0x3f, control, write, value);
            if (write && !(control[3] & 2)) {
                tx.clear();
                txLeft = 0;
            }
            if (write && !(control[3] & 1)) {
                rx.clear();
                rxIdle = 0;
                overrun = idle = false;
            }
            if (write) start();
            return true;
        case 16: return serialReg(4, 7, control, write, value);
        case 20:
            if (write) {
                if ((control[3] & 2) && tx.size() < txDepth) {
                    tx.push_back(uint8_t(value));
                    start();
                }
            } else {
                value = rx.empty() ? 0 : rx.front();
                if (!rx.empty()) rx.pop_front();
                if (rx.empty()) rxIdle = 0;
                if (overrun) value |= 1u << 10;
                overrun = false;
            }
            return true;
        case 28:
            if (write) {
                if (value & 4) idle = false;
            } else value = status();
            return true;
        case 32:
            if (write) return false;
            value = (txLeft ? 1 : 0) | (!rx.empty() ? 2 : 0) |
                    (tx.size() < txDepth ? 4 : 0) | (overrun ? 32 : 0);
            return true;
        default: return false;
    }
}

bool Sa11x0::receive(unsigned port, uint8_t byte) {
    if (port < 1 || port > 3 || !uartSelected(port - 1)) return false;
    return uarts[port - 1].receive(byte);
}

bool Sa11x0::uartRxEnabled(unsigned port) const {
    return !sleep && uartSelected(port - 1) && (uarts[port - 1].control[3] & 0x21) == 1;
}

bool Sa11x0::uartRxInterruptEnabled(unsigned port) const {
    return (interruptMask & (1u << (port + 14))) && (uarts[port - 1].control[3] & 8);
}

bool Sa11x0::uartTxEnabled(unsigned port) const {
    return !sleep && uartSelected(port - 1) && (uarts[port - 1].control[3] & 0x22) == 2;
}

bool Sa11x0::uartRxRoom(unsigned port) const { return uarts[port - 1].rx.size() < rxDepth; }

uint32_t Sa11x0::uartBaud(unsigned port) const { return clockHz / 16 / uarts[port - 1].divisor(); }

uint32_t Sa11x0::uartFormat(unsigned port) const { return uarts[port - 1].control[0]; }

uint64_t Sa11x0::sspWordNs() const {
    if (sspExternalWordRate) {
        const uint32_t rate = sspExternalWordRate();
        if (rate) return (billion + rate - 1) / rate;
    }
    const uint64_t bits = (sspControl[0] & 15) + 1;
    const uint64_t divisor = 2 * (((sspControl[0] >> 8) & 0xff) + 1);
    return (bits * divisor * billion + clockHz - 1) / clockHz;
}

bool Sa11x0::advanceSerial(uint64_t ns) {
    bool changed = false;
    for (unsigned port = 0; port < 3; ++port) {
        auto& uart = uarts[port];
        auto& host = serialHosts[port];
        auto& hostLeft = serialHostLeft[port];
        if (!(uart.txLeft || uart.rxIdle || host.active)) continue;
        if (!uartSelected(port)) {
            hostLeft = 0;
            continue;
        }
        uint64_t left = ns;
        while (left) {
            if (host.active && host.active()) {
                if (!hostLeft) hostLeft = uart.byteNs();
            } else {
                hostLeft = 0;
            }
            if (!(uart.txLeft || uart.rxIdle || hostLeft)) break;
            uint64_t step = left;
            if (uart.txLeft) step = std::min(step, uart.txLeft);
            if (uart.rxIdle) step = std::min(step, uart.rxIdle);
            if (hostLeft) step = std::min(step, hostLeft);
            left -= step;
            if (uart.rxIdle && !(uart.rxIdle -= step)) {
                uart.idle = !uart.rx.empty();
                changed = true;
            }
            if (uart.txLeft && !(uart.txLeft -= step)) {
                changed = true;
                if (!(uart.control[3] & 4)) {
                    if (uart.control[3] & 0x20) uart.receive(uart.shifter);
                    else if (serialTx) serialTx(port + 1, uart.shifter, left);
                }
                uart.start();
            }
            if (hostLeft && !(hostLeft -= step)) {
                const auto byte = host.read(left);
                if (byte < hostUartNone) {
                    uart.receive(uint8_t(byte));
                    changed = true;
                }
            }
        }
    }
    while (sspLeft && ns >= sspLeft) {
        ns -= sspLeft;
        changed = true;
        const uint16_t tx = sspTx.front();
        sspTx.pop_front();
        const uint16_t rx = (sspControl[1] & 4) ? tx : sspTransfer ? sspTransfer(tx, ns) : 0xffff;
        const uint32_t mask = (1u << ((sspControl[0] & 15) + 1)) - 1;
        if (sspRx.size() < sspDepth) sspRx.push_back(uint16_t(rx & mask));
        else sspStatus |= 1u << 6;
        sspLeft = sspTx.empty() ? 0 : sspWordNs();
    }
    if (sspLeft) sspLeft -= ns;
    return changed;
}

uint64_t Sa11x0::serialEvent() const {
    uint64_t next = sspLeft ? sspLeft : UINT64_MAX;
    for (unsigned port = 0; port < 3; ++port) {
        if (!uartSelected(port)) continue;
        const auto& uart = uarts[port];
        if (uart.txLeft) next = std::min(next, uart.txLeft);
        if (uart.rxIdle) next = std::min(next, uart.rxIdle);
        const auto& host = serialHosts[port];
        if (host.active && host.active())
            next = std::min(next, serialHostLeft[port] ? serialHostLeft[port] : uart.byteNs());
    }
    return next;
}

bool Sa11x0::accessSerial(uint32_t address, bool write, uint32_t& value) {
    const unsigned port = (address >> 16) & 7, reg = address & 0xffff;
    if (port == 1 || port == 3 || port == 5) {
        if (reg == 16 && port != 3) return false;
        // The CE infrared driver writes the read-only UTSR1 when it clears status.
        if (port == 3 && reg == 32 && write && (liveDmaUsb || jornadaSerial)) return true;
        const unsigned index = (port - 1) / 2;
        if (write && reg <= 16) serialHostLeft[index] = 0;
        return uarts[index].access(reg, write, value);
    }
    if (port == 2 && (reg == 0x60 || reg == 0x64 || reg == 0x6c || reg == 0x70 || reg == 0x74))
        return serialReg((reg - 0x60) >> 2, UINT32_MAX, gpClock, write, value);
    if (port == 4 && (liveDmaUsb || jornadaSerial)) return accessIcp(reg, write, value);
    if (port == 4 && (reg == 0x60 || reg == 0x64 || reg == 0x6c || reg == 0x74 || reg == 0x78))
        return serialReg((reg - 0x60) >> 2, UINT32_MAX, hssp, write, value);
    if (port == 6 && (reg == 0 || reg == 8 || reg == 12 || reg == 16 || reg == 24)) {
        if (mcpCodec && reg == 16) {
            mcp[6] &= ~0x3000;
            if (write) {
                mcpCommand = value & 0x1fffff;
                if (mcp[0] & (1u << 16))
                    mcpLeft = mcpFrameNs(Sa11x0McpAudio::serialClock(mcp[0], mcpControl, mcpExternalClock));
            } else {
                value = mcp[4];
            }
            return true;
        }
        if (mcpAudioTransfer && reg == 8) {
            if (mcp[0] & Sa11x0McpAudio::enabledBit) {
                if (write) mcpAudio.write(value);
                else value = mcpAudio.read();
            } else if (!write) value = 0;
            return true;
        }
        if (mcpCodec && reg == 24) {
            if (write) {
                mcp[6] &= ~(value & 0xf0);
                if (mcpAudioTransfer) mcpAudio.clearErrors(value);
            } else {
                const bool enabled = mcp[0] & Sa11x0McpAudio::enabledBit;
                value = mcp[6] | (mcpAudioTransfer ? mcpAudio.status(enabled) | 0x400 | (enabled ? 4 : 0)
                                                  : 0x505);
            }
            return true;
        }
        if (mcpCodec && reg == 0 && write && !(value & (1u << 16))) {
            mcpLeft = 0;
            mcp[6] = 0;
        }
        serialReg(reg >> 2, UINT32_MAX, mcp, write, value);
        if (mcpAudioTransfer && reg == 0 && write) mcpAudio.updateClock(mcp[0], mcpControl, mcpExternalClock);
        return true;
    }
    if (port != 7) return false;

    switch (reg) {
        case 0x60:
            if (write && !(value & 0x80)) {
                sspTx.clear();
                sspRx.clear();
                sspLeft = sspStatus = 0;
                if ((sspControl[0] & 0x80) && sspStopped) sspStopped();
            }
            return serialReg(0, 0xffff, sspControl, write, value);
        case 0x64: return serialReg(1, 0x3f, sspControl, write, value);
        case 0x6c:
            if (write) {
                if ((sspControl[0] & 0x80) && sspTx.size() < sspDepth) {
                    sspTx.push_back(uint16_t(value));
                    if (!sspLeft) sspLeft = sspWordNs();
                }
            } else {
                value = sspRx.empty() ? 0 : sspRx.front();
                if (!sspRx.empty()) sspRx.pop_front();
            }
            return true;
        case 0x74:
            if (write) sspStatus &= ~value;
            else value = sspStatus | (sspTx.size() < sspDepth ? 2 : 0) |
                         (!sspRx.empty() ? 4 : 0) | (sspLeft ? 8 : 0) |
                         ((sspControl[0] & 0x80) && sspTx.size() <= 4 ? 16 : 0) |
                         ((sspControl[0] & 0x80) && sspRx.size() >= 4 ? 32 : 0);
            return true;
        default: return false;
    }
}
