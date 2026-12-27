#include "newton_voyager.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <numeric>

#include "CPU.h"
#include "newton_image.h"
#include "arm710_cost.h"
#include "arm920_state.h"
#include "machine_state_archive.h"
#include "CPCrc.h"
#include "CPEndian.h"
#include "RAM.h"
#include "ROM.h"
#include "mem.h"
#include "mem_open_bus.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "xscale_cost.h"

namespace {
constexpr uint32_t romSize = 8u << 20;
constexpr uint32_t ramBase = 0x04000000;
constexpr uint32_t bankControl = 0x241000;
constexpr uint32_t miltonPower = 0x110000, miltonMode = 0x110400;
constexpr uint32_t rtcSource = 0x4;
constexpr uint32_t gpioSource = 0x01000000, keyboardSource = 0x00080000;
constexpr uint32_t keynesSource = 0x8000, adcDmaSource = 0x800, adcChannel = 0x10;
constexpr uint32_t tabletTickSource = 0x10000000;

constexpr uint32_t powerPin = 1, adapterPin = 2, lidPin = 4, chargerPin = 0x80;
constexpr uint32_t contrastAddress = 0x20000000;
constexpr uint32_t cardSocketBase = 0x30000000, cardControlBase = 0x3c000000;
constexpr uint32_t cardSpan = 0x10000000, cardChange = 0xc, cardRequest = 0x400;
constexpr uint32_t cardInterrupt = 0x02000000, cardFastInterrupt = 0x10000;
constexpr unsigned audioChannel = 5;
constexpr uint32_t audioDmaEnable = 1u << audioChannel, audioInterrupt = 0x80u << audioChannel;

uint32_t busValue(uint_fast8_t size, const void* data) {
    if (size == 1) return *static_cast<const uint8_t*>(data);
    if (size == 2) {
        uint16_t value;
        std::memcpy(&value, data, sizeof(value));
        return value;
    }
    uint32_t value;
    std::memcpy(&value, data, sizeof(value));
    return value;
}

void setBusValue(uint_fast8_t size, void* data, uint32_t value) {
    if (size == 1) {
        *static_cast<uint8_t*>(data) = uint8_t(value);
    } else if (size == 2) {
        const uint16_t half = uint16_t(value);
        std::memcpy(data, &half, sizeof(half));
    } else {
        std::memcpy(data, &value, sizeof(value));
    }
}

constexpr uint32_t mp2000ClockHz = 160'000'000;
constexpr uint32_t mp2100ClockHz = 162'000'000;
constexpr uint32_t cardHz = 20'000'000;

// Reduce the ratio first and split the clock count to avoid overflowing.
template <uint32_t inputHz, uint32_t outputHz>
uint64_t scaleVoyagerClocks(uint64_t clocks) {
    constexpr auto divisor = std::gcd(inputHz, outputHz);
    constexpr auto denominator = inputHz / divisor;
    constexpr auto numerator = outputHz / divisor;
    return clocks / denominator * numerator + clocks % denominator * numerator / denominator;
}

template <uint32_t outputHz>
uint64_t scaleVoyagerClocks(uint64_t clocks, uint32_t coreHz) {
    if (coreHz == mp2000ClockHz) return scaleVoyagerClocks<mp2000ClockHz, outputHz>(clocks);
    if (coreHz == mp2100ClockHz) return scaleVoyagerClocks<mp2100ClockHz, outputHz>(clocks);
    return scaleVoyagerClocks<NewtonVoyager::cpuHz, outputHz>(clocks);
}

constexpr uint64_t tabletPeriod(uint32_t hz) {
    return (uint64_t(0x2d32) * hz + NewtonVoyager::tickHz - 1) / NewtonVoyager::tickHz;
}

bool crossed(uint32_t from, uint64_t elapsed, uint32_t target) {
    const uint32_t distance = target - from;
    return elapsed && (distance ? elapsed >= distance : elapsed > UINT32_MAX);
}
}

const std::array<uint32_t, 52> NewtonVoyager::latches{{
    0x001000, 0x001800, 0x001c00, 0x002000, 0x002400, 0x002800, // DRAM controller and bank sizing
    0x040000, 0x041000, 0x041800, 0x043000, 0x043800, 0x04a400, 0x04a800, 0x04ac00, 0x04b400,
    0x08fc00, 0x098800, // DMA channel assignment and control
    miltonPower, miltonMode, 0x111000, 0x111400, // Milton and power sequencer
    0x180400, 0x181c00, 0x182000,
    0x184000, 0x184400, 0x184800, 0x184c00, 0x185000,
    0x18cc00, 0x18d000, 0x18d400, 0x18d800, 0x18dc00, 0x18e000, 0x18e400, 0x18e800,
    0x1f2800,
    0x240000, 0x240800, 0x241800, 0x242400, 0x243000, 0x246000, 0x247000,
    0x280000, 0x280400, 0x280800, 0x280c00, 0x281000, 0x281400, 0x281800,
}};

NewtonVoyager::NewtonVoyager(DeviceType5 device)
    : device(device), coreHz(device == deviceTypeNewtonMp2100 ? mp2100ClockHz :
                            device == deviceTypeNewtonMp2000 ? mp2000ClockHz : cpuHz),
      flash((device == deviceTypeEmate300 ? 1u : 2u) << 20, 0xffff) {
    setSerialMemory(nullptr, nullptr);
}

void NewtonVoyager::setSerialMemory(SerialMemory callback, void* context) {
    serialMemory = callback;
    serialContext = context;
    hermesPort.board = this;
    for (unsigned i = 0; i < serialPorts.size(); ++i) {
        serialPorts[i].board = this;
        serialPorts[i].index = i;
    }
}

void NewtonVoyager::replaceWith(NewtonVoyager&& board) {
    for (auto& port : serialPorts) port.Detach();
    const auto hooks = hermesPort.hooks;
    const auto setting = keynes.powerSetting();
    const auto headphones = keynes.headphonesInserted();
    const auto volume = keynes.volumeSetting();
    const auto output = pcmOutput;
    auto* outputContext = pcmContext;
    if (pcmInput && pcmInput->disarm) pcmInput->disarm(pcmInput->context);
    const auto memory = serialMemory;
    auto* context = serialContext;
    if (hooks.replaced) hooks.replaced(hooks.context);
    *this = std::move(board);
    hermesPort.hooks = hooks;
    setSerialMemory(memory, context);
    setPcmOutput(output, outputContext);
    keynes.setBattery(setting);
    keynes.setHeadphones(headphones);
    keynes.setVolume(volume);
    keynes.setChargingOutput((gpioOutput & chargerPin) != 0);
}

bool NewtonVoyager::SerialPort::Attach(Read receive, Write transmit, Active waiting,
                                      Detached replaced, void* opaque) {
    if (context) return false;
    read = receive;
    write = transmit;
    active = waiting;
    detached = replaced;
    context = opaque;
    return true;
}

void NewtonVoyager::SerialPort::Detach() {
    const auto callback = detached;
    auto* opaque = context;
    read = nullptr;
    write = nullptr;
    active = nullptr;
    detached = nullptr;
    context = nullptr;
    inputs = 0;
    nextRx = 0;
    if (callback) callback(opaque);
}

bool NewtonVoyager::SerialPort::ReceiverEnabled() const {
    return (board->serialRegisters[index][8] & 0x40) != 0;
}

void NewtonVoyager::SerialPort::Kick() {
    const auto& ir = board->hermesPort;
    const bool waiting = index ? (board->gpioOutput & hermesDataPin) && ir.hooks.pending &&
                                 ir.hooks.pending(ir.hooks.context)
                               : active && active(context);
    if (!nextRx && WantsInput() && waiting)
        nextRx = board->lastClock + period();
}

HostUartMode NewtonVoyager::SerialPort::Mode() const {
    const auto& regs = board->serialRegisters[index];
    const uint32_t divider = (uint32_t(regs[20]) << 8) | regs[21];
    const uint32_t baud = index == 1 ? tickHz / (16 * (1 + board->hermesRegisters[8] +
                                                            16 * board->hermesRegisters[9]))
                                    : (regs[3] & 4) ? 57600 : tickHz / (32 * (divider + 1));
    return {baud, regs[2], ReceiverEnabled(), (regs[9] & 0x20) != 0};
}

