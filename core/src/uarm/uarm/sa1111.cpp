#include "sa1111.h"

#include "machine_state_archive.h"

#include <algorithm>

namespace {

constexpr uint32_t clockInputHz = 3686400;
constexpr uint64_t nanosecondsPerSecond = 1000000000;
constexpr uint64_t inactive = UINT64_MAX;
// Four 48 MHz bus cycles per word, with a board callback for arbitration.
constexpr uint64_t dmaWordNs = 84;
constexpr uint32_t dmaStart = 1 << 4, dmaDone = 1 << 3, dmaBuffer = 1 << 7;

uint32_t merge(uint32_t old, uint32_t value, uint32_t mask) {
    return (old & ~mask) | (value & mask);
}

uint64_t period(uint64_t divisor, uint32_t frequency) {
    return (divisor * nanosecondsPerSecond + frequency - 1) / frequency;
}

}  // namespace

Sa1111::Sa1111() {
    reset();
}

void Sa1111::reset() {
    skcr = 0x80;
    smcr = 0x35;
    clocks = {0, 0x4c, 0x18, 0x11, 0x11, 0, 0, 0, 0};
    usb = {};
    usb[0x11c / 4] = 3;
    ps2 = {};
    gpio = {};
    interrupts = {};
    interrupts[0].raw = 0x3ffff;
    interruptTestSelect = 0;
    cards = {};
    interrupts[1].raw = 3 << 19;
    pccr = pcssr = 0;
    sspControl0 = sspSticky = 0;
    sspControl1 = (7 << 7) | (7 << 11);
    sspTx = sspRx = {};
    audioControl0 = (7 << 8) | (7 << 12);
    resetAudio();
    sspNext = inactive;
    updateDmaRequest(false);
    updateIrq();
    if (gpioChanged) {
        for (unsigned index = 0; index < gpio.size(); ++index) {
            const auto port = static_cast<Port>(index);
            gpioChanged(port, gpioLevels(port));
        }
    }
}

bool Sa1111::Fifo::push(uint32_t value) {
    if (full()) return false;
    data[(head + size) % data.size()] = value;
    ++size;
    return true;
}

uint32_t Sa1111::Fifo::pop() {
    if (!size) return 0;
    const uint32_t value = data[head];
    head = (head + 1) % data.size();
    --size;
    return value;
}

void Sa1111::setInterrupt(unsigned line, bool level, bool detectEdge) {
    auto& group = interrupts[line / 32];
    const uint32_t bit = uint32_t{1} << (line % 32);
    const bool before = group.raw & bit;
    group.raw = merge(group.raw, level ? bit : 0, bit);
    if (!detectEdge || before == level || (interruptTestSelect & 1)) return;
    if (level != bool(group.polarity & bit)) group.pending |= bit;
    if (sleeping() && level != bool(group.wakePolarity & bit)) group.wakePending |= bit;
    updateIrq();
}

void Sa1111::pulseInterrupt(unsigned line) {
    setInterrupt(line, true);
    setInterrupt(line, false);
}

void Sa1111::updateIrq(bool retrigger) {
    bool level = false;
    for (const auto& group : interrupts) {
        level |= sleeping() || (interruptTestSelect & 2) ? (group.wakePending & group.wakeEnable) != 0
                                                         : (group.pending & group.enable) != 0;
    }
    if (irq && level && retrigger && irqChanged) irqChanged(false);
    if (irq != level || (level && retrigger)) {
        irq = level;
        if (irqChanged) irqChanged(level);
    }
}

