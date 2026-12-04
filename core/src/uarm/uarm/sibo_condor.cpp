#include "sibo_condor.h"

#include <algorithm>
#include <limits>
#include <utility>

namespace sibo {
namespace {
constexpr uint32_t baudClock = 230400;
constexpr size_t fifoSize = 8;
constexpr uint64_t never = std::numeric_limits<uint64_t>::max();
}

void Condor::connect(Asic9& chip) {
    reset(chip);
    asic->connectExpansionIo(this);
}

void Condor::reset(Asic9& chip) {
    const bool dtr = dtrAsserted();
    asic = &chip;
    control = line = uartMask = scratch = 0;
    pllUntil = 0;
    mxEnabled = mxSir = scannerAttached = false;
    irqMask = parallelData = parallelDirection = 0;
    inputs = modemDelta = 0;
    modemControl = 0;
    divisor = 0;
    countDtrEdge(dtr);
    clearReceive();
    clearTransmit();
    if (irHooks && irHooks->replaced) irHooks->replaced(irHooks->context);
}

bool Condor::Attach(Read read, Write write, Active active, Detached detached, void* context) {
    if (hostRead || !read || !write) return false;
    hostRead = read;
    hostWrite = write;
    hostActive = active;
    hostDetached = detached;
    hostContext = context;
    return true;
}

void Condor::Detach() {
    if (!hostRead) return;
    asic->advance(0);
    if (!irSelected()) clearReceive();
    SetInputs(0);
    const auto callback = std::exchange(hostDetached, nullptr);
    auto* context = std::exchange(hostContext, nullptr);
    hostRead = nullptr;
    hostWrite = nullptr;
    hostActive = nullptr;
    asic->serialTimingChanged();
    if (callback) callback(context);
}

bool Condor::SetInputs(uint8_t asserted) {
    const auto old = modemStatus();
    inputs = asserted & 0xf0;
    modemDelta |= ((old ^ modemStatus()) >> 4) & 0x0b;
    if ((old & hostUartRi) && !(modemStatus() & hostUartRi)) modemDelta |= 4;
    updateInterrupt();
    return true;
}

bool Condor::WantsInput() const {
    return ReceiverEnabled() && (scannerAttached ? uartMask & 1 :
                                                     modemControl & (irqMask & 0x80 ? 8 : 2));
}

bool Condor::ReceiverEnabled() const {
    return mode(false).receive;
}

HostUartMode Condor::Mode() const { return mode(false); }

HostUartMode Condor::mode(bool ir) const {
    const bool enabled = powered() && ir == irSelected() && !loopback();
    return {divisor ? baudClock / divisor : 0, uint32_t(line & 0x3f), enabled, enabled};
}

uint64_t Condor::nowNs() const {
    return uint64_t(__uint128_t(asic->peripheralClockCount()) * 1000000000 / Asic9::oscillatorHz);
}

bool Condor::ModemSide(uint64_t& now, bool& dtr) const {
    now = nowNs();
    dtr = dtrAsserted();
    return true;
}

bool Condor::DtrEdges(uint32_t& drops, uint32_t& rises) const {
    drops = dtrDrops;
    rises = dtrRises;
    return true;
}

uint64_t Condor::Infrared::Time() { return chip.nowNs(); }

bool Condor::Infrared::SetHooks(const SerialHostHooks* hooks) {
    if (hooks && chip.irHooks) return false;
    if (hooks) chip.irHooks = *hooks;
    else chip.irHooks.reset();
    return true;
}

bool Condor::Infrared::PowerEnabled() { return chip.powered() && chip.irSelected(); }
bool Condor::Infrared::ReceiveEnabled() { return Mode().receive; }
HostUartMode Condor::Infrared::Mode() { return chip.mode(true); }

void Condor::Kick() {
    asic->advance(0);
    startReceive(asic->synchronizedClocks());
    asic->serialTimingChanged();
}

uint64_t Condor::characterClocks() const {
    const unsigned data = 5 + (line & 3);
    const unsigned halfBits = 2 * (1 + data + bool(line & 8)) + ((line & 4) ? (data == 5 ? 3 : 4) : 2);
    return (uint64_t(Asic9::oscillatorHz) * halfBits * divisor + 2 * baudClock - 1) / (2 * baudClock);
}

uint64_t Condor::deadline() const {
    return std::min({txAt ? txAt : never, rxAt ? rxAt : never, timeoutAt ? timeoutAt : never, pllUntil ? pllUntil : never});
}

void Condor::clearReceive() {
    rx.clear();
    rxShift = hostUartNone;
    rxAt = timeoutAt = 0;
    rxError = 0;
    rxTimeout = false;
}

void Condor::clearTransmit() {
    tx.clear();
    txShift = hostUartNone;
    txAt = 0;
    txInterrupt = false;
    txHoldingEmpty = true;
}

void Condor::enqueueTransmit(uint8_t value) {
    if (tx.size() >= fifoSize) return;
    txHoldingEmpty = false;
    tx.push_back(value);
    startTransmit(asic->synchronizedClocks());
}

void Condor::startTransmit(uint64_t now) {
    if (txAt || tx.empty() || !powered()) return;
    txShift = tx.front() & ((1u << (5 + (line & 3))) - 1);
    tx.pop_front();
    txHoldingEmpty = tx.empty();
    txAt = now + characterClocks();
}

void Condor::startReceive(uint64_t now) {
    if (rxAt || !powered() || loopback()) return;
    uint_fast16_t value = hostUartNone;
    if (irSelected()) {
        if (irHooks && irHooks->read && (!irHooks->pending || irHooks->pending(irHooks->context)))
            value = irHooks->read(irHooks->context);
    } else if (WantsInput() && hostRead && (!hostActive || hostActive(hostContext))) {
        value = hostRead(hostContext);
    }
    if (value == hostUartNone) return;
    rxShift = value;
    rxAt = now + characterClocks();
}

void Condor::advance(uint64_t now) {
    while (deadline() <= now) {
        const auto event = deadline();
        if (pllUntil == event) pllUntil = 0;
        if (txAt == event) {
            const auto value = std::exchange(txShift, hostUartNone);
            txAt = 0;
            if (loopback()) {
                if (rx.size() < fifoSize) rx.push_back(value);
                else rxError |= 0x20;
                timeoutAt = event + characterClocks() * 4;
            } else if (irSelected()) {
                if (irHooks && irHooks->write) irHooks->write(value, irHooks->context);
            } else if (hostWrite) {
                hostWrite(value, hostContext);
            }
            startTransmit(event);
            if (tx.size() <= fifoSize / 2) txInterrupt = true;
        }
        if (rxAt == event) {
            rxAt = 0;
            if (rx.size() < fifoSize) rx.push_back(rxShift);
            else rxError |= 0x20;
            rxShift = hostUartNone;
            rxTimeout = false;
            timeoutAt = event + characterClocks() * 4;
            startReceive(event);
        }
        if (timeoutAt == event) {
            timeoutAt = 0;
            rxTimeout = !rx.empty();
        }
    }
    updateInterrupt();
}

uint8_t Condor::modemStatus() const {
    if (irSelected()) return 0;
    if (loopback())
        return ((modemControl & 2) << 3) | ((modemControl & 1) << 5) |
               ((modemControl & 4) << 4) | ((modemControl & 8) << 4);
    return inputs;
}

uint8_t Condor::uartInterrupt() const {
    if ((uartMask & 4) && rxError) return 6;
    if ((uartMask & 1) && !rx.empty()) return 4;
    if ((uartMask & 2) && txHoldingEmpty) return 2;
    if ((uartMask & 8) && modemDelta) return 0;
    return 1;
}

uint8_t Condor::interrupts() const {
    return (uartInterrupt() != 1 ? 1 : 0) | (rx.size() >= fifoSize / 2 ? 2 : 0) |
           (rxTimeout ? 4 : 0) | (txInterrupt ? 8 : 0);
}

void Condor::updateInterrupt() {
    if (route == Route::condor)
        asic->externalInterrupt(1, powered() && (interrupts() & irqMask));
    else
        asic->mxUartInterrupt(route == Route::mxB, powered() && uartInterrupt() != 1);
}

bool Condor::dtrAsserted() const {
    return powered() && !irSelected() && !loopback() && (modemControl & (irqMask & 0x80 ? 4 : 1));
}

void Condor::countDtrEdge(bool old) {
    if (const bool current = dtrAsserted(); current != old) {
        if (current) ++dtrRises;
        else ++dtrDrops;
    }
}

uint8_t Condor::read(unsigned reg) {
    switch (reg) {
        case 0: case 8: {
            if (reg == 0 && (line & 0x80)) return divisor;
            if (rx.empty()) return 0;
            const auto value = rx.front();
            rx.pop_front();
            if (rx.empty()) {
                timeoutAt = 0;
                rxTimeout = false;
                rxError = 0;
            }
            updateInterrupt();
            return value;
        }
        case 1: return line & 0x80 ? divisor >> 8 : uartMask;
        case 2: {
            const auto reason = uartInterrupt();
            if (reason == 2) {
                txHoldingEmpty = false;
                updateInterrupt();
            }
            return reason;
        }
        case 3: return line;
        case 4: return modemControl;
        case 5: return (!rx.empty() ? 1 : 0) | (tx.empty() ? 0x20 : 0) |
                       (!txAt && tx.empty() ? 0x40 : 0) | (rxError ? 2 : 0);
        case 6: {
            const auto value = modemStatus() | std::exchange(modemDelta, 0);
            updateInterrupt();
            return value;
        }
        case 7: return scratch;
        case 9: return control;
        case 10: return parallelData & parallelDirection;
        case 11: return parallelDirection;
        case 12: return interrupts();
        case 13: return irqMask;
        case 14: return (rx.empty() ? 1 : 0) | (tx.size() == fifoSize ? 2 : 0) |
                        rxError | (pllUntil ? 0x40 : 0);
        default: return 0;
    }
}

void Condor::write(unsigned reg, uint8_t value) {
    const auto oldWired = mode(false);
    const auto oldIr = mode(true);
    const auto oldModem = modemStatus();
    const bool oldDtr = dtrAsserted();
    switch (reg) {
        case 0:
            if (line & 0x80) divisor = (divisor & 0xff00) | value;
            else enqueueTransmit(value);
            break;
        case 1:
            if (line & 0x80) divisor = (divisor & 0xff) | (value << 8);
            else {
                if ((value & 2) && !(uartMask & 2) && tx.empty()) txHoldingEmpty = true;
                uartMask = value & 0x0f;
            }
            break;
        case 2:
            if (value & 2) clearReceive();
            if (value & 4) clearTransmit();
            break;
        case 3: line = value; break;
        case 4: modemControl = value; break;
        case 7: scratch = value; break;
        case 8: enqueueTransmit(value); break;
        case 9:
            // The driver polls the PLL startup indication until it clears.
            if ((value & 0x40) && !(control & 0x40))
                pllUntil = asic->synchronizedClocks() + Asic9::oscillatorHz / 1000;
            else if (!(value & 0x40))
                pllUntil = 0;
            control = value & 0xfc;
            if (value & 1) clearTransmit();
            if (value & 2) clearReceive();
            if (!powered() || oldIr.receive != mode(true).receive) {
                clearTransmit();
                clearReceive();
            }
            break;
        case 10: parallelData = value; break;
        case 11: parallelDirection = value; break;
        case 13: irqMask = value; break;
        case 15:
            if (value & 1) txInterrupt = false;
            if (value & 2) rxTimeout = false;
            break;
        default: break;
    }
    countDtrEdge(oldDtr);
    if (oldWired.receive && !ReceiverEnabled()) ++disabled;
    const auto ir = mode(true);
    if (irHooks && irHooks->modeChanged &&
        (oldIr.receive != ir.receive || oldIr.baud != ir.baud || oldIr.format != ir.format))
        irHooks->modeChanged(irHooks->context);
    modemDelta |= ((oldModem ^ modemStatus()) >> 4) & 0x0b;
    updateInterrupt();
}

void Condor::configureMx(bool enabled, bool sir) {
    const auto oldWired = mode(false);
    const auto oldIr = mode(true);
    const bool oldDtr = dtrAsserted();
    if (mxEnabled && (!enabled || mxSir != sir)) {
        clearReceive();
        clearTransmit();
    }
    mxEnabled = enabled;
    mxSir = sir;
    countDtrEdge(oldDtr);
    if (oldWired.receive && !ReceiverEnabled()) ++disabled;
    if (irHooks && irHooks->modeChanged && oldIr.receive != mode(true).receive)
        irHooks->modeChanged(irHooks->context);
    updateInterrupt();
}

void MxUarts::connect(Asic9& chip) {
    wired.route = Condor::Route::mxB;
    infrared.route = Condor::Route::mxA;
    wired.reset(chip);
    infrared.reset(chip);
    chip.connectExpansionIo(this);
}

uint8_t MxUarts::read(unsigned reg) {
    return (reg < 8 ? infrared : wired).read(reg & 7);
}

void MxUarts::write(unsigned reg, uint8_t value) {
    (reg < 8 ? infrared : wired).write(reg & 7, value);
}

uint64_t MxUarts::deadline() const {
    return std::min(wired.deadline(), infrared.deadline());
}

void MxUarts::advance(uint64_t now) {
    wired.advance(now);
    infrared.advance(now);
}

void MxUarts::configureMx(uint16_t extra, uint8_t mode) {
    wired.configureMx(extra & 0x4000, false);
    infrared.configureMx(extra & 0x2000, mode & 0x02);
}

}