uint32_t NewtonVoyager::SerialPort::period() const {
    const auto mode = Mode();
    return (board->coreHz * 10 + mode.baud - 1) / mode.baud;
}

bool NewtonVoyager::SerialPort::Rts() const {
    return (board->serialRegisters[index][10] & 2) != 0;
}

uint64_t NewtonVoyager::HermesPort::Time() {
    const auto hz = board->coreHz;
    return board->lastClock / hz * 1'000'000'000 + board->lastClock % hz * 1'000'000'000 / hz;
}

bool NewtonVoyager::HermesPort::SetHooks(const SerialHostHooks* newHooks) {
    if (newHooks && hooks.context) return false;
    hooks = newHooks ? *newHooks : SerialHostHooks{};
    if (!newHooks) board->serialPorts[1].nextRx = 0;
    return true;
}

bool NewtonVoyager::HermesPort::PowerEnabled() { return (board->gpioOutput & hermesDataPin) != 0; }

bool NewtonVoyager::HermesPort::ReceiveEnabled() { return board->serialPorts[1].ReceiverEnabled(); }

HostUartMode NewtonVoyager::HermesPort::Mode() {
    auto mode = board->serialPorts[1].Mode();
    mode.format |= uint32_t(board->hermesRegisters[2]) << 8;
    return mode;
}

void NewtonVoyager::HermesPort::Kick() { board->serialPorts[1].Kick(); }

uint8_t NewtonVoyager::serialStatus(unsigned index) const {
    const auto& port = serialPorts[index];
    return (port.txFull ? 0 : 0x80) | (port.rxFull ? 0x40 : 0) |
           (port.events & 0x20) | ((port.inputs & hostUartCts) ? 0 : 0x10) |
           ((port.inputs & hostUartDsr) ? 8 : 0) |
           ((port.inputs & hostUartDcd) ? 0 : 1);
}

uint8_t NewtonVoyager::uartRegister(unsigned index, unsigned reg, bool write, uint8_t value, uint64_t clocks) {
    auto& port = serialPorts[index];
    auto& regs = serialRegisters[index];
    if (write) {
        if (reg == 8 && port.ReceiverEnabled() && !(value & 0x40)) {
            ++port.disables;
            port.nextRx = port.idle = 0;
        }
        if (reg == 15) port.events &= ~value;
        else if (reg == 24) {
            port.sent = value;
            port.opticalTx = index && (gpioOutput & hermesDataPin);
            if (index && !port.opticalTx) hermesRegisters[value >> 4] = value & 15;
            port.txFull = true;
            port.nextTx = clocks + port.period();
        } else regs[reg] = value;
        port.Kick();
        return 0;
    }
    if (reg == 16) return port.events;
    if (reg == 17) return serialStatus(index);
    if (reg == 18) return port.txFull ? 0 : 1;
    if (reg == 28) {
        port.rxFull = false;
        port.Kick();
        return port.received;
    }
    return regs[reg];
}

void NewtonVoyager::serialDmaByte(unsigned channel, uint8_t& value, bool toMemory) {
    // The current address wraps to the buffer base; the remaining byte count does not.
    auto* regs = dmaRegisters.data() + 8 * channel;
    auto& address = regs[1];
    auto& count = regs[4];
    auto& beforeWrap = regs[5];
    if (!count || !serialMemory) return;
    value = serialMemory(serialContext, address, toMemory, value);
    ++address;
    if (beforeWrap && !--beforeWrap) address = regs[0];
    --count;
    auto& status = serialDmaStatus[channel];
    if (!count) {
        dmaEnabled &= ~(1u << channel);
        status |= 2;
    } else if (toMemory && regs[6] && !--regs[6]) {
        status |= 4;
    }
}

bool NewtonVoyager::receiveDma(unsigned index) const {
    const unsigned channel = 2 * index;
    return (dmaEnabled & (1u << channel)) && (serialRegisters[index][8] & 0x20) &&
           !(dmaRegisters[8 * channel + 3] & 0x40);
}

void NewtonVoyager::stepSerial(uint64_t clocks) {
    for (unsigned index = 0; index < serialPorts.size(); ++index) {
        auto& port = serialPorts[index];
        // UART 0 uses RX 0/TX 1. Hermes switches channel 2 between receive and transmit.
        const unsigned receiveChannel = 2 * index, transmitChannel = index ? 2 : 1;
        const bool heldByte = port.rxFull && receiveDma(index) && dmaRegisters[8 * receiveChannel + 4];
        if (!heldByte && !port.nextRx && !port.nextTx && !port.idle &&
            !(dmaEnabled & (1u << transmitChannel))) continue;
        const auto period = port.period();
        const auto& regs = serialRegisters[index];
        if (heldByte) {
            // The byte came in while the guest had the channel off to move its buffer.
            serialDmaByte(receiveChannel, port.received, true);
            port.rxFull = false;
            port.Kick();
        }
        if ((dmaEnabled & (1u << transmitChannel)) && (dmaRegisters[8 * transmitChannel + 3] & 0x40) &&
            dmaRegisters[8 * transmitChannel + 4] &&
            (regs[9] & 1) && !port.txFull) {
            serialDmaByte(transmitChannel, port.sent, false);
            port.opticalTx = index && (gpioOutput & hermesDataPin);
            port.txFull = true;
            port.nextTx = clocks + period;
        }
        if (port.nextTx && clocks >= port.nextTx) {
            if (index) {
                if (port.opticalTx && hermesPort.hooks.write)
                    hermesPort.hooks.write(port.sent, hermesPort.hooks.context);
            } else if (port.write) port.write(port.sent, port.context);
            port.txFull = false;
            port.nextTx = 0;
        }
        if (port.nextRx && clocks >= port.nextRx) {
            port.nextRx = 0;
            if (port.ReceiverEnabled()) {
                const auto& hook = hermesPort.hooks;
                auto received = index ? ((gpioOutput & hermesDataPin) && hook.read ? hook.read(hook.context) : hostUartNone)
                                      : port.read ? port.read(port.context) : hostUartNone;
                if (received <= 0xff) {
                    uint8_t byte = received;
                    if (receiveDma(index)) {
                        serialDmaByte(receiveChannel, byte, true);
                    } else {
                        port.received = byte;
                        port.rxFull = true;
                    }
                    port.idle = clocks + period * 4;
                }
            }
            port.Kick();
        }
        if (port.idle && clocks >= port.idle) {
            port.idle = 0;
            port.events |= 0x20;
        }
    }
}

uint64_t NewtonVoyager::ticks(uint64_t clocks) const {
    // Avoid overflow for long-running sessions while keeping the fractional phase.
    return tickValue + scaleVoyagerClocks<tickHz>(clocks - tickOrigin, coreHz);
}

uint32_t NewtonVoyager::rtc(uint64_t clocks) const {
    return rtcValue + uint32_t((clocks - rtcOrigin) / coreHz);
}

void NewtonVoyager::advance(uint64_t clocks) {
    const auto before = ticks(lastClock), after = ticks(clocks);
    for (size_t i = 0; i < timerMatches.size(); ++i) {
        if (timerMatches[i].armed && crossed(uint32_t(before), after - before, timerMatches[i].value))
            pending |= 0x10u << i;
    }
    if (rtcMatch.armed && !(pending & rtcSource)) {
        const auto before = (lastClock - rtcOrigin) / coreHz;
        const auto after = (clocks - rtcOrigin) / coreHz;
        if (crossed(rtcValue + uint32_t(before), after - before, rtcMatch.value)) pending |= rtcSource;
    }
    // The LCD AC modulation tick clocks tablet conversions independently from timer matches.
    if ((interruptMask & tabletTickSource) && !(pending & tabletTickSource) && lcd.active() &&
        clocks / tabletPeriod(coreHz) != lastClock / tabletPeriod(coreHz))
        pending |= tabletTickSource;
    lastClock = clocks;
    if (lidPowerUntil && clocks >= lidPowerUntil) {
        lidPowerUntil = 0;
        if (!powerKey) gpioPending |= powerPin;
    }
    stepAdc(clocks);
    stepAudio(clocks);
    for (auto& socket : sockets) {
        if (socket.card.media() == NewtonPcCard::Type::modem ||
            socket.card.media() == NewtonPcCard::Type::ethernet)
            socket.card.advance(scaleVoyagerClocks<cardHz>(clocks, coreHz), socket.powered(), false);
        socket.updateEthernetRequest();
    }
    stepSerial(clocks);
}