uint32_t Sa1111::interruptRegister(uint32_t offset, uint32_t value, uint32_t mask) {
    if (offset == 0x18) {
        interruptTestSelect = merge(interruptTestSelect, value, mask & 3);
        updateIrq();
        return interruptTestSelect;
    }
    const unsigned bank = offset < 0x18 ? (offset >> 2) & 1 : ((offset - 0x1c) >> 2) & 1;
    auto& group = interrupts[bank];
    const uint32_t valid = bank ? 0x007fffff : 0x07ffffff;
    mask &= valid;
    const uint32_t ones = value & mask;
    switch (offset - bank * 4) {
        case 0x00: {
            const uint32_t before = group.test;
            group.test = merge(before, value, mask);
            if (interruptTestSelect & 1) {
                const uint32_t changed = before ^ group.test;
                group.pending |= changed & (group.test ^ group.polarity);
                group.wakePending |= changed & (group.test ^ group.wakePolarity);
            }
            updateIrq();
            return group.test;
        }
        case 0x08:
            group.enable = merge(group.enable, value, mask);
            updateIrq();
            return group.enable;
        case 0x10:
            group.polarity = merge(group.polarity, value, mask);
            return group.polarity;
        case 0x1c: {
            const bool clearing = ones & (sleeping() ? (group.wakePending & group.wakeEnable)
                                                     : (group.pending & group.enable));
            group.pending &= ~ones;
            group.wakePending &= ~ones;
            updateIrq(clearing);
            return group.pending;
        }
        case 0x24:
            group.pending |= ones;
            updateIrq();
            return group.raw;
        case 0x2c:
            group.wakeEnable = merge(group.wakeEnable, value, mask);
            updateIrq();
            return group.wakeEnable;
        case 0x34:
            group.wakePolarity = merge(group.wakePolarity, value, mask);
            return group.wakePolarity;
        default:
            return 0;
    }
}

uint8_t Sa1111::gpioLevels(Port port) const {
    const auto& pins = gpio[static_cast<unsigned>(port)];
    const uint8_t direction = sleeping() ? pins.sleepDirection : pins.direction;
    const uint8_t output = sleeping() ? pins.sleepOutput : pins.output;
    return (pins.input & direction) | (output & ~direction);
}

uint8_t Sa1111::gpioOutputs(Port port) const {
    const auto& pins = gpio[static_cast<unsigned>(port)];
    return sleeping() ? pins.sleepOutput & ~pins.sleepDirection : pins.output & ~pins.direction;
}

void Sa1111::notifyGpio(Port port, uint8_t before) {
    const uint8_t after = gpioLevels(port);
    if (before != after && gpioChanged) gpioChanged(port, after);
}

void Sa1111::setGpioInputs(Port port, uint8_t levels) {
    constexpr std::array<unsigned, 3> first = {0, 4, 10};
    constexpr std::array<unsigned, 3> count = {4, 6, 8};
    const unsigned index = static_cast<unsigned>(port);
    auto& pins = gpio[index];
    const uint8_t before = gpioLevels(port);
    const uint8_t changed = pins.input ^ levels;
    pins.input = levels;
    const uint8_t inputs = sleeping() ? pins.sleepDirection : pins.direction;
    for (unsigned bit = 0; bit < count[index]; ++bit) {
        const uint8_t mask = 1 << bit;
        if (changed & inputs & mask) setInterrupt(first[index] + bit, levels & mask);
    }
    notifyGpio(port, before);
}

uint32_t Sa1111::gpioRegister(uint32_t offset, uint32_t value, uint32_t mask) {
    const auto port = static_cast<Port>(offset >> 4);
    auto& pins = gpio[offset >> 4];
    const uint8_t before = gpioLevels(port);
    uint32_t result = 0;
    switch (offset & 0xf) {
        case 0: result = pins.direction = merge(pins.direction, value, mask); break;
        case 4:
            pins.output = merge(pins.output, value, mask);
            result = gpioLevels(port);
            break;
        case 8: result = pins.sleepDirection = merge(pins.sleepDirection, value, mask); break;
        case 12: result = pins.sleepOutput = merge(pins.sleepOutput, value, mask); break;
    }
    notifyGpio(port, before);
    return result;
}

