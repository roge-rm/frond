#include "sh7707_io.h"

#include <algorithm>

namespace Sh7707 {
namespace {

constexpr uint32_t physicalRegister(uint32_t address) {
    // P1/P2 aliases of the Area 1 peripheral bus.
    if (address >= 0x80000000 && address < 0xc0000000) return address & 0x1fffffff;
    return address;
}

constexpr std::array<uint8_t, 12> portWritable{
    0xff, 0xff, 0xff, 0xaf, 0xff, 0x00, 0x00, 0x80, 0xff, 0xff, 0x00, 0x7f};
constexpr std::array<unsigned, 4> receiveTrigger{1, 4, 8, 14};
constexpr std::array<unsigned, 4> transmitTrigger{8, 4, 2, 1};
constexpr std::array<uint16_t, 7> lcdDisplayMask{
    0x0001, 0x07ff, 0xffff, 0x0fff, 0x03ff, 0x03ff, 0xfbff};

constexpr uint8_t txInterruptEnable = 0x80;
constexpr uint8_t rxInterruptEnable = 0x40;
constexpr uint8_t txEnable = 0x20;
constexpr uint8_t rxEnable = 0x10;
constexpr uint8_t externalClock = 0x02;
constexpr uint8_t txFifoReset = 0x04;
constexpr uint8_t rxFifoReset = 0x02;
constexpr uint8_t adcEnd = 0x80;
constexpr uint8_t adcIrqEnable = 0x40;
constexpr uint8_t adcStart = 0x20;
constexpr uint8_t adcScan = 0x10;
constexpr uint8_t adcFast = 0x08;
constexpr uint8_t adcModuleStop = 0x20;
constexpr uint8_t dacModuleStop = 0x40;
constexpr uint8_t lcdDisplayOff = 0x10;
constexpr uint8_t lcdTransferStop = 0x08;
constexpr uint8_t cardModuleStop = 0x04;

}  // namespace

void Io::Fifo::push(uint8_t value) {
    data[(head + count) % data.size()] = value;
    ++count;
}

uint8_t Io::Fifo::pop() {
    if (!count) return 0;
    const uint8_t value = data[head];
    head = (head + 1) % data.size();
    --count;
    return value;
}

bool Io::read(uint32_t address, unsigned size, uint32_t& value) {
    address = physicalRegister(address);
    if (address >= 0xfffffe80 && address <= 0xfffffe8a)
        return readSerial(0, address - 0xfffffe80, size, value);
    if (address < 0x04000080 || address > 0x0400015e) return false;
    const unsigned reg = address - 0x04000000;
    if (reg >= 0x140) return readSerial(1 + ((reg >> 4) & 1), reg & 0xf, size, value);
    if (reg & 1) return false;
    if (reg >= 0x120 && reg <= 0x136 && size == 1) {
        value = readGpio(static_cast<Port>((reg - 0x120) / 2));
        return true;
    }
    if (reg >= 0x100 && reg <= 0x116 && size == 2) {
        value = portControl[(reg - 0x100) / 2];
        return true;
    }
    if (reg >= 0xe0 && reg <= 0xf6 && size == 1) {
        const unsigned socket = (reg >> 4) & 1;
        const auto& card = cards[socket];
        switch (reg & 0xf) {
            case 0: value = card.control & 0x20 ? card.pins & 0xbf : card.pins; return true;
            case 2: value = card.control; return true;
            case 4: value = cardStatusChange(socket); return true;
            case 6: value = card.enable; return true;
            default: return false;
        }
    }
    if (reg >= 0xc0 && reg <= 0xce && size == 2) return readLcd(reg, value);
    if (size != 1) return false;
    if (reg >= 0x80 && reg <= 0x8e) {
        if ((reg & 2) == 0) {
            const uint16_t result = adcResults[(reg - 0x80) / 4];
            adcLowLatch = static_cast<uint8_t>(result);
            value = result >> 8;
        } else {
            value = adcLowLatch;
        }
        return true;
    }
    switch (reg) {
        case 0x90:
            value = adcStatus;
            adcEndRead = adcStatus & adcEnd;
            return true;
        case 0x92: value = adcControl; return true;
        case 0xa0: value = dacData[0]; return true;
        case 0xa2: value = dacData[1]; return true;
        case 0xa4: value = dacControl; return true;
        default: return false;
    }
}

bool Io::write(uint32_t address, unsigned size, uint32_t value) {
    address = physicalRegister(address);
    if (address >= 0xfffffe80 && address <= 0xfffffe8a)
        return writeSerial(0, address - 0xfffffe80, size, value);
    if (address < 0x04000080 || address > 0x0400015e) return false;
    const unsigned reg = address - 0x04000000;
    if (reg >= 0x140) return writeSerial(1 + ((reg >> 4) & 1), reg & 0xf, size, value);
    if (reg & 1) return false;
    if (reg >= 0x120 && reg <= 0x136 && size == 1) {
        const unsigned port = (reg - 0x120) / 2;
        portData[port] = value & portWritable[port];
        if (hooks.gpioChanged) hooks.gpioChanged(hooks.context, static_cast<Port>(port));
        return true;
    }
    if (reg >= 0x100 && reg <= 0x116 && size == 2) {
        const unsigned port = (reg - 0x100) / 2;
        portControl[port] = value;
        if (hooks.gpioChanged) hooks.gpioChanged(hooks.context, static_cast<Port>(port));
        return true;
    }
    if (reg >= 0xe0 && reg <= 0xf6 && size == 1) {
        const unsigned socket = (reg >> 4) & 1;
        auto& card = cards[socket];
        switch (reg & 0xf) {
            case 2: card.control = value & (socket == 0 ? 0xef : 0xcf); return true;
            case 4: card.change = (value & 0x80) | (card.change & value & 0x3f); return true;
            case 6:
                if ((card.enable ^ value) & 0x60) card.change &= ~0x20;
                card.enable = value & (socket == 0 ? 0xff : 0x8f);
                return true;
            default: return false;
        }
    }
    if (reg >= 0xc0 && reg <= 0xce && size == 2) return writeLcd(reg, value);
    if (size != 1) return false;
    switch (reg) {
        case 0x90: {
            const bool wasRunning = adcStatus & adcStart;
            if (adcEndRead && !(value & adcEnd)) adcStatus &= ~adcEnd;
            adcEndRead = false;
            adcStatus = (adcStatus & adcEnd) | (value & 0x7f);
            if (!(adcStatus & adcStart)) {
                adcRemaining = 0;
            } else if (!wasRunning) {
                startAdc();
            }
            return true;
        }
        case 0x92: adcControl = (value & 0xc0) | 0x3f; return true;
        case 0xa0:
        case 0xa2:
            dacData[(reg - 0xa0) / 2] = value;
            reportDac((reg - 0xa0) / 2);
            return true;
        case 0xa4: {
            const unsigned changed = dacControl ^ value;
            dacControl = (value & 0xe0) | 0x1f;
            if (changed & 0x40) reportDac(0);
            if (changed & 0x80) reportDac(1);
            return true;
        }
        default: return false;
    }
}

bool Io::dmaRead(uint32_t address, unsigned size, uint32_t& value) {
    address = physicalRegister(address);
    if (size != 4 || address < 0x04000080 || address > 0x0400008c || (address & 3))
        return false;
    const uint16_t result = adcResults[(address - 0x04000080) / 4];
    adcLowLatch = static_cast<uint8_t>(result);
    value = (uint32_t{adcLowLatch} << 16) | (result >> 8);
    return true;
}

uint64_t Io::idlePeripheralLimit() const {
    uint64_t limit = UINT64_MAX;
    if (standby) return limit;
    if (adcRemaining && !(stbcr2 & adcModuleStop)) {
        const unsigned untilSample = adcRemaining > adcSampleAt ? adcRemaining - adcSampleAt : adcRemaining;
        limit = untilSample - 1;
    }
    for (unsigned channel = 0; channel < serial.size(); ++channel) {
        const auto& port = serial[channel];
        if (serialStopped(channel) || (port.control & externalClock)) continue;
        if (serialTransmitReady(channel) ||
            (channel && !(port.status & 0x02) && port.rx.count >= receiveTrigger[port.fifoControl >> 6]))
            return 0;
        if (port.rxTimeout) limit = std::min(limit, port.rxTimeout - 1);
        if (port.txRemaining) limit = std::min(limit, port.txRemaining - 1);
    }
    return limit;
}

void Io::advance(uint64_t peripheralCycles, uint8_t newStbcr, uint8_t newStbcr2) {
    const bool dacWasStopped = stbcr2 & dacModuleStop;
    stbcr = newStbcr;
    stbcr2 = newStbcr2;
    for (unsigned channel = 0; !standby && channel < serial.size(); ++channel) {
        if (serialStopped(channel)) {
            serial[channel] = Serial(channel == 0);
        } else if (!(serial[channel].control & externalClock)) {
            advanceSerial(channel, peripheralCycles);
        }
    }
    if (!standby && !(stbcr2 & adcModuleStop)) advanceAdc(peripheralCycles);
    if (dacWasStopped && !(stbcr2 & dacModuleStop)) {
        reportDac(0);
        reportDac(1);
    }
}

void Io::resetAdc() {
    adcStatus = adcLowLatch = 0;
    adcControl = 0x3f;
    adcEndRead = false;
    adcRemaining = 0;
    adcResults = {};
}

void Io::enterStandby() {
    standby = true;
    serial = {Serial(true), Serial(), Serial()};
    resetAdc();
}

void Io::reset(bool powerOn) {
    const uint8_t oldDacControl = dacControl;
    if (powerOn) {
        const auto input = portInputs;
        const auto driven = portDriven;
        const auto card0 = cards[0].pins;
        const auto card1 = cards[1].pins;
        const auto cts = serialCts;
        const auto trigger = adcTrigger;
        *this = Io(hooks);
        portInputs = input;
        portDriven = driven;
        cards[0].pins = card0;
        cards[1].pins = card1;
        serialCts = cts;
        adcTrigger = trigger;
    } else {
        serial = {Serial(true), Serial(), Serial()};
        resetAdc();
        dacData = {};
        dacControl = 0x1f;
        lcdDisplay[0] = 0;
        lcdInterrupt = false;
        lcdDot = lcdRemainder = 0;
        stbcr = stbcr2 = 0;
        standby = false;
    }
    if (oldDacControl & 0x40) reportDac(0);
    if (oldDacControl & 0x80) reportDac(1);
}

void Io::setAdcTrigger(bool high) {
    if (!standby && adcTrigger && !high && (adcControl & 0xc0) == 0xc0 &&
        !(stbcr2 & adcModuleStop) && !(adcStatus & adcStart)) {
        adcStatus |= adcStart;
        startAdc();
    }
    adcTrigger = high;
}

void Io::startAdc() {
    adcMode = adcStatus & 0x1f;
    adcChannel = adcMode & (adcMode & adcScan ? 4 : 7);
    adcRemaining = adcMode & adcFast ? 134 : 266;
    // Use the longest documented synchronisation delay for the first sample.
    adcSampleAt = adcRemaining - (adcMode & adcFast ? 41 : 82);
}

void Io::advanceAdc(uint64_t clocks) {
    while (adcRemaining && clocks) {
        const unsigned elapsed = static_cast<unsigned>(std::min<uint64_t>(clocks, adcRemaining));
        if (adcRemaining > adcSampleAt && adcRemaining - elapsed <= adcSampleAt) {
            adcSample = hooks.adcSample ? hooks.adcSample(hooks.context, adcChannel) & 0x3ff : 0;
        }
        adcRemaining -= elapsed;
        clocks -= elapsed;
        if (adcRemaining) return;
        adcResults[adcChannel & 3] = adcSample << 6;
        if (adcChannel == (adcMode & 7)) {
            adcStatus |= adcEnd;
            adcEndRead = false;
            if (!(adcMode & adcScan)) {
                adcStatus &= ~adcStart;
                return;
            }
            adcChannel &= 4;
        } else {
            ++adcChannel;
        }
        adcRemaining = adcMode & adcFast ? 128 : 256;
        adcSampleAt = adcRemaining - (adcMode & adcFast ? 32 : 65);
    }
}

void Io::reportDac(unsigned channel) {
    if (hooks.dacOutput && !(stbcr2 & dacModuleStop))
        hooks.dacOutput(hooks.context, channel, dacData[channel], dacControl & (0x40 << channel));
}

uint8_t Io::gpioInputMask(Port port) const {
    const unsigned index = static_cast<unsigned>(port);
    uint8_t result = 0;
    for (unsigned pin = 0; pin < 8; ++pin) {
        const unsigned mode = (portControl[index] >> (2 * pin)) & 3;
        if (mode >= 2) result |= 1u << pin;
    }
    if (port == Port::sc) {
        for (unsigned channel = 0; channel < serial.size(); ++channel) {
            const unsigned pin = 2 * channel;
            const unsigned mode = (portControl[index] >> (2 * pin)) & 3;
            if (mode == 0 || (serial[channel].control & rxEnable)) result |= 1u << pin;
        }
    }
    return result;
}

uint8_t Io::gpioOutputMask(Port port) const {
    const unsigned index = static_cast<unsigned>(port);
    uint8_t result = 0;
    for (unsigned pin = 0; pin < 8; ++pin) {
        if (((portControl[index] >> (2 * pin)) & 3) == 1) result |= 1u << pin;
    }
    if (port == Port::sc) {
        for (unsigned channel = 0; channel < serial.size(); ++channel) {
            if (serial[channel].control & txEnable) result &= ~(1u << (2 * channel));
        }
    }
    return result & portWritable[index];
}

uint8_t Io::gpioOutput(Port port) const {
    return portData[static_cast<unsigned>(port)] & gpioOutputMask(port);
}

void Io::setGpioInput(Port port, uint8_t mask, uint8_t levels) {
    const unsigned index = static_cast<unsigned>(port);
    portInputs[index] = (portInputs[index] & ~mask) | (levels & mask);
    portDriven[index] |= mask;
}

uint8_t Io::readGpio(Port port) const {
    const unsigned index = static_cast<unsigned>(port);
    uint8_t floating = 0;
    for (unsigned pin = 0; pin < 8; ++pin) {
        if (((portControl[index] >> (2 * pin)) & 3) == 2) floating |= 1u << pin;
    }
    if (port == Port::l) floating = 0;
    const uint8_t inputs = gpioInputMask(port);
    const uint8_t levels = portInputs[index] | (floating & ~portDriven[index]);
    return (inputs & levels) | (portData[index] & ~inputs);
}

uint16_t Io::gpioPintLevels() const {
    return readGpio(Port::a) | (uint16_t{readGpio(Port::b)} << 8);
}

uint16_t Io::gpioPintInputMask() const {
    return gpioInputMask(Port::a) | (uint16_t{gpioInputMask(Port::b)} << 8);
}

void Io::setCardPins(unsigned socket, uint8_t levels) {
    if (socket >= cards.size()) return;
    auto& card = cards[socket];
    const uint8_t old = card.pins;
    const uint8_t changed = old ^ levels;
    card.pins = levels;
    if (standby || (stbcr2 & cardModuleStop)) return;
    if (changed & 0x0c) {
        card.change |= 0x08;
        if (!(levels & 0x0c) && (card.enable & 0x80)) card.control = 0;
    }
    if (card.control & 0x20) {
        if ((old & 1) && !(levels & 1)) card.change |= 0x10;
        const unsigned irqMode = (card.enable >> 5) & 3;
        if ((changed & 0x80) && (irqMode == 2u + (levels >> 7))) card.change |= 0x20;
    } else {
        if ((changed & levels) & 0x80) card.change |= 0x04;
        if (changed & 3) {
            const unsigned battery = levels & 3;
            card.change = (card.change & ~3) | (battery == 1 ? 2 : battery == 3 ? 0 : 1);
        }
    }
}

uint8_t Io::cardControl(unsigned socket) const {
    return socket < cards.size() ? cards[socket].control : 0;
}

uint8_t Io::cardStatusChange(unsigned socket) const {
    const auto& card = cards[socket];
    if (!(card.control & 0x20)) return card.change & 0x8f;
    uint8_t status = card.change & 0xb8;
    if (!(card.enable & 0x40)) {
        status = (status & ~0x20) | ((card.pins & 0x80) ? 0 : 0x20);
    }
    return status;
}

uint8_t Io::pccInterrupts(unsigned socket) const {
    if (socket >= cards.size() || (stbcr2 & cardModuleStop)) return 0;
    const auto& card = cards[socket];
    const uint8_t status = cardStatusChange(socket);
    uint8_t active = status & card.enable & 0x1f;
    if ((status & 0x20) && (card.enable & 0x60)) active |= 0x20;
    if ((status & 0x80) && (card.enable & 0x08)) active |= socket == 0 ? 0x40 : 0x10;
    return active;
}

bool Io::readLcd(unsigned reg, uint32_t& value) const {
    switch (reg) {
        case 0xc0: value = lcdIndex; return true;
        case 0xc2:
            value = lcdIndex < lcdDisplay.size() ? lcdDisplay[lcdIndex] :
                    lcdIndex == 13 && lcdIrqEnable;
            return true;
        case 0xc6: value = lcdIndex < palette.size() ? palette[lcdIndex] : 0; return true;
        case 0xce: value = lcdIndex < lcdDma.size() ? lcdDma[lcdIndex] : 0; return true;
        default: return false;
    }
}

bool Io::writeLcd(unsigned reg, uint16_t value) {
    switch (reg) {
        case 0xc0: lcdIndex = value & 0x1f; return true;
        case 0xc2:
            if (lcdIndex < lcdDisplay.size()) {
                const uint16_t old = lcdDisplay[lcdIndex];
                lcdDisplay[lcdIndex] = value & lcdDisplayMask[lcdIndex];
                if (lcdIndex >= 1 && lcdIndex <= 5 && old != lcdDisplay[lcdIndex])
                    lcdDot = lcdRemainder = 0;
                if (lcdIndex == 4 || lcdIndex == 5) {
                    if (lcdDisplay[5] >= lcdDisplay[4]) lcdInterrupt = false;
                }
            } else if (lcdIndex == 13) {
                lcdIrqEnable = value & 1;
                if (!(value & 2)) lcdInterrupt = false;
            }
            return true;
        case 0xc6:
            if (lcdIndex < palette.size()) palette[lcdIndex] = value & 0x0fff;
            return true;
        case 0xce:
            if (lcdIndex < lcdDma.size()) lcdDma[lcdIndex] = value & (lcdIndex == 4 ? 0xbfff : 0xffff);
            return true;
        default: return false;
    }
}

Io::LcdFrame Io::lcdFrame() const {
    constexpr std::array<unsigned, 4> pixelBits{0, 1, 2, 4};
    const unsigned mode = lcdDisplay[1] & 7;
    return {
        ((uint32_t{lcdDma[1]} << 16) | lcdDma[0]) & 0x1fffffff,
        ((uint32_t{lcdDma[3]} << 16) | lcdDma[2]) & 0x1fffffff,
        ((lcdDisplay[2] >> 8) + 1u) * 4,
        (lcdDisplay[5] + 1u) * (mode == 2 ? 2 : 1),
        pixelBits[(lcdDisplay[1] >> 3) & 3],
        mode,
        ((lcdDma[4] & 0x3fff) + 1u) * 16,
        (lcdDisplay[0] & 1) && !standby && !(stbcr2 & lcdDisplayOff),
        (lcdDisplay[1] & 0x20) && !standby && !(stbcr2 & (lcdTransferStop | lcdDisplayOff)),
        (lcdDma[4] & 0x8000) != 0,
    };
}

Io::LcdTiming Io::lcdTiming() const {
    const unsigned divider = (lcdDisplay[1] >> 8) & 7;
    if (standby || (stbcr2 & lcdDisplayOff) || divider > 4 || lcdDisplay[5] >= lcdDisplay[4])
        return {};
    const uint64_t lineDots = ((lcdDisplay[2] & 0xff) + 1) * 4;
    return {(lcdDisplay[4] + 1) * lineDots, (lcdDisplay[5] + 1) * lineDots, 1u << divider};
}

uint64_t Io::lcdDotsUntilRetrace(const LcdTiming& timing) const {
    return lcdDot < timing.retraceDot ? timing.retraceDot - lcdDot :
           timing.frameDots - lcdDot + timing.retraceDot;
}

uint64_t Io::idleBusLimit() const {
    if (!lcdIrqEnable || lcdInterrupt) return UINT64_MAX;
    const auto timing = lcdTiming();
    if (!timing.frameDots) return UINT64_MAX;
    return (lcdDotsUntilRetrace(timing) * timing.cycleDivisor - lcdRemainder - 1) / 2;
}

void Io::advanceLcd(uint64_t busCycles) {
    if (!busCycles) return;
    const auto timing = lcdTiming();
    if (!timing.frameDots) return;
    const uint64_t frameCycles = timing.frameDots * timing.cycleDivisor / 2;
    const uint64_t clocks = (busCycles % frameCycles) * 2 + lcdRemainder;
    const uint64_t dots = clocks / timing.cycleDivisor;
    lcdRemainder = clocks % timing.cycleDivisor;
    if (busCycles >= frameCycles || dots >= lcdDotsUntilRetrace(timing)) lcdInterrupt = true;
    lcdDot = (lcdDot + dots) % timing.frameDots;
}

bool Io::readSerial(unsigned channel, unsigned reg, unsigned size, uint32_t& value) {
    const bool sci = channel == 0;
    if (reg & 1 || size != ((!sci && (reg == 8 || reg == 14)) ? 2u : 1u)) return false;
    auto& port = serial[channel];
    switch (reg) {
        case 0: value = port.mode; return true;
        case 2: value = port.rate; return true;
        case 4: value = port.control; return true;
        case 6:
            if (!sci) return false;
            value = port.dataOut;
            return true;
        case 8:
            value = port.status;
            port.statusRead |= port.status;
            if (!sci && port.rxErrors.count) {
                unsigned framing = 0;
                unsigned parity = 0;
                const auto& errors = port.rxErrors;
                for (unsigned i = 0; i < errors.count; ++i) {
                    const uint8_t flags = errors.data[(errors.head + i) % errors.data.size()];
                    if (flags & 8) ++framing;
                    if (flags & 4) ++parity;
                }
                value |= (std::min(15u, framing) << 8) | (std::min(15u, parity) << 12);
            }
            return true;
        case 10:
            if (sci) {
                value = port.dataIn;
                port.status &= ~0x40;
                port.statusRead &= ~0x40;
            } else {
                value = port.rx.pop();
                port.status = (port.status & ~0x0c) | port.rxErrors.pop();
                if (port.rx.count < receiveTrigger[port.fifoControl >> 6]) {
                    port.status &= ~0x02;
                    port.statusRead &= ~0x02;
                }
                if (!port.rx.count) port.rxTimeout = 0;
            }
            return true;
        case 12:
            if (sci) return false;
            value = port.fifoControl;
            return true;
        case 14:
            if (sci) return false;
            value = (port.tx.count << 8) | port.rx.count;
            return true;
        default: return false;
    }
}

bool Io::writeSerial(unsigned channel, unsigned reg, unsigned size, uint32_t value) {
    const bool sci = channel == 0;
    if (reg & 1 || size != ((!sci && reg == 8) ? 2u : 1u)) return false;
    auto& port = serial[channel];
    switch (reg) {
        case 0:
            port.mode = value & (sci || (channel == 1 && (value & 0x80)) ? 0xff : 0x7b);
            return true;
        case 2: port.rate = value; return true;
        case 4:
            port.control = value & (sci ? 0xff : 0xf3);
            if (!(port.control & txEnable)) {
                port.txRemaining = 0;
                port.status |= sci ? 0x84 : 0x40;
                port.statusRead &= ~(sci ? 0x84 : 0x40);
            } else {
                startSerialTransmit(channel);
            }
            return true;
        case 6:
            if (sci) {
                port.dataOut = value;
                port.status &= ~0x84;
                port.statusRead &= ~0x84;
                startSerialTransmit(channel);
            } else if (!(port.fifoControl & txFifoReset) && port.tx.count < port.tx.data.size()) {
                port.tx.push(value);
                const bool aboveTrigger = port.tx.count > transmitTrigger[(port.fifoControl >> 4) & 3];
                const uint16_t clear = aboveTrigger ? 0x60 : 0x40;
                port.status &= ~clear;
                port.statusRead &= ~clear;
            }
            return true;
        case 8: {
            const unsigned clear = port.statusRead & ~value & (sci ? 0xf8 : 0xf3);
            port.status &= ~clear;
            port.statusRead &= ~clear;
            if (sci) {
                port.status = (port.status & ~1) | (value & 1);
                if (clear & 0x80) {
                    port.status &= ~0x04;
                    startSerialTransmit(channel);
                }
            } else {
                if (port.rx.count >= receiveTrigger[port.fifoControl >> 6]) port.status |= 0x02;
                if ((clear & 0x20) && port.tx.count <= transmitTrigger[(port.fifoControl >> 4) & 3])
                    port.status |= 0x20;
                if (port.rxBreak) port.status |= 0x10;
            }
            return true;
        }
        case 12:
            if (sci) return false;
            port.fifoControl = value;
            if (value & txFifoReset) {
                port.tx = {};
                port.status |= 0x20;
            }
            if (value & rxFifoReset) {
                port.rx = {};
                port.rxErrors = {};
                port.rxTimeout = 0;
                port.status &= ~0x03;
                port.statusRead &= ~0x03;
            }
            return true;
        default: return false;
    }
}

bool Io::serialStopped(unsigned channel) const {
    return channel == 0 ? stbcr & 1 : stbcr2 & (1u << (channel - 1));
}

bool Io::irdaMode(unsigned channel) const {
    return channel == 1 && (serial[channel].mode & 0x80);
}

unsigned Io::serialBitCycles(unsigned channel) const {
    const auto& port = serial[channel];
    const unsigned divisor = channel == 0 && (port.mode & 0x80) ? 4 : 32;
    return divisor * (port.rate + 1u) * (1u << ((port.mode & 3) * 2));
}

bool Io::serialTransmitReady(unsigned channel) const {
    const auto& port = serial[channel];
    if (standby || serialStopped(channel) || !(port.control & txEnable) || port.txRemaining)
        return false;
    if (channel == 0) return !(port.status & 0x80);
    return port.tx.count && !(channel == 2 && (port.fifoControl & 0x08) && serialCts);
}

void Io::startSerialTransmit(unsigned channel) {
    if (!serialTransmitReady(channel)) return;
    auto& port = serial[channel];
    const bool sci = channel == 0;
    if (sci) {
        port.shiftOut = port.dataOut;
        port.status = (port.status | 0x80) & ~0x04;
        port.statusRead &= ~0x04;
    } else {
        port.shiftOut = port.tx.pop();
        port.status &= ~0x40;
        port.statusRead &= ~0x40;
        if (port.tx.count <= transmitTrigger[(port.fifoControl >> 4) & 3]) port.status |= 0x20;
    }
    const bool irda = irdaMode(channel);
    unsigned bits = 10;
    if (sci && (port.mode & 0x80)) {
        bits = 8;
    } else if (!irda) {
        if (port.mode & 0x40) {
            --bits;
            port.shiftOut &= 0x7f;
        }
        if ((port.mode & 0x20) || (sci && (port.mode & 0x04))) ++bits;
        if (port.mode & 0x08) ++bits;
    }
    port.txRemaining = bits * serialBitCycles(channel);
}

void Io::advanceSerial(unsigned channel, uint64_t clocks) {
    if (!clocks || channel >= serial.size()) return;
    auto& port = serial[channel];
    startSerialTransmit(channel);
    if (channel && port.rx.count >= receiveTrigger[port.fifoControl >> 6])
        port.status |= 0x02;
    while (clocks && (port.rxTimeout || port.txRemaining)) {
        uint64_t elapsed = clocks;
        if (port.rxTimeout) elapsed = std::min(elapsed, port.rxTimeout);
        if (port.txRemaining) elapsed = std::min(elapsed, port.txRemaining);
        clocks -= elapsed;
        if (port.rxTimeout) {
            port.rxTimeout -= elapsed;
            if (!port.rxTimeout && port.rx.count &&
                port.rx.count < receiveTrigger[port.fifoControl >> 6]) {
                port.status |= 0x01;
            }
        }
        if (port.txRemaining) {
            port.txRemaining -= elapsed;
            if (!port.txRemaining) {
                const uint8_t byte = port.shiftOut;
                if (channel && (port.fifoControl & 1)) {
                    receiveSerial(channel, byte);
                } else if (hooks.serialTransmit) {
                    hooks.serialTransmit(hooks.context, channel, byte, irdaMode(channel));
                }
                startSerialTransmit(channel);
                if (!port.txRemaining && !port.tx.count) port.status |= channel ? 0x40 : 0x04;
            }
        }
    }
}

bool Io::serialRts() const {
    const auto& port = serial[2];
    return (port.fifoControl & 0x08) && port.rx.count == port.rx.data.size();
}

void Io::clockSerial(unsigned channel, uint64_t bitClocks) {
    if (channel >= serial.size() || standby || serialStopped(channel) ||
        !(serial[channel].control & externalClock)) return;
    const auto scale = serialBitCycles(channel);
    advanceSerial(channel, std::min(bitClocks, UINT64_MAX / scale) * scale);
}

void Io::receiveSerial(unsigned channel, uint8_t data, bool framingError, bool parityError) {
    if (channel >= serial.size() || standby || serialStopped(channel)) return;
    auto& port = serial[channel];
    const bool irda = irdaMode(channel);
    if (!(port.control & rxEnable) || (irda && (port.control & txEnable))) return;
    if (!irda && (port.mode & 0x40) && (channel || !(port.mode & 0x80))) data &= 0x7f;
    if (channel == 0) {
        if (port.status & 0x38) return;
        if (port.status & 0x40) {
            port.status |= 0x20;
        } else {
            port.dataIn = data;
            if (framingError) port.status |= 0x10;
            if (parityError) port.status |= 0x08;
            if (!framingError && !parityError) port.status |= 0x40;
        }
        return;
    }
    if (port.fifoControl & rxFifoReset) return;
    const bool breakFrame = framingError && data == 0;
    const bool inBreak = port.rxBreak && breakFrame;
    port.rxBreak = port.rxFramingError && breakFrame;
    port.rxFramingError = framingError;
    if (port.rxBreak) port.status |= 0x10;
    if (framingError || parityError) port.status |= 0x80;
    if (inBreak || port.rx.count == port.rx.data.size()) return;
    port.rx.push(data);
    port.rxErrors.push((framingError ? 8 : 0) | (parityError ? 4 : 0));
    if (port.rx.count >= receiveTrigger[port.fifoControl >> 6]) port.status |= 0x02;
    port.rxTimeout = 15 * serialBitCycles(channel);
}

bool Io::interruptPending(uint16_t event2) const {
    const auto& sci = serial[0];
    switch (event2) {
        case 0x4e0: return (sci.control & rxInterruptEnable) && (sci.status & 0x38);
        case 0x500: return (sci.control & rxInterruptEnable) && (sci.status & 0x40);
        case 0x520: return (sci.control & txInterruptEnable) && (sci.status & 0x80);
        case 0x540: return (sci.control & 0x04) && (sci.status & 0x04);
        case 0x980:
            return !(stbcr2 & adcModuleStop) &&
                   (adcStatus & (adcEnd | adcIrqEnable)) == (adcEnd | adcIrqEnable);
        case 0x9a0: return lcdIrqEnable && lcdInterrupt;
        case 0x9c0: return pccInterrupts(0) != 0;
        case 0x9e0: return pccInterrupts(1) != 0;
    }
    if (event2 < 0x880 || event2 > 0x960 || (event2 & 0x1f)) return false;
    const auto& port = serial[event2 < 0x900 ? 1 : 2];
    switch (event2 & 0x60) {
        case 0x00: return (port.control & rxInterruptEnable) && (port.status & 0x80);
        case 0x20: return (port.control & rxInterruptEnable) && (port.status & 0x03);
        case 0x40: return (port.control & rxInterruptEnable) && (port.status & 0x10);
        default: return (port.control & txInterruptEnable) && (port.status & 0x20);
    }
}

bool Io::dmaRequested(uint16_t event2) const {
    switch (event2) {
        case 0x8a0: return (serial[1].control & rxInterruptEnable) && (serial[1].status & 0x02);
        case 0x920: return (serial[2].control & rxInterruptEnable) && (serial[2].status & 0x02);
        case 0x8e0:
        case 0x960:
        case 0x980: return interruptPending(event2);
        default: return false;
    }
}

void Io::dmaAcknowledged(uint16_t event2) {
    switch (event2) {
        case 0x8a0: serial[1].status &= ~0x02; serial[1].statusRead &= ~0x02; break;
        case 0x920: serial[2].status &= ~0x02; serial[2].statusRead &= ~0x02; break;
        case 0x8e0: serial[1].status &= ~0x20; serial[1].statusRead &= ~0x20; break;
        case 0x960: serial[2].status &= ~0x20; serial[2].statusRead &= ~0x20; break;
        case 0x980: adcStatus &= ~adcEnd; adcEndRead = false; break;
    }
}

}  // namespace Sh7707