uint64_t NewtonVoyager::nextEventClock() const {
    uint64_t next = UINT64_MAX;
    uint64_t phase = UINT64_MAX;
    uint32_t tick = 0;
    for (size_t i = 0; i < timerMatches.size(); ++i) {
        if (!timerMatches[i].armed || (pending & (0x10u << i))) continue;
        if (phase == UINT64_MAX) {
            phase = ((lastClock - tickOrigin) % coreHz) * tickHz % coreHz;
            tick = uint32_t(ticks(lastClock));
        }
        uint64_t distance = timerMatches[i].value - tick;
        if (!distance) distance = uint64_t(1) << 32;
        next = std::min(next, lastClock + (distance * coreHz - phase + tickHz - 1) / tickHz);
    }
    if (rtcMatch.armed && !(pending & rtcSource)) {
        uint64_t distance = rtcMatch.value - rtc(lastClock);
        if (!distance) distance = uint64_t(1) << 32;
        next = std::min(next, lastClock + distance * coreHz - (lastClock - rtcOrigin) % coreHz);
    }
    if (lcd.active() && (interruptMask & tabletTickSource) && !(pending & tabletTickSource))
        next = std::min(next, lastClock + tabletPeriod(coreHz) - lastClock % tabletPeriod(coreHz));
    if (dmaEnabled & adcChannel) next = std::min(next, keynes.nextSampleClock());
    if (lidPowerUntil) next = std::min(next, lidPowerUntil);
    if (audio.clock) next = std::min(next, audio.clock);
    for (const auto& socket : sockets) {
        const auto deadline = socket.card.nextEventClock();
        if (deadline < UINT64_MAX / coreHz) {
            const auto clock = (deadline * coreHz + cardHz - 1) / cardHz;
            next = std::min(next, clock);
        }
    }
    for (unsigned i = 0; i < serialPorts.size(); ++i) {
        const auto& port = serialPorts[i];
        if (port.nextTx) next = std::min(next, port.nextTx);
        if (port.nextRx) next = std::min(next, port.nextRx);
        if (port.idle) next = std::min(next, port.idle);
        const unsigned channel = i ? 2 : 1;
        if (!port.txFull && (dmaEnabled & (1u << channel)) && (dmaRegisters[8 * channel + 3] & 0x40) &&
            dmaRegisters[8 * channel + 4] && (serialRegisters[i][9] & 1))
            next = std::min(next, lastClock + 1);
        if (port.rxFull && receiveDma(i) && dmaRegisters[16 * i + 4]) next = std::min(next, lastClock + 1);
    }
    return next;
}

uint32_t NewtonVoyager::liveInterrupts() const {
    uint32_t sources = 0;
    for (unsigned i = 0; i < serialPorts.size(); ++i) {
        if (((serialStatus(i) & 0xe0) | serialPorts[i].events) & serialRegisters[i][12])
            sources |= 0x20000u << i;
    }
    for (unsigned channel = 0; channel < serialDmaStatus.size(); ++channel)
        if (serialDmaStatus[channel] & dmaRegisters[(0x090000 - 0x080000) / 0x400 + 4 * channel])
            sources |= 0x80u << channel;
    if (audioStatus & dmaRegisters[(0x095000 - 0x080000) / 0x400]) sources |= audioInterrupt;
    for (const auto& socket : sockets) {
        const auto active = socket.interruptStatus() & socket.registers[1];
        const auto promote = socket.registers[0x0c00 / 0x400];
        if (active & ~promote) sources |= cardInterrupt;
        if (active & promote) sources |= cardFastInterrupt;
    }
    return pending | sources | ((gpioPending & gpioMask) ? gpioSource : 0) |
           ((!keyboardRx.empty() && (serialRegisters[2][12] & 0x40)) ? keyboardSource : 0) |
           (keynes.interrupt() ? keynesSource : 0);
}

bool NewtonVoyager::irq() const { return (liveInterrupts() & interruptMask & ~fiqSelect) != 0; }
bool NewtonVoyager::fiq() const { return (liveInterrupts() & interruptMask & fiqSelect) != 0; }

void NewtonVoyager::setKey(uint8_t scan, bool down) {
    if (scan == 0x7f) {
        setPowerKey(down);
        return;
    }
    if (scan < 128 && keyboardRx.size() < 64) keyboardRx.push_back(scan | (down ? 0x80 : 0));
}

void NewtonVoyager::setLid(bool closed) {
    if (lidClosed == closed) return;
    gpioPending |= lidPin;
    lidClosed = closed;
    // The latch acts like a short Power key press when it changes the power state.
    if (lcd.active() == closed) {
        if (!powerPressed()) gpioPending |= powerPin;
        lidPowerUntil = lastClock + coreHz / 8;
    }
}

void NewtonVoyager::setPowerKey(bool pressed) {
    const bool before = powerPressed();
    powerKey = pressed;
    if (powerPressed() != before) gpioPending |= powerPin;
}

void NewtonVoyager::setBattery(BatteryPower setting) {
    if (keynes.powerSetting().ExternalPower() != setting.ExternalPower()) gpioPending |= adapterPin;
    keynes.setBattery(setting);
}

bool NewtonVoyager::insertCard(NewtonPcCard::Type type, std::vector<uint8_t> bytes, bool locked, unsigned index) {
    if (index >= (device == deviceTypeEmate300 ? 1u : 2u)) return false;
    auto& socket = sockets[index];
    if (!socket.card.insert(type, std::move(bytes), locked)) return false;
    socket.pending |= cardChange;
    return true;
}

bool NewtonVoyager::ejectCard(unsigned index) {
    if (index >= (device == deviceTypeEmate300 ? 1u : 2u)) return false;
    auto& socket = sockets[index];
    if (!socket.card.present()) return false;
    socket.card.eject();
    socket.pending |= cardChange;
    return true;
}

bool NewtonVoyager::reinsertCard(unsigned index) {
    if (index >= (device == deviceTypeEmate300 ? 1u : 2u)) return false;
    auto& socket = sockets[index];
    if (!socket.card.reinsert()) return false;
    socket.pending |= cardChange;
    return true;
}

uint32_t NewtonVoyager::Socket::interruptStatus() const {
    return pending | ((card.media() == NewtonPcCard::Type::modem && card.irq()) ? cardRequest : 0);
}

void NewtonVoyager::Socket::updateEthernetRequest() {
    if (card.media() != NewtonPcCard::Type::ethernet) return;
    const bool asserted = card.irq();
    if (ethernetRequest == asserted) return;
    // IREQ is active low. Bradley latches enabled transitions until the guest acknowledges them.
    pending |= registers[(asserted ? 0x1400 : 0x1000) / 0x400] & cardRequest;
    ethernetRequest = asserted;
}