uint32_t Sa1111::cardStatus() const {
    uint32_t result = 0;
    for (unsigned socket = 0; socket < cards.size(); ++socket) {
        const auto& pins = cards[socket];
        result |= uint32_t(pins.ready) << socket;
        result |= uint32_t(!pins.present) << (2 + socket);
        result |= uint32_t(pins.vs1) << (4 + 2 * socket);
        result |= uint32_t(pins.vs2) << (5 + 2 * socket);
        result |= uint32_t(pins.writeProtect) << (8 + socket);
        result |= uint32_t(pins.bvd1) << (10 + 2 * socket);
        result |= uint32_t(pins.bvd2) << (11 + 2 * socket);
    }
    return result;
}

void Sa1111::setCardPins(unsigned socket, const CardPins& pins, bool detectEdge) {
    if (socket >= cards.size()) return;
    cards[socket] = pins;
    setInterrupt(49 + socket, pins.ready, detectEdge);
    setInterrupt(51 + socket, !pins.present, detectEdge);
    setInterrupt(53 + socket, pins.bvd1, detectEdge);
}

bool Sa1111::cardAccess(unsigned socket, unsigned space, uint32_t offset, unsigned width, bool write,
                        uint32_t& value) {
    if (socket >= cards.size() || (width != 1 && width != 2 && width != 4)) return false;
    const bool accessible = cards[socket].present && !sleeping() && (pccr & (4 << socket)) &&
                            !(pccr & (1 << socket));
    if (accessible && cardTransfer && cardTransfer(socket, space, offset, width, write, value)) return true;
    if (!write) value = UINT32_MAX >> (32 - 8 * width);
    return true;
}

bool Sa1111::sspEnabled() const {
    return !sleeping() && (clocks[0] & 0x10) && (sspControl0 & 0x80);
}

uint64_t Sa1111::sspPeriod() const {
    return period(std::max(4u, (sspControl0 & 15) + 1) * 2 * ((sspControl0 >> 8) + 1), clockInputHz);
}

uint32_t Sa1111::sspStatus() const {
    const bool enabled = sspEnabled();
    uint32_t status = sspSticky | (std::min(15u, sspTx.size) << 8) | (std::min(15u, sspRx.size) << 12);
    if (!sspTx.full()) status |= 1 << 2;
    if (sspRx.size) status |= 1 << 3;
    if (enabled && sspTx.size) status |= 1 << 4;
    if (enabled && sspTx.size <= ((sspControl1 >> 7) & 15)) status |= 1 << 5;
    if (enabled && sspRx.size > ((sspControl1 >> 11) & 15)) status |= 1 << 6;
    return status;
}

void Sa1111::updateSspInterrupts() {
    const uint32_t status = sspStatus();
    setInterrupt(24, status & (1 << 5));
    setInterrupt(25, status & (1 << 6));
    setInterrupt(26, status & (1 << 7));
}

void Sa1111::sspStep() {
    const uint32_t mask = (2u << (sspControl0 & 15)) - 1;
    const uint16_t word = sspTx.pop() & mask;
    uint16_t reply = word;
    if (!(sspControl1 & 4)) reply = sspTransfer ? sspTransfer(word) : 0xffff;
    if (!sspRx.push(reply & mask)) sspSticky |= 1 << 7;
    updateSspInterrupts();
}

uint32_t Sa1111::sspRegister(uint32_t offset, uint32_t value, uint32_t mask) {
    switch (offset) {
        case 0:
            if (mask) {
                sspControl0 = merge(sspControl0, value, mask & 0xffbf);
                if (!(sspControl0 & 0x80)) {
                    sspTx = sspRx = {};
                    sspSticky = 0;
                }
                sspNext = inactive;
            }
            return sspControl0;
        case 4: return sspControl1 = merge(sspControl1, value, mask & 0x7f9f);
        case 0x10:
            sspSticky &= ~(value & mask & 0x80);
            return sspStatus();
        case 0x14:
            for (unsigned bit = 5; bit < 8; ++bit)
                if (value & mask & (1 << bit)) pulseInterrupt(24 + bit - 5);
            return 0;
        default:
            if (offset >= 0x40 && offset <= 0x7c) {
                if (!mask) return sspRx.pop();
                if (sspEnabled() && (mask & 0xffff)) sspTx.push(value & mask & 0xffff);
            }
            return 0;
    }
}

void Sa1111::resetAudio() {
    audioControl1 = audioControl2 = audioSticky = 0;
    l3Address = l3Data = 0;
    acLink = {};
    audioTx = audioRx = {};
    dma = {};
    audioNext = dmaNext = inactive;
    for (unsigned line = 32; line <= 42; ++line) setInterrupt(line, false);
}

bool Sa1111::audioEnabled() const {
    return !sleeping() && !(skcr & (1 << 8)) && (clocks[0] & 4) && (audioControl0 & 9) == 1;
}

std::pair<uint32_t, uint32_t> Sa1111::audioRate() const {
    constexpr std::array<unsigned, 4> outputDivide = {1, 4, 2, 8};
    const uint32_t pll = clocks[1];
    const uint32_t divide = ((clocks[2] & 127) + 1) * 256;
    if (!(skcr & 1)) return {clockInputHz, divide};
    return {clockInputHz * ((pll & 127) + 2), divide * (((pll >> 7) & 31) + 2) * outputDivide[(pll >> 12) & 3]};
}

uint64_t Sa1111::audioPeriod() const {
    const auto [clock, divide] = audioRate();
    return period(divide, clock);
}

uint32_t Sa1111::audioStatus() const {
    uint32_t status = audioSticky;
    if (!audioEnabled()) return status;
    if (!audioTx.full()) status |= 1;
    if (audioRx.size) status |= 2;
    if (audioNext != inactive) status |= 4;
    if (audioTx.size <= ((audioControl0 >> 8) & 15)) status |= 8;
    if (audioRx.size > ((audioControl0 >> 12) & 15)) status |= 16;
    status |= std::min(15u, audioTx.size) << 8;
    status |= std::min(15u, audioRx.size) << 12;
    return status;
}

void Sa1111::updateAudioInterrupts() {
    const uint32_t status = audioStatus();
    for (unsigned bit = 3; bit <= 6; ++bit) setInterrupt(33 + bit, status & (1 << bit));
    setInterrupt(40, status & (1 << 16));
    setInterrupt(41, status & (1 << 17));
}

void Sa1111::audioStep() {
    uint32_t output = 0;
    if (!(audioControl1 & (1 << 4))) {
        if (!audioTx.size) audioSticky |= 1 << 5;
        output = audioTx.pop();
        if (audioOut) audioOut(output);
    }
    if (!(audioControl1 & (1 << 3))) {
        const uint32_t input = audioControl1 & (1 << 5) ? output : (audioIn ? audioIn() : 0);
        if (!audioRx.push(input)) audioSticky |= 1 << 6;
    }
    updateAudioInterrupts();
}

void Sa1111::updateDmaInterrupts(bool record) {
    const auto& engine = dma[record];
    const unsigned firstLine = record ? 33 : 32;
    setInterrupt(firstLine, (engine.control & 2) && (engine.control & dmaDone));
    setInterrupt(firstLine + 2, (engine.control & 2) && (engine.control & (dmaDone << 2)));
}

uint32_t Sa1111::dmaRegister(bool record, unsigned index, uint32_t value, uint32_t mask) {
    auto& engine = dma[record];
    if (index) {
        const unsigned buffer = (index - 1) / 2;
        if (index & 1) return engine.address[buffer] = merge(engine.address[buffer], value, mask & ~3u);
        return engine.count[buffer] = merge(engine.count[buffer], value, mask & 0x1ffc);
    }
    if (!mask) return engine.control;
    const uint32_t starts = dmaStart | (dmaStart << 2);
    const uint32_t commands = value & mask;
    engine.control = merge(engine.control, value, mask & 3);
    engine.control |= commands & starts;
    engine.control &= ~(commands & (dmaDone | (dmaDone << 2)));
    engine.control &= ~((commands & starts) >> 1);
    if (!(engine.control & 1)) {
        engine.active = false;
        engine.control &= ~(starts | dmaBuffer);
    } else if (!engine.active) {
        const uint32_t started = engine.control & starts;
        if (started == dmaStart) engine.control &= ~dmaBuffer;
        if (started == (dmaStart << 2)) engine.control |= dmaBuffer;
    }
    updateDmaInterrupts(record);
    return engine.control;
}