bool NewtonVoyager::cardAccess(uint32_t address, uint_fast8_t size, bool write, void* data) {
    const auto index = (address - cardSocketBase) / cardSpan;
    if (index >= (device == deviceTypeEmate300 ? 1u : 2u)) return false;
    address -= index * cardSpan;
    auto& socket = sockets[index];
    auto& card = socket.card;
    auto& bradley = socket.registers;
    auto& cardPending = socket.pending;
    if (address >= cardControlBase) {
        const auto offset = address - cardControlBase;
        if (size != 4 || (offset & 0x3ff) || offset / 0x400 >= bradley.size()) return false;
        const auto value = write ? busValue(size, data) : 0;
        switch (offset) {
            case 0:
                if (!write) setBusValue(size, data, socket.interruptStatus());
                return true;
            case 0x800:
                if (write) cardPending &= ~value;
                else setBusValue(size, data, 0);
                return true;
            case 0x1c00: {
                const auto pins = card.status(socket.powered());
                const auto status = !card.present() ? cardChange :
                    0x33u | ((pins & 4) ? 0x400u : 0u) | ((pins & 0x20) ? 0x200u : 0u);
                if (!write) setBusValue(size, data, status);
                return true;
            }
            case 0x4400:
                if (!write) setBusValue(size, data, 4);
                return true;
        }
        auto& reg = bradley[offset / 0x400];
        if (write) reg = value;
        else setBusValue(size, data, reg);
        return true;
    }
    const auto offset = address - cardSocketBase;
    const auto space = offset / NewtonPcCard::windowSize;
    constexpr std::array<uint32_t, 3> bases{
        NewtonPcCard::attributeBase, NewtonPcCard::commonBase + NewtonPcCard::windowSize,
        NewtonPcCard::commonBase,
    };
    if (space >= bases.size()) return false;
    // Bradley can move the second 16-bit card word onto the upper half of a CPU word.
    const bool secondWord = space == 2 && size == 4 && card.media() == NewtonPcCard::Type::flash5v &&
                            (bradley[0x2000 / 0x400] & 0x800);
    const auto accessed = card.access(bases[space] + offset % NewtonPcCard::windowSize, unsigned(size), write,
                                      static_cast<uint8_t*>(data), socket.powered(), false, secondWord);
    socket.updateEthernetRequest();
    return accessed;
}

void NewtonVoyager::AudioDma::schedule(uint32_t rate, uint32_t clockHz) {
    fraction += clockHz;
    clock += fraction / rate;
    fraction %= rate;
}

void NewtonVoyager::stepAudio(uint64_t clocks) {
    auto* regs = dmaRegisters.data() + 8 * audioChannel;
    auto& address = regs[1];
    auto& bytes = regs[5];
    const bool input = !(regs[3] & 0x40);
    auto& dma = audio;
    while (dma.clock && clocks >= dma.clock) {
        if (bytes < 2 || !serialMemory) {
            dmaEnabled &= ~audioDmaEnable;
            dma.clock = 0;
            break;
        }
        const auto rate = keynes.audioRate();
        if (input) {
            const uint16_t sample = pcmInput && pcmInput->pull
                ? uint16_t(pcmInput->pull(pcmInput->context, AudioInputRoute::analogIn, rate, 1)) : 0;
            serialMemory(serialContext, address, true, uint8_t(sample >> 8));
            serialMemory(serialContext, address + 1, true, uint8_t(sample));
        } else {
            const auto high = serialMemory(serialContext, address, false, 0);
            const auto low = serialMemory(serialContext, address + 1, false, 0);
            const uint32_t sample = uint16_t(keynes.outputSample(int16_t((uint16_t(high) << 8) | low)));
            if (pcmOutput) pcmOutput(pcmContext, sample | (sample << 16), rate);
        }
        address += 2;
        bytes -= 2;
        if (!bytes) {
            audioStatus |= 1;
            if (regs[3] & 0x20) {
                dmaEnabled &= ~audioDmaEnable;
                dma.clock = 0;
                break;
            }
            address = regs[0];
            bytes = regs[4];
        }
        dma.schedule(rate, coreHz);
    }
}

void NewtonVoyager::stepAdc(uint64_t clocks) {
    if (!(dmaEnabled & adcChannel) || !keynes.available(clocks) || !adcSampleWriter) return;
    // Channel four writes halfword conversions into its guest-programmed buffer.
    auto& count = dmaRegisters[(0x089400 - 0x080000) / 0x400];
    auto& position = dmaRegisters[(0x089800 - 0x080000) / 0x400];
    const auto address = dmaRegisters[(0x088400 - 0x080000) / 0x400];
    const unsigned samples = std::min(count / 2, keynes.count());
    for (unsigned i = 0; i < samples; ++i)
        adcSampleWriter(adcContext, address + position + 2 * i, keynes.sample(clocks));
    position += samples * 2;
    count -= samples * 2;
    if (count < 2) {
        dmaEnabled &= ~adcChannel;
        pending |= adcDmaSource;
    }
}

bool NewtonVoyager::access(uint32_t address, uint_fast8_t size, bool write, void* data, uint64_t clocks) {
    if (address < base || (size != 4 && size != 2 && size != 1)) return false;
    const uint32_t offset = (address - base) & ~3u;
    const uint32_t lane = address & 3u;
    if (lane + size > 4) return false;
    advance(clocks);

    uint32_t* latch = nullptr;
    if (offset >= 0x140000 && offset <= 0x143000 && (offset & 0x3ff) == 0) {
        latch = &lcd.reg(offset - 0x140000);
    } else if (keynes.select(offset)) {
        if (write) keynes.write(busValue(size, data), clocks);
        else setBusValue(size, data, keynes.response() >> (lane * 8));
        return true;
    } else if (offset >= 0x1c0000 && offset < 0x200000 && (offset & 0x3ff) == 0) {
        // BE-32 maps the four UART guest byte registers to lane three.
        const unsigned port = (offset - 0x1c0000) >> 16;
        const unsigned reg = (offset & 0xffff) / 0x400;
        if (port < serialPorts.size()) {
            if (write) uartRegister(port, reg, true, uint8_t(busValue(size, data)), clocks);
            else setBusValue(size, data, uartRegister(port, reg, false, 0, clocks));
            return true;
        }
        if (device == deviceTypeEmate300 && port == 2 && reg == 24 && write) {
            const uint8_t value = busValue(size, data);
            if (keyboardRx.size() < 64) {
                // Identification, reset and factory keyboard test responses.
                if (value == 0x72) keyboardRx.push_back(0x8d);
                if (value == 0x8e) keyboardRx.push_back(0x71);
                if (value == 0x44) keyboardRx.push_back(0xbb);
            }
            return true;
        }
        if (!write && reg == 17) {
            setBusValue(size, data, 0x80 | (port == 2 && !keyboardRx.empty() ? 0x40 : 0));
            return true;
        }
        if (!write && reg == 28 && port == 2) {
            setBusValue(size, data, keyboardRx.empty() ? 0 : keyboardRx.front());
            if (!keyboardRx.empty()) keyboardRx.pop_front();
            return true;
        }
        if (write) serialRegisters[port][reg] = uint8_t(busValue(size, data));
        else setBusValue(size, data, serialRegisters[port][reg]);
        return true;
    } else if (offset >= 0x080000 && offset < 0x098000 && (offset & 0x3ff) == 0 && offset != 0x08fc00) {
        if (offset >= 0x090000 && offset < 0x094000) {
            const auto channel = (offset - 0x090000) / 0x1000;
            const auto reg = (offset & 0xfff) / 0x400;
            if (reg == 1 || reg == 2) {
                if (write && reg == 2) serialDmaStatus[channel] &= ~busValue(size, data);
                if (!write) setBusValue(size, data, serialDmaStatus[channel]);
                return true;
            }
        }
        latch = &dmaRegisters[(offset - 0x080000) / 0x400];
    }
    if (offset == 0x095400 || offset == 0x095800) {
        if (write && offset == 0x095800) audioStatus &= ~busValue(size, data);
        if (!write) setBusValue(size, data, audioStatus);
        return true;
    }
    if (!latch) switch (offset) {
        case 0x240400:
        case 0x240800:
            if (write) {
                const auto bus = busValue(size, data) << (lane * 8);
                if (offset == 0x240400) cardAbortMask |= bus;
                else cardAbortMask &= ~bus;
            } else setBusValue(size, data, cardAbortMask >> (lane * 8));
            return true;
        case 0x048000:
            if (!write) setBusValue(size, data, keynes.status(clocks) >> (lane * 8));
            return true;
        case 0x048800:
            if (!write) setBusValue(size, data, keynes.sample(clocks) >> (lane * 8));
            return true;
        case 0x04a000:
            if (!write) setBusValue(size, data, (keynes.interrupt() ? 2u : 0u) >> (lane * 8));
            return true;
        case 0x048c00:
            if (!write) setBusValue(size, data, keynes.response() >> (lane * 8));
            return true;
        case 0x098000:
        case 0x098400:
            if (write && offset == 0x098000) {
                dmaEnabled |= busValue(size, data);
                if ((dmaEnabled & audioDmaEnable) && !audio.clock) {
                    audio.clock = clocks;
                    audio.fraction = 0;
                    audio.schedule(keynes.audioRate(), coreHz);
                }
            }
            if (write && offset == 0x098400) {
                dmaEnabled &= ~busValue(size, data);
                if (!(dmaEnabled & audioDmaEnable)) audio.clock = 0;
            }
            if (!write) setBusValue(size, data, dmaEnabled);
            return true;
        case 0x18c000:
            if (!write) setBusValue(size, data, gpioPending >> (lane * 8));
            return true;
        case 0x18c400: latch = &gpioMask; break;
        case 0x18c800:
            if (write) gpioPending &= ~(busValue(size, data) << (lane * 8));
            return true;
        case 0x18d400:
            if (!write) {
                const uint32_t inputs = (powerPressed() ? 0u : powerPin) |
                                        (keynes.powerSetting().ExternalPower() ? 0u : adapterPin) |
                                        (lidClosed ? 0u : lidPin);
                setBusValue(size, data, inputs >> (lane * 8));
                return true;
            }
            return true;
        case 0x18ec00: {
            if (!write) setBusValue(size, data, gpioOutput >> (8 * lane));
            else {
                const uint32_t mask = size == 4 ? UINT32_MAX : ((1u << (size * 8)) - 1) << (lane * 8);
                const auto before = gpioOutput;
                gpioOutput = (gpioOutput & ~mask) | ((busValue(size, data) << (lane * 8)) & mask);
                keynes.setChargingOutput((gpioOutput & chargerPin) != 0);
                if ((before ^ gpioOutput) & hermesDataPin) {
                    if (hermesPort.hooks.modeChanged) hermesPort.hooks.modeChanged(hermesPort.hooks.context);
                    serialPorts[1].Kick();
                }
            }
            return true;
        }
        case 0x181000: // RTC seconds and alarm
            if (write && size == 4) {
                rtcValue = busValue(size, data);
                rtcOrigin = clocks;
            } else if (!write) setBusValue(size, data, rtc(clocks) >> (lane * 8));
            return size == 4 || !write;
        case 0x181400:
            latch = &rtcMatch.value;
            if (write) rtcMatch.armed = true;
            break;
        case 0x181800:
            if (write && size == 4) {
                tickValue = busValue(size, data);
                tickOrigin = clocks;
            } else if (!write) setBusValue(size, data, uint32_t(ticks(clocks)) >> (lane * 8));
            return size == 4 || !write;
        case 0x182400:
        case 0x182800:
        case 0x182c00: {
            auto& match = timerMatches[(offset - 0x182400) / 0x400];
            if (write) match.armed = true;
            latch = &match.value;
            break;
        }
        case 0x183000: // Software set and acknowledge are separate addresses.
        case 0x183800:
            if (write) {
                const uint32_t value = busValue(size, data) << (lane * 8);
                if (offset == 0x183000) pending |= value;
                else pending &= ~value;
            } else setBusValue(size, data, liveInterrupts() >> (lane * 8));
            return true;
        case 0x183400: latch = &interruptMask; break;
        case 0x183c00: latch = &fiqSelect; break;
        case bankControl: latch = &flashBusControl; break;
        case 0x283000:
        case 0x283400:
            latch = &busControl[(offset - 0x283000) / 0x400];
            break;
        default: {
            const auto found = std::lower_bound(latches.begin(), latches.end(), offset);
            if (found == latches.end() || *found != offset) return false;
            latch = &registers[found - latches.begin()];
            break;
        }
    }
    if (write) {
        const uint32_t mask = (size == 4 ? UINT32_MAX : ((1u << (size * 8)) - 1)) << (lane * 8);
        *latch = (*latch & ~mask) | (busValue(size, data) << (lane * 8));
    } else setBusValue(size, data, *latch >> (lane * 8));
    return true;
}