bool Sa1111::dmaReady(bool record) const {
    const auto& engine = dma[record];
    if (!audioEnabled() || (skcr & 8) || !(smcr & 2) || !(clocks[0] & 0x80) || !(engine.control & 1))
        return false;
    const unsigned slot = engine.control & dmaBuffer ? 1 : 0;
    if (!(engine.control & (dmaStart << (slot * 2)))) return false;
    if (!engine.active && !engine.count[slot]) return false;
    if (record) return audioRx.size && (engine.active || audioRx.size > ((audioControl0 >> 12) & 15));
    return !audioTx.full() && (engine.active || audioTx.size <= ((audioControl0 >> 8) & 15));
}

void Sa1111::dmaStep(bool record) {
    auto& engine = dma[record];
    const unsigned slot = engine.control & dmaBuffer ? 1 : 0;
    if (!engine.active) {
        engine.next = engine.address[slot];
        engine.remaining = engine.count[slot];
        engine.active = true;
    }
    uint32_t word = record ? audioRx.data[audioRx.head] : 0;
    if (!dmaAccess || !dmaAccess(engine.next, record, word)) return;
    if (record) audioRx.pop();
    else audioTx.push(word);
    engine.next += 4;
    engine.remaining -= 4;
    if (!engine.remaining) {
        engine.active = false;
        engine.control &= ~(dmaStart << (slot * 2));
        engine.control |= dmaDone << (slot * 2);
        engine.control ^= dmaBuffer;
        updateDmaInterrupts(record);
    }
    updateAudioInterrupts();
}

uint32_t Sa1111::audioRegister(uint32_t offset, uint32_t value, uint32_t mask) {
    if (offset >= 0x34 && offset < 0x5c) {
        const bool record = offset >= 0x48;
        return dmaRegister(record, (offset - (record ? 0x48 : 0x34)) / 4, value, mask);
    }
    switch (offset) {
        case 0:
            audioControl0 = merge(audioControl0, value, mask & 0xff0d);
            if (mask && (audioControl0 & 8)) resetAudio();
            return audioControl0;
        case 4: return audioControl1 = merge(audioControl1, value, mask & 0x3f);
        case 8: return audioControl2 = merge(audioControl2, value, mask & 0x7f);
        case 0xc: return audioStatus();
        case 0x10: return audioStatus() & 0xffff;
        case 0x18:
            audioSticky &= ~(value & mask & 0x30060);
            return 0;
        case 0x1c:
            if (mask & 255) {
                l3Address = value & 255;
                if ((audioControl1 & 2) && (clocks[0] & 8)) {
                    if (l3Write) l3Write(true, l3Address);
                    if ((l3Address & 3) == 1) {
                        l3Data = l3Read ? l3Read() : 255;
                        audioSticky |= 1 << 17;
                    }
                }
            }
            return l3Address;
        case 0x20:
            if (mask & 255) {
                l3Data = value & 255;
                if ((audioControl1 & 2) && (clocks[0] & 8)) {
                    if (l3Write) l3Write(false, l3Data);
                    audioSticky |= 1 << 16;
                }
            }
            return l3Data;
        case 0x24: case 0x28: case 0x2c: case 0x30: {
            auto& reg = acLink[(offset - 0x24) / 4];
            return reg = merge(reg, value, mask);
        }
        case 0x5c:
            for (unsigned bit = 0; bit < 7; ++bit)
                if (value & mask & (1 << bit)) pulseInterrupt(36 + bit);
            for (unsigned bit = 0; bit < 4; ++bit)
                if (value & mask & (1 << (8 + bit))) pulseInterrupt(32 + ((bit & 1) << 1) + (bit >> 1));
            return 0;
        default:
            if (offset >= 0x80 && offset <= 0xbc) {
                if (!mask) return audioRx.pop();
                audioTx.push(value & mask);
            }
            return 0;
    }
}