bool NewtonVoyager::accessFlash(uint32_t address, uint_fast8_t size, bool write, void* data) {
    if (address < flashBase || address - flashBase >= flashWindow ||
        (size != 1 && size != 2 && size != 4) || (address & 3u) + size > 4) return false;
    const auto offset = address - flashBase;
    const auto index = offset / 4;
    const unsigned byte = offset & 3u;
    const bool paired = device != deviceTypeEmate300;
    if (write) {
        const auto value = busValue(size, data) << (byte * 8);
        if (byte < 2) writeFlash(paired ? 1 : 0, index, uint16_t(value));
        if (paired && byte + size > 2) writeFlash(0, index, uint16_t(value >> 16));
        return true;
    }

    uint32_t value;
    const uint32_t width = flashBusControl & 0x700;
    if ((paired && (width == 0x300 || width == 0x200)) ||
        (!paired && width == 0x300 && flashLanes[0].read == FlashRead::array)) {
        const unsigned lane = paired && width == 0x300 ? 1 : 0;
        value = index < (1u << 19) ? uint32_t(readFlash(lane, 2 * index)) << 16 |
                                           readFlash(lane, 2 * index + 1) : 0xffffffff;
    } else {
        const auto upper = paired ? readFlash(0, index) : 0xffffu;
        value = (uint32_t(upper) << 16) | readFlash(paired ? 1 : 0, index);
    }
    setBusValue(size, data, value >> (byte * 8));
    return true;
}

uint16_t NewtonVoyager::readFlash(unsigned lane, uint32_t index) const {
    switch (flashLanes[lane].read) {
        case FlashRead::array: return flash[device == deviceTypeEmate300 ? index : 2 * index + lane];
        case FlashRead::id: return (index & 1) ? 0x66a0 : 0x0089;
        case FlashRead::status: return 0x0080;
        case FlashRead::extendedStatus: return 0x0082;
    }
    return 0xffff;
}

void NewtonVoyager::writeFlash(unsigned lane, uint32_t index, uint16_t value) {
    const bool paired = device != deviceTypeEmate300;
    const auto command = uint8_t(value);
    auto& protocol = flashLanes[lane];
    const auto position = [&](uint32_t address) { return paired ? 2 * address + lane : address; };
    const auto programWord = [&](uint32_t address, uint16_t bits) { flash[position(address)] &= bits; };
    switch (protocol.command) {
        case FlashCommand::loadLength:
            protocol.remaining = unsigned(command) + 1;
            protocol.command = FlashCommand::loadConfirm;
            return;
        case FlashCommand::loadConfirm:
            protocol.command = command == 0 ? FlashCommand::loadData : FlashCommand::idle;
            return;
        case FlashCommand::loadData:
            if (!protocol.remaining || protocol.flashWords >= protocol.pageBuffer.size()) {
                protocol.command = FlashCommand::idle;
                return;
            }
            protocol.pageBuffer[protocol.flashWords++] = {index, value};
            if (--protocol.remaining == 0) protocol.command = FlashCommand::idle;
            return;
        case FlashCommand::writeLength:
            protocol.remaining = unsigned(command) + 1;
            protocol.command = FlashCommand::writeConfirm;
            return;
        case FlashCommand::writeConfirm:
            if (command == 0 && protocol.remaining == protocol.flashWords) {
                for (unsigned i = 0; i < protocol.flashWords; ++i) programWord(protocol.pageBuffer[i].index, protocol.pageBuffer[i].data);
            }
            protocol.flashWords = 0;
            protocol.command = FlashCommand::idle;
            protocol.read = FlashRead::status;
            return;
        case FlashCommand::erase:
            if (command == 0xd0) {
                constexpr unsigned blockWords = (64u << 10) / sizeof(uint16_t);
                const auto first = index & ~(blockWords - 1);
                for (unsigned i = 0; i < blockWords; ++i) flash[position(first + i)] = 0xffff;
            }
            protocol.command = FlashCommand::idle;
            protocol.read = FlashRead::status;
            return;
        case FlashCommand::program:
            programWord(index, value);
            protocol.command = FlashCommand::idle;
            protocol.read = FlashRead::status;
            return;
        case FlashCommand::unlock:
            protocol.command = FlashCommand::idle;
            protocol.read = FlashRead::status;
            return;
        case FlashCommand::idle: break;
    }
    switch (command) {
        case 0xff: protocol.read = FlashRead::array; break;
        case 0x90: protocol.read = FlashRead::id; break;
        case 0x50:
        case 0x70: protocol.read = FlashRead::status; break;
        case 0x71: protocol.read = FlashRead::extendedStatus; break;
        case 0xe0: protocol.flashWords = 0; protocol.command = FlashCommand::loadLength; break;
        case 0x0c: protocol.command = FlashCommand::writeLength; break;
        case 0x10:
        case 0x40: protocol.command = FlashCommand::program; break;
        case 0x20: protocol.command = FlashCommand::erase; break;
        case 0x97: protocol.command = FlashCommand::unlock; break;
        default: break;
    }
}