void Sa1111::updateDmaRequest(bool asserted) {
    if (requestingDma == asserted) return;
    requestingDma = asserted;
    if (dmaRequest) dmaRequest(asserted);
}

void Sa1111::schedule() {
    if (sspEnabled() && sspTx.size) {
        if (sspNext == inactive) sspNext = sspPeriod();
    } else sspNext = inactive;

    if (audioEnabled() && ((audioControl1 & 0x18) != 0x18)) {
        if (audioNext == inactive) audioNext = audioPeriod();
    } else audioNext = inactive;

    const bool ready = dmaAccess && (dmaReady(true) || dmaReady(false));
    updateDmaRequest(ready);
    if (ready) {
        if (dmaNext == inactive) dmaNext = dmaWordNs;
    } else dmaNext = inactive;
}

uint64_t Sa1111::nsToEvent() const {
    return std::min({sspNext, audioNext, dmaNext});
}

void Sa1111::advance(uint64_t ns) {
    while (ns) {
        const uint64_t step = std::min(nsToEvent(), ns);
        if (sspNext != inactive) sspNext -= step;
        if (audioNext != inactive) audioNext -= step;
        if (dmaNext != inactive) dmaNext -= step;
        ns -= step;
        if (!sspNext) {
            sspNext = inactive;
            sspStep();
        }
        if (!dmaNext) {
            dmaNext = inactive;
            if (!dmaGrant || dmaGrant()) {
                const bool record = dmaReady(true);
                if (record || dmaReady(false)) dmaStep(record);
            }
        }
        if (!audioNext) {
            audioNext = inactive;
            audioStep();
        }
        schedule();
    }
}

bool Sa1111::access(uint32_t offset, unsigned width, bool write, uint32_t& value) {
    if ((width != 1 && width != 2 && width != 4) || (offset & (width - 1)) || offset >= 0x2000)
        return false;
    const unsigned shift = (offset & 3) * 8;
    const uint32_t widthMask = UINT32_MAX >> (32 - width * 8);
    const uint32_t mask = write ? widthMask << shift : 0;
    const uint32_t data = write ? (value & widthMask) << shift : 0;
    const uint32_t reg = offset & ~3u;
    uint32_t result = 0;
    if (reg == 0) {
        const std::array<uint8_t, 3> before = {gpioLevels(Port::a), gpioLevels(Port::b), gpioLevels(Port::c)};
        const bool wasSleeping = sleeping();
        skcr = merge(skcr, data, mask & 0x3fff);
        if (wasSleeping != sleeping()) {
            if (wasSleeping) {
                for (auto& group : interrupts) {
                    group.pending |= group.wakePending;
                    group.wakePending = 0;
                }
            }
            for (unsigned index = 0; index < before.size(); ++index)
                notifyGpio(static_cast<Port>(index), before[index]);
            updateIrq();
        }
        result = skcr;
    } else if (reg == 4) {
        result = smcr = merge(smcr, data, mask & 0x3f);
    } else if (reg == 8) {
        result = 0x690cc211;
    } else if (reg >= 0x200 && reg <= 0x220) {
        constexpr std::array<uint32_t, 9> writeMask{0x1ff, 0x7fff, 0x7f, 0xff, 0xff, 1, 0xff, 1, 0xff};
        const unsigned index = (reg - 0x200) / 4;
        result = clocks[index] = merge(clocks[index], data, mask & writeMask[index]);
    } else if (reg >= 0x400 && reg <= 0x520) {
        auto& stored = usb[(reg - 0x400) / 4];
        result = stored = merge(stored, data, mask);
    } else if (reg >= 0x600 && reg <= 0x6bc) {
        result = audioRegister(reg - 0x600, data, mask);
    } else if (reg >= 0x800 && reg <= 0x87c) {
        result = sspRegister(reg - 0x800, data, mask);
    } else if ((reg >= 0xa00 && reg <= 0xa20) || (reg >= 0xc00 && reg <= 0xc20)) {
        auto& stored = ps2[(reg - 0xa00) / 0x200][(reg & 0x3f) / 4];
        result = stored = merge(stored, data, mask);
    } else if (reg >= 0x1000 && reg <= 0x102c) {
        result = gpioRegister(reg - 0x1000, data, mask & 255);
    } else if (reg >= 0x1600 && reg <= 0x1638) {
        result = interruptRegister(reg - 0x1600, data, mask);
    } else if (reg == 0x1800) {
        const uint32_t before = pccr;
        result = pccr = merge(pccr, data, mask & 255);
        if (cardReset) {
            for (unsigned socket = 0; socket < cards.size(); ++socket) {
                const uint32_t bit = 1 << socket;
                if ((before ^ pccr) & bit) cardReset(socket, pccr & bit);
            }
        }
    } else if (reg == 0x1804) {
        result = pcssr = merge(pcssr, data, mask & 3);
    } else if (reg == 0x1808) {
        result = cardStatus();
    }
    if (!write) value = (result >> shift) & widthMask;
    schedule();
    updateSspInterrupts();
    updateAudioInterrupts();
    return true;
}