std::unique_ptr<NewtonVoyagerMachine> NewtonVoyagerMachine::create(std::vector<uint8_t> image, DeviceType5 device) {
    if (image.size() != romSize || !newtonImage::RunsVoyager(device)) return {};
    const bool emate = device == deviceTypeEmate300;
    const uint32_t ramSize = (device == deviceTypeNewtonMp2100 ? 4u : 1u) << 20;
    auto machine = std::unique_ptr<NewtonVoyagerMachine>(new NewtonVoyagerMachine(device));
    // The core stores instruction words in little-endian order and applies CP15 BE-32 to subwords.
    for (size_t i = 0; i < image.size(); i += 4) std::reverse(image.begin() + i, image.begin() + i + 4);
    auto& m = *machine;
    m.romCrc = crc::CRC32(image.data(), image.size());
    m.romBytes = std::move(image);
    if (!memoryBufferAllocate(&m.dram, ramSize)) return {};
    m.mem = memInit();
    m.rom = romInit(m.mem, 0, m.romBytes.data(), romSize);
    m.ram = ramInit(m.mem, nullptr, ramBase, ramSize, &m.dram, true);
    if (!m.rom || !m.ram) return {};
    ramSetNoFramebuffer(m.ram);

    const uint32_t socketsSpan = cardSpan * (emate ? 1 : 2);
    if (!memRegionAdd(m.mem, romSize, romSize, romMirror, &m) ||
        !memRegionAddOpenBus(m.mem, 2 * romSize, NewtonVoyager::flashBase - 2 * romSize) ||
        !memRegionAdd(m.mem, NewtonVoyager::flashBase, NewtonVoyager::flashWindow, boardAccess, &m) ||
        !memRegionAddOpenBus(m.mem, NewtonVoyager::flashBase + NewtonVoyager::flashWindow,
                            ramBase - NewtonVoyager::flashBase - NewtonVoyager::flashWindow) ||
        !memRegionAdd(m.mem, ramBase + ramSize, (8u << 20) - ramSize, dramMirror, &m) ||
        !memRegionAddOpenBus(m.mem, ramBase + (8u << 20), NewtonVoyager::base - ramBase - (8u << 20)) ||
        !memRegionAdd(m.mem, NewtonVoyager::base, 0x00400000, boardAccess, &m) ||
        !memRegionAdd(m.mem, cardSocketBase, socketsSpan, boardAccess, &m) ||
        !memRegionAddOpenBus(m.mem, 0x10000000, contrastAddress - 0x10000000) ||
        !memRegionAdd(m.mem, contrastAddress, 4, contrastAccess, &m) ||
        !memRegionAddOpenBus(m.mem, contrastAddress + 4, cardSocketBase - contrastAddress - 4) ||
        !memRegionAddOpenBus(m.mem, cardSocketBase + socketsSpan, 0x80000000 - cardSocketBase - socketsSpan)) return {};

    m.patches = initPatchDispatch();
    m.pace = std::make_unique<PacePatch>();
    m.systemState = createSystemState();
    m.cpu = cpuInit(0, m.mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1, emate ? arm7100CpuId : sa110CpuId, 0, m.patches,
                    m.pace.get(), m.systemState, emate ? ArmCpuModel::arm7100 : ArmCpuModel::sa110, false, {}, false);
    patchDispatchSetCpu(m.patches, m.cpu);
    if (!emate) cpuArm920SetMemoryCheck(m.cpu, [](void* context, uint32_t pa, uint32_t size, bool write) {
        auto& m = *static_cast<NewtonVoyagerMachine*>(context);
        const auto end = uint64_t(pa) + size;
        return (ramBase <= pa && end <= ramBase + (8u << 20)) ||
               (!write && NewtonVoyager::flashBase <= pa && end <= NewtonVoyager::flashBase + NewtonVoyager::flashWindow) ||
               memIsBufferRange(m.mem, pa, size, write);
    }, &m, false, true);
    if (!emate) cpuSetAbortLogLimit(m.cpu, true);
    m.voyager.setAdcMemory(adcSample, &m);
    m.voyager.setSerialMemory(serialByte, &m);
    cpuSetCostModel(m.cpu, true, uint8_t(emate ? cost::Core::arm710t : cost::Core::sa1100), true);
    return machine;
}

NewtonVoyagerMachine::~NewtonVoyagerMachine() {
    if (cpu) cpuArm920Destroy(cpu);
    if (patches) destroyPatchDispatch(patches);
    if (rom) romRelease(rom);
    std::free(ram);
    std::free(systemState);
    std::free(mem);
    if (dram.buffer) memoryBufferRelease(&dram);
}

uint32_t NewtonVoyagerMachine::pc() const { return cpuGetRegExternal(cpu, 15); }
uint32_t NewtonVoyagerMachine::cpsr() const { return cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR); }
uint64_t NewtonVoyagerMachine::clocks() const { return cpuCoreCycles(cpu); }

bool NewtonVoyagerMachine::readRamWord(uint32_t address, uint32_t& value) const {
    if ((address & 3) || address < ramBase || address - ramBase >= dram.size) return false;
    const auto* word = ramResolveAddress(ram, address, sizeof(value));
    if (!word) return false;
    std::memcpy(&value, word, sizeof(value));
    value = le32toh(value);
    return true;
}

uint32_t NewtonVoyagerMachine::step() {
    if (busStopped) return 0;
    const auto ran = cpuCycleAnyKind(cpu, 1);
    voyager.advance(clocks());
    updateIrq();
    return ran;
}

void NewtonVoyagerMachine::updateIrq() {
    if (irqRaised != voyager.irq()) {
        irqRaised = voyager.irq();
        cpuIrq(cpu, false, irqRaised);
    }
    if (fiqRaised != voyager.fiq()) {
        fiqRaised = voyager.fiq();
        cpuIrq(cpu, true, fiqRaised);
    }
}

void NewtonVoyager::reset(uint64_t clocks, bool erase) {
    const auto currentRtc = rtc(clocks);
    auto contents = std::move(flash);
    std::array<NewtonPcCard, 2> cards;
    for (unsigned i = 0; i < cards.size(); ++i) cards[i] = std::move(sockets[i].card);
    const auto writer = adcSampleWriter;
    auto* context = adcContext;
    auto memoryController = registers;
    replaceWith(NewtonVoyager(device));
    if (!erase) {
        flash = std::move(contents);
        for (size_t i = 0; i < latches.size(); ++i)
            if (latches[i] <= 0x002800 || latches[i] == 0x242400) registers[i] = memoryController[i];
    }
    for (unsigned i = 0; i < cards.size(); ++i) {
        sockets[i].card = std::move(cards[i]);
        sockets[i].card.reset();
    }
    setAdcMemory(writer, context);
    tickOrigin = lastClock = rtcOrigin = clocks;
    rtcValue = currentRtc;
}

template <class A> void NewtonVoyager::boardState(A& a, uint64_t clocks) {
    a.Do64(tickOrigin).Do64(rtcOrigin).Do64(lastClock).Do32(tickValue).Do32(rtcValue)
        .Do32(pending).Do32(interruptMask).Do32(fiqSelect)
        .Require(tickOrigin <= lastClock && rtcOrigin <= lastClock && lastClock == clocks, "Voyager clocks");
    for (auto& match : timerMatches) a.Do32(match.value).DoBool(match.armed);
    a.Do32(rtcMatch.value).DoBool(rtcMatch.armed);
    a.Do32(gpioOutput).Do32(gpioPending).Do32(gpioMask).Do32(contrastControl).DoBool(lidClosed);
    lcd.state(a);
    keynes.state(a);
    for (auto& port : serialRegisters) a.DoBuffer(port.data(), port.size());
    const auto oldSize = keyboardRx.size();
    uint32_t size = oldSize;
    a.Do32(size).Require(size <= 64, "keyboard FIFO");
    if (size > 64) return;
    if (size != oldSize) keyboardRx.resize(size);
    for (auto& byte : keyboardRx) a.Do8(byte);
    a.DoBuffer32(dmaRegisters.data(), dmaRegisters.size()).Do32(dmaEnabled);
    a.DoBuffer32(registers.data(), registers.size()).Do32(flashBusControl)
        .DoBuffer32(busControl.data(), busControl.size());
}

template <class A> void NewtonVoyager::cardState(A& a) {
    sockets[0].controllerState(a);
    a.Do32(cardAbortMask).DoBool(powerKey);
    sockets[0].card.state(a);
    if (device != deviceTypeEmate300) {
        sockets[1].controllerState(a);
        sockets[1].card.state(a);
    }
    if constexpr (A::loading) {
        for (auto& socket : sockets)
            socket.ethernetRequest = socket.card.media() == NewtonPcCard::Type::ethernet && socket.card.irq();
    }
}

template <class A> void NewtonVoyager::audioState(A& a, uint64_t clocks) {
    uint64_t reservedClock = 0;
    uint32_t reservedFraction = 0;
    a.Do64(audio.clock).Do32(audio.fraction)
        .Require((audio.clock == 0 || audio.clock >= clocks) && audio.fraction < 21600,
                 "Voyager audio timing");
    // Earlier sessions reserved a separate timing pair for input.
    a.Do64(reservedClock).Do32(reservedFraction);
    a.Do32(audioStatus);
}

template <class A> void NewtonVoyager::serialState(A& a, uint64_t clocks) {
    for (auto& port : serialPorts) {
        a.Do8(port.sent).Do8(port.received).Do8(port.events)
            .DoBool(port.rxFull).DoBool(port.txFull).DoBool(port.opticalTx).Do64(port.nextTx).Do64(port.idle)
            .Require((port.nextTx == 0 || port.nextTx >= clocks) &&
                     (port.idle == 0 || port.idle >= clocks), "Voyager UART deadlines");
    }
    a.DoBuffer32(serialDmaStatus.data(), serialDmaStatus.size());
    a.DoBuffer(hermesRegisters.data(), hermesRegisters.size())
        .Require(std::all_of(hermesRegisters.begin(), hermesRegisters.end(),
                             [](uint8_t value) { return value <= 0xf; }), "Hermes control registers");
}

template <class A> void NewtonVoyager::flashState(A& a) {
    a.DoBuffer16(flash.data(), flash.size());
    const unsigned lanes = device == deviceTypeEmate300 ? 1 : 2;
    for (unsigned i = 0; i < lanes; ++i) {
        auto& protocol = flashLanes[i];
        a.Do32(protocol.flashWords).Do32(protocol.remaining)
            .DoEnum(protocol.read, uint32_t(FlashRead::extendedStatus) + 1)
            .DoEnum(protocol.command, uint32_t(FlashCommand::program) + 1);
        const bool loading = protocol.command == FlashCommand::loadConfirm || protocol.command == FlashCommand::loadData;
        a.Require(protocol.flashWords <= protocol.pageBuffer.size() && protocol.remaining <= protocol.pageBuffer.size() &&
                      (!loading || (protocol.remaining &&
                                    uint64_t(protocol.flashWords) + protocol.remaining <= protocol.pageBuffer.size())),
                  "Intel flash command");
        for (auto& word : protocol.pageBuffer)
            a.Do32(word.index).Do16(word.data).Require(word.index < flash.size() / lanes, "Intel flash address");
    }
}


namespace {
constexpr uint32_t voyagerStateVersion = 1;
constexpr uint32_t voyagerSection = stateFourcc("NVOY");
constexpr uint32_t intelSection = stateFourcc("NINT");
constexpr uint32_t serialSection = stateFourcc("NSER");
constexpr uint64_t voyagerLayout = stateLayoutMix(0xcbf29ce484222325ull, voyagerSection);
constexpr uint64_t messagePadLayout = stateLayoutMix(voyagerLayout, stateFourcc("SA11"));

template <class A>
void voyagerCpuState(A& a, Sa1100SavedState& registers, Arm710CostState& cost, bool strongArm) {
    registers.stateCpu(a);
    registers.stateIcache(a);
    registers.stateTlb(a);
    if (strongArm) {
        registers.stateDcache(a);
        registers.state(a, true);
    } else {
        cost.state(a);
    }
}
}

bool NewtonVoyagerMachine::runTo(uint64_t target) {
    static const bool singleStep = [] {
        const char* setting = std::getenv("FROND_NEWTON_SINGLE_STEP");
        return setting && std::strcmp(setting, "1") == 0;
    }();
    auto now = clocks();
    while (!busStopped && now < target) {
        const bool oneInstruction = singleStep || trace || irqRaised || fiqRaised || voyager.irq() || voyager.fiq();
        const auto boundary = oneInstruction ? now : std::min(target, voyager.nextEventClock());
        if (boundary <= now + 1) {
            if (!step()) return false;
        } else {
            const auto budget = uint32_t(std::min<uint64_t>(boundary - now, UINT32_MAX));
            runningBatch = true;
            const auto ran = cpuCycleAnyKind(cpu, budget);
            runningBatch = false;
            if (!ran) return false;
            voyager.advance(clocks());
            updateIrq();
        }
        now = clocks();
    }
    return !busStopped;
}

uint64_t NewtonVoyagerMachine::frameDigest(uint64_t seed, uint64_t (*hash)(uint64_t, const void*, size_t)) const {
    const auto& lcd = voyager.display();
    const auto* bytes = lcd.active() ? ramResolveAddress(ram, lcd.framebuffer(), NewtonLcdVoyager::framebufferBytes) : nullptr;
    if (!bytes) return 0;
    const int levels[] = {voyager.contrast() + panelContrast / 2, voyager.backlight() ? 1 : 0};
    return hash(hash(seed, levels, sizeof(levels)), bytes, NewtonLcdVoyager::framebufferBytes);
}

void NewtonVoyagerMachine::reset(bool erase, bool bootFromVector) {
    if (erase) std::memset(dram.buffer, 0, dram.size);
    voyager.reset(clocks(), erase);
    if (irqRaised) cpuIrq(cpu, false, false);
    if (fiqRaised) cpuIrq(cpu, true, false);
    irqRaised = fiqRaised = false;
    // The stock eMate has a reset-switch entry that marks the retained DRAM before ROMBoot.
    constexpr uint32_t resetFromSwitch = 0x000194ac;
    cpuReset(cpu, erase || bootFromVector ? 0 : resetFromSwitch);
    busStopped = false;
    fault = {};
    setContrast(panelContrast);
}

std::vector<uint8_t> NewtonVoyagerMachine::firmware() const {
    auto image = romBytes;
    for (size_t i = 0; i < image.size(); i += 4) std::reverse(image.begin() + i, image.begin() + i + 4);
    return image;
}