template <class A> void Sa1111::visitState(A& a) {
    a.Do32(skcr).Do32(smcr).Do32(interruptTestSelect);
    a.DoBuffer32(clocks.data(), clocks.size()).DoBuffer32(usb.data(), usb.size());
    for (auto& port : ps2) a.DoBuffer32(port.data(), port.size());
    for (auto& port : gpio) {
        a.Do8(port.direction).Do8(port.output).Do8(port.input).Do8(port.sleepDirection).Do8(port.sleepOutput);
    }
    for (auto& group : interrupts) {
        a.Do32(group.raw).Do32(group.pending).Do32(group.wakePending).Do32(group.enable).Do32(group.polarity)
            .Do32(group.wakeEnable).Do32(group.wakePolarity).Do32(group.test);
    }
    for (auto& socket : cards) {
        a.DoBool(socket.present).DoBool(socket.ready).DoBool(socket.writeProtect).DoBool(socket.vs1)
            .DoBool(socket.vs2).DoBool(socket.bvd1).DoBool(socket.bvd2);
    }
    a.Do32(pccr).Do32(pcssr).DoBool(irq).DoBool(requestingDma);
    for (auto* fifo : {&sspTx, &sspRx, &audioTx, &audioRx}) {
        a.DoBuffer32(fifo->data.data(), fifo->data.size()).Do32(fifo->head).Do32(fifo->size)
            .Require(fifo->head < fifo->data.size() && fifo->size <= fifo->data.size(), "SA-1111 FIFO");
    }
    a.Do32(sspControl0).Do32(sspControl1).Do32(sspSticky);
    a.Do32(audioControl0).Do32(audioControl1).Do32(audioControl2).Do32(audioSticky);
    a.Do32(l3Address).Do32(l3Data).DoBuffer32(acLink.data(), acLink.size());
    for (auto& engine : dma) {
        a.DoBuffer32(engine.address.data(), engine.address.size()).DoBuffer32(engine.count.data(), engine.count.size())
            .Do32(engine.next).Do32(engine.remaining).Do32(engine.control).DoBool(engine.active)
            .Require(!(engine.remaining & 3) && engine.remaining <= 0x1ffc && (!engine.active || engine.remaining),
                     "SA-1111 audio DMA");
    }
    a.Do64(sspNext).Do64(audioNext).Do64(dmaNext)
        .Require(sspNext && audioNext && dmaNext, "SA-1111 event time");
}

void Sa1111::state(StateWriter& a) { visitState(a); }
void Sa1111::state(StateReader& a) { visitState(a); }