bool NewtonVoyagerMachine::saveState(std::vector<uint8_t>& out, std::string& why) {
    updateIrq();
    const bool strongArm = voyager.device != deviceTypeEmate300;
    auto registers = std::make_unique<Sa1100SavedState>();
    Arm710CostState cost;
    const bool captured = strongArm ? cpuSa1100CaptureState(cpu, *registers) :
                         cpuArm920CaptureState(cpu, *registers) && cpuArm710CostCapture(cpu, cost);
    if (busStopped || !captured) {
        why = "The Newton cannot save at this instruction.";
        return false;
    }
    const auto clock = strongArm ? registers->costClock : cost.clock;
    StateContainerWriter file(out, voyagerStateVersion, strongArm ? messagePadLayout : voyagerLayout, 0);
    auto board = file.begin(voyagerSection, voyagerStateVersion);
    uint32_t contrast = uint32_t(panelContrast);
    board.Fixed32(romCrc).Do32(contrast);
    voyagerCpuState(board, *registers, cost, strongArm);
    voyager.boardState(board, clock);
    board.DoBuffer(dram.buffer, dram.size);
    file.end();
    auto intel = file.begin(intelSection, voyagerStateVersion);
    voyager.flashState(intel);
    file.end();
    auto serial = file.begin(serialSection, voyagerStateVersion);
    voyager.serialState(serial, clock);
    file.end();
    auto audio = file.begin(stateFourcc("VAUD"), 1);
    voyager.audioState(audio, clock);
    file.end();
    if (voyager.lidPowerUntil) {
        auto power = file.begin(stateFourcc("VPWR"), 1);
        power.Do64(voyager.lidPowerUntil);
        file.end();
    }
    auto pccard = file.begin(stateFourcc("VPCC"), 1);
    voyager.cardState(pccard);
    file.end();
    file.finish();
    return true;
}

bool NewtonVoyagerMachine::loadState(const uint8_t* data, size_t size, std::string& why) {
    why = "Invalid Voyager Newton state.";
    const bool strongArm = voyager.device != deviceTypeEmate300;
    StateContainerReader file;
    if (!data || file.open(data, size) != StateContainerError::ok ||
        file.coreRevision != voyagerStateVersion || file.layoutFingerprint != (strongArm ? messagePadLayout : voyagerLayout)) return false;
    const auto* boardSection = file.find(voyagerSection);
    const auto* flashSection = file.find(intelSection);
    if (!boardSection || !flashSection || boardSection->version != voyagerStateVersion ||
        flashSection->version != voyagerStateVersion) return false;
    auto registers = std::make_unique<Sa1100SavedState>();
    if (strongArm ? !cpuSa1100CaptureState(cpu, *registers) : !cpuArm920CaptureState(cpu, *registers)) return false;
    Arm710CostState cost;
    uint32_t contrast = 0;
    NewtonVoyager board(voyager.device);
    std::vector<uint8_t> memory(dram.size);
    auto state = file.reader(*boardSection);
    state.Fixed32(romCrc).Do32(contrast).Require(int32_t(contrast) >= -100 && int32_t(contrast) <= 100, "contrast");
    voyagerCpuState(state, *registers, cost, strongArm);
    const auto clock = strongArm ? registers->costClock : cost.clock;
    board.boardState(state, clock);
    state.DoBuffer(memory.data(), memory.size());
    auto intel = file.reader(*flashSection);
    board.flashState(intel);
    if (const auto* section = file.find(serialSection)) {
        if (section->version != voyagerStateVersion) return false;
        auto serial = file.reader(*section);
        board.serialState(serial, clock);
        if (!serial.complete()) return false;
    }
    if (const auto* section = file.find(stateFourcc("VAUD"))) {
        if (section->version != 1) return false;
        auto audio = file.reader(*section);
        board.audioState(audio, clock);
        if (!audio.complete()) return false;
    }
    if (const auto* section = file.find(stateFourcc("VPWR"))) {
        if (section->version != 1) return false;
        auto power = file.reader(*section);
        power.Do64(board.lidPowerUntil).Require(board.lidPowerUntil >= clock &&
            board.lidPowerUntil - clock <= board.coreHz / 8, "Voyager lid deadline");
        if (!power.complete()) return false;
    }
    if (const auto* section = file.find(stateFourcc("VPCC"))) {
        if (section->version != 1) return false;
        auto pccard = file.reader(*section);
        board.cardState(pccard);
        if (!pccard.complete()) return false;
    }
    if (!state.complete() || !intel.complete() || !cpuArm920StateFits(cpu, *registers) || (!strongArm && registers->icacheEnabled) ||
        bool(registers->waitingIrqs) != board.irq() || bool(registers->waitingFiqs) != board.fiq()) return false;
    std::memcpy(dram.buffer, memory.data(), memory.size());
    voyager.replaceWith(std::move(board));
    voyager.setAdcMemory(adcSample, this);
    panelContrast = int32_t(contrast);
    irqRaised = voyager.irq();
    fiqRaised = voyager.fiq();
    if (strongArm) cpuSa1100ApplyState(cpu, *registers);
    else {
        cpuArm920ApplyState(cpu, *registers);
        cpuArm710CostApply(cpu, cost);
    }
    busStopped = false;
    fault = {};
    why.clear();
    return true;
}

bool NewtonVoyagerMachine::boardAccess(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<NewtonVoyagerMachine*>(context);
    const auto now = m.clocks();
    const bool flash = address < NewtonVoyager::base;
    const bool handled = flash ? m.voyager.accessFlash(address, size, write, data) :
                         address >= cardSocketBase ? m.voyager.cardAccess(address, size, write, data) :
                         m.voyager.access(address, size, write, data, now);
    const bool serialRead = !flash && address >= NewtonVoyager::base + 0x1c0000 &&
                            address < NewtonVoyager::base + 0x200000;
    // The Milton latches used by PauseSystem have no scheduled side effects.
    const auto reg = (address - NewtonVoyager::base) & ~3u;
    const bool timedWrite = write && (reg != miltonPower && reg != miltonMode);
    if (m.runningBatch && (timedWrite || serialRead || !handled || m.voyager.irq() || m.voyager.fiq()))
        cpuSetSlowPath(m.cpu, SLOW_PATH_REASON_RESCHEDULE);
    if (m.trace || !handled) {
        const BusAccess access{now, m.pc(), address, (handled || write) && size <= 4 ? busValue(size, data) : 0,
                               size, write};
        if (m.trace) m.trace(m.traceContext, access);
        if (!handled) {
            m.busStopped = true;
            m.fault = access;
        }
    }
    return handled;
}

bool NewtonVoyagerMachine::romMirror(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    return romAccessF(static_cast<NewtonVoyagerMachine*>(context)->rom, address - romSize, size, write, data);
}

bool NewtonVoyagerMachine::dramMirror(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& m = *static_cast<NewtonVoyagerMachine*>(context);
    return ramAccessF(m.ram, ramBase | (address & (m.dram.size - 1)), size, write, data);
}

void NewtonVoyagerMachine::adcSample(void* context, uint32_t address, uint16_t sample) {
    auto& m = *static_cast<NewtonVoyagerMachine*>(context);
    if (address < ramBase || address >= ramBase + m.dram.size || (address & 1)) return;
    ramAccessF(m.ram, address ^ 2, sizeof(sample), true, &sample);
}

uint8_t NewtonVoyagerMachine::serialByte(void* context, uint32_t address, bool write, uint8_t value) {
    auto& m = *static_cast<NewtonVoyagerMachine*>(context);
    if (address < ramBase || address >= ramBase + m.dram.size) return 0;
    ramAccessF(m.ram, address ^ 3, sizeof(value), write, &value);
    return value;
}

bool NewtonVoyagerMachine::contrastAccess(void* context, uint32_t, uint_fast8_t size, bool write, void* data) {
    if (write) static_cast<NewtonVoyagerMachine*>(context)->voyager.setContrastControl(busValue(size, data));
    else setBusValue(size, data, 0);
    return true;
}

void NewtonVoyagerMachine::setContrast(int adjustment) {
    panelContrast = std::clamp(adjustment, -100, 100);
}

void NewtonVoyagerMachine::render(uint32_t* pixels) const {
    const auto& lcd = voyager.display();
    const auto address = lcd.framebuffer();
    const auto* bytes = lcd.active() ? ramResolveAddress(ram, address, NewtonLcdVoyager::framebufferBytes) : nullptr;
    if (bytes)
        NewtonLcdVoyager::render(static_cast<const uint8_t*>(bytes), pixels, voyager.backlight(),
                                voyager.contrast() + panelContrast / 2, hasKeyboard());
    else std::fill_n(pixels, NewtonLcdVoyager::width * NewtonLcdVoyager::height, 0xff000000);
}
