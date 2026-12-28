#include "soc_SA11x0.h"

#include <algorithm>
#include <utility>

#include "sa1100_cost.h"

namespace {
constexpr uint64_t billion = 1'000'000'000, ostHz = 3'686'400, rtcHz = 32768;
constexpr uint32_t gpioMask = 0x0fffffff, rtcAlarmWake = 1u << 31;

bool reg(bool write, uint32_t& value, uint32_t& storage, uint32_t mask = UINT32_MAX) {
    if (write) storage = value & mask;
    else value = storage;
    return true;
}

bool readOnly(bool write, uint32_t& value, uint32_t data) {
    if (write) return false;
    value = data;
    return true;
}

bool statusReg(bool write, uint32_t& value, uint32_t& storage) {
    if (write) storage &= ~value;
    else value = storage;
    return true;
}

uint64_t distance(uint32_t counter, uint32_t match) {
    const uint32_t diff = match - counter;
    return diff ? diff : (uint64_t(1) << 32);
}

uint64_t ticksIn(uint64_t ns, uint64_t rate, uint64_t& rest) {
    const uint64_t ticks = ns / billion * rate;
    const uint64_t fraction = ns % billion * rate + rest;
    rest = fraction % billion;
    return ticks + fraction / billion;
}

uint64_t nsUntil(uint64_t ticks, uint64_t rate, uint64_t rest) {
    return (ticks * billion - rest + rate - 1) / rate;
}
}

void Sa11x0::reset(Reset cause, uint32_t seconds) {
    const bool cold = cause == Reset::hardware;
    if (cold) {
        osCount = osRemainder = rtcRemainder = rtcTicks = rtcAlarm = rtcStatus = 0;
        rtcCount = seconds;
        rtcTrim = 0;
        pmStatus = scratchPad = pll = gpioSleep = pmConfig = 0;
        wakeEnable = 3;
        resetStatus = 0;
    }
    if (cause == Reset::sleep) pmStatus |= 0x18;
    // The resume code reads the GPIO edge that caused the sleep reset.
    if (cause != Reset::sleep) gpioOut = gpioDir = gpioAlt = gpioRise = gpioFall = gpioEdge = 0;
    interruptMask = interruptLevel = interruptControl = 0;
    osStatus = osEnable = watchdog = 0;
    std::fill(std::begin(osMatch), std::end(osMatch), 0);
    resetStatus |= uint32_t(cause);
    resetPending = Reset::none;
    sleep = false;
    ppDirection = ppLevel = ppAssign = ppSleep = testControl = 0;
    if (cause == Reset::software || cause == Reset::watchdog) {
        memory[4] = memory[5] = memory[6] = memory[11] = memory[12] = 0;
    } else {
        std::fill(std::begin(memory), std::end(memory), 0);
    }
    std::fill(std::begin(usb), std::end(usb), 0);
    if (liveDmaUsb) udc = {};
    for (auto& channel : dma) std::fill(std::begin(channel), std::end(channel), 0);
    for (auto& uart : uarts) uart = {};
    std::fill(std::begin(serialHostLeft), std::end(serialHostLeft), 0);
    std::fill(std::begin(gpClock), std::end(gpClock), 0);
    std::fill(std::begin(hssp), std::end(hssp), 0);
    std::fill(std::begin(mcp), std::end(mcp), 0);
    mcpCommand = 0;
    mcpLeft = 0;
    mcpAudio = {};
    hsspControl = mcpControl = sspControl[0] = sspControl[1] = sspStatus = 0;
    sspTx.clear();
    sspRx.clear();
    sspLeft = 0;
    lcd = {};
}

Sa11x0::Reset Sa11x0::takeReset() {
    return std::exchange(resetPending, Reset::none);
}

uint32_t Sa11x0::cpuHz() const {
    return sa1100ClockHz(pll);
}

uint32_t Sa11x0::pending() const {
    const uint32_t gpio = (gpioEdge & 0x7ff) | ((gpioEdge & ~0x7ff) ? 1u << 11 : 0);
    const uint32_t rtc = (((rtcStatus >> 2) & rtcStatus & 1) << 31) |
                         (((rtcStatus >> 2) & rtcStatus & 2) << 29);
    const uint32_t serial = (uartSelected(0) && uarts[0].interrupt() ? 1u << 15 : 0) |
                            (uartSelected(1) && uarts[1].interrupt() ? 1u << 16 : 0) |
                            (uarts[2].interrupt() ? 1u << 17 : 0);
    const bool ssp = (sspControl[0] & 0x80) &&
                     (((sspControl[1] & 1) && sspRx.size() >= 4) ||
                      ((sspControl[1] & 2) && sspTx.size() <= 4) || sspStatus);
    const uint32_t usbIrq = liveDmaUsb && udc.interrupt() ? 1u << 13 : 0;
    const uint32_t audioIrq = mcpAudioTransfer && mcpAudio.interrupt(mcp[0]) ? 1u << 18 : 0;
    return gpio | rtc | (osStatus << 26) | serial | dmaInterrupts() | usbIrq | audioIrq | (ssp ? 1u << 19 : 0) |
           (lcd.interrupt() ? 1u << 12 : 0);
}

uint32_t Sa11x0::peripheralPins() const {
    const unsigned port1 = (gpClock[0] & 1) && !(ppAssign & (1u << 12)) ? uarts[0].control[3] & 3 : 0;
    const unsigned port2 = (hssp[0] & 1) ? (hssp[0] >> 3) & 3 : uarts[1].control[3] & 3;
    const unsigned port3 = uarts[2].control[3] & 3;
    const auto disabled = [](unsigned port) { return ((port & 1) ? 0u : 2u) | ((port & 2) ? 0u : 1u); };
    const bool serial4 = (sspControl[0] & 0x80) || (mcp[0] & (1 << 16));
    return (lcd.on() || lcd.frameLeft ? 0 : 1) | (disabled(port1) << 12) |
           (disabled(port2) << 14) | (disabled(port3) << 16) | (serial4 ? 0 : 1u << 18);
}

void Sa11x0::setGpio(unsigned pin, bool level, bool detectEdge) {
    if (pin >= 28) return;
    const uint32_t bit = 1u << pin;
    if (!!(gpioIn & bit) == level) return;
    if (level) gpioIn |= bit;
    else gpioIn &= ~bit;
    if (!detectEdge || (gpioDir & bit) || !((level ? gpioRise : gpioFall) & bit)) return;
    gpioEdge |= bit;
    if (sleep && (wakeEnable & bit)) resetPending = Reset::sleep;
}

bool Sa11x0::gpioDrivingLow(unsigned pin) const {
    return pin < 28 && (gpioDir & (1u << pin)) && !gpioLevel(pin);
}

bool Sa11x0::gpioLevel(unsigned pin) const {
    if (pin >= 28) return false;
    const uint32_t bit = 1u << pin;
    return ((gpioDir & bit) ? ((sleep || (pmStatus & 0x10)) ? gpioSleep : gpioOut) : gpioIn) & bit;
}

uint64_t Sa11x0::osCounterAfter(uint64_t ns) const {
    uint64_t rest = osRemainder;
    return osCount + ticksIn(ns, ostHz, rest);
}

bool Sa11x0::advanceOst(uint64_t ns) {
    const uint64_t ticks = ticksIn(ns, ostHz, osRemainder);
    if (!ticks) return false;
    const uint32_t enabled = osEnable & ~osStatus;
    const uint32_t oldStatus = osStatus;
    if (enabled || watchdog) {
        for (unsigned n = 0; n < 4; ++n) {
            if (ticks < distance(osCount, osMatch[n])) continue;
            osStatus |= enabled & (1u << n);
            if (n == 3 && watchdog) resetPending = Reset::watchdog;
        }
    }
    osCount += uint32_t(ticks);
    return osStatus != oldStatus;
}

void Sa11x0::forwardClock(uint64_t seconds) {
    if (seconds) rtcStatus |= 2;
    const bool wake = sleep && (wakeEnable & rtcAlarmWake);
    if (seconds >= distance(rtcCount, rtcAlarm)) {
        if (rtcStatus & 4) rtcStatus |= 1;
        if (wake) resetPending = Reset::sleep;
    }
    rtcCount += uint32_t(seconds);
}

bool Sa11x0::advanceRtc(uint64_t ns) {
    const uint64_t ticks = ticksIn(ns, rtcHz, rtcRemainder);
    const uint32_t divisor = (rtcTrim & 0xffff) + 1;
    const uint64_t elapsed = ticks + rtcTicks;
    if (elapsed < divisor) {
        rtcTicks = uint32_t(elapsed);
        return false;
    }
    const uint64_t seconds = elapsed / divisor;
    rtcTicks = uint32_t(elapsed % divisor);
    const uint32_t oldStatus = rtcStatus;
    rtcStatus |= 2;
    // PWER enables the alarm as a wake source independently of RTSR.ALE.
    const bool alarmWakes = sleep && (wakeEnable & rtcAlarmWake);
    const bool alarmInterrupt = rtcStatus & 4;
    if ((alarmInterrupt || alarmWakes) && seconds >= distance(rtcCount, rtcAlarm)) {
        if (alarmInterrupt) rtcStatus |= 1;
        if (alarmWakes) resetPending = Reset::sleep;
    }
    rtcCount += uint32_t(seconds);
    return rtcStatus != oldStatus;
}

bool Sa11x0::advance(uint64_t ns) {
    if (!ns) return false;
    const bool rtcChanged = advanceRtc(ns);
    if (sleep) return rtcChanged;
    const bool timerChanged = advanceOst(ns);
    const uint32_t oldLcd = lcd.status;
    if (lcd.frameLeft) lcd.advance(ns, cpuHz());
    uint64_t audioNs = ns;
    bool audioChanged = false;
    if (mcpLeft) {
        if (ns >= mcpLeft) {
            if (mcpAudioTransfer) audioChanged = mcpAudio.advance(mcpLeft, mcpAudioTransfer);
            audioNs -= mcpLeft;
            mcpLeft = 0;
            const bool write = mcpCommand & 0x10000;
            const unsigned reg = (mcpCommand >> 17) & 15;
            mcp[4] = (reg << 17) | mcpCodec(reg, write, mcpCommand & 0xffff);
            mcp[6] |= write ? 0x1000 : 0x2000;
            if (mcpAudioTransfer && write && (reg == 8 || (reg == 7 && mcpAudioDirections))) {
                // The MCP and codec start their sampling counters together at this write.
                if (mcpAudioDirections) {
                    const auto directions = mcpAudioDirections();
                    mcpAudio.directions(directions.play, directions.record);
                } else {
                    mcpAudio.directions(mcpCommand & 0x8000, mcpCommand & 0x4000);
                }
                audioChanged = true;
            }
        } else {
            mcpLeft -= ns;
        }
    }
    if (mcpAudioTransfer) audioChanged |= mcpAudio.advance(audioNs, mcpAudioTransfer);
    const bool serialChanged = advanceSerial(ns);
    const bool dmaChanged = serviceDma();
    return rtcChanged || timerChanged || serialChanged || dmaChanged || audioChanged || oldLcd != lcd.status;
}

uint64_t Sa11x0::nsToEvent() const {
    if (resetPending != Reset::none) return 0;
    uint64_t next = UINT64_MAX;
    const uint64_t divisor = (rtcTrim & 0xffff) + 1;
    if (!sleep && (rtcStatus & 8) && !(rtcStatus & 2))
        next = nsUntil(divisor - rtcTicks, rtcHz, rtcRemainder);
    const bool alarmCanSignal = sleep ? (wakeEnable & rtcAlarmWake) : (rtcStatus & 4) && !(rtcStatus & 1);
    if (alarmCanSignal) {
        const uint64_t untilAlarm = distance(rtcCount, rtcAlarm) * divisor;
        next = std::min(next, untilAlarm <= 8 * rtcHz ? nsUntil(untilAlarm - rtcTicks, rtcHz, rtcRemainder)
                                                    : 8 * billion);
    }
    if (sleep) return next;
    if (osEnable || watchdog) {
        for (unsigned n = 0; n < 4; ++n)
            if (((osEnable & ~osStatus) & (1u << n)) || (n == 3 && watchdog))
                next = std::min(next, nsUntil(distance(osCount, osMatch[n]), ostHz, osRemainder));
    }
    if (lcd.frameLeft) next = std::min(next, lcd.frameLeft);
    if (mcpLeft) next = std::min(next, mcpLeft);
    if (mcpAudioTransfer) next = std::min(next, mcpAudio.nsToEvent());
    return std::min(next, serialEvent());
}

bool Sa11x0::accessTimers(uint32_t address, bool write, uint32_t& value) {
    switch (address) {
        case 0x90000000: case 0x90000004: case 0x90000008: case 0x9000000c:
            return reg(write, value, osMatch[(address >> 2) & 3]);
        case 0x90000010:
            if (!write) value = osCount;
            else {
                osCount = value;
                // Writing the counter can put it directly at a match.
                for (unsigned n = 0; n < 4; ++n)
                    if (osCount == osMatch[n]) osStatus |= osEnable & (1u << n);
                if (watchdog && osCount == osMatch[3]) resetPending = Reset::watchdog;
            }
            return true;
        case 0x90000014: return statusReg(write, value, osStatus);
        case 0x90000018:
            if (write) watchdog |= value & 1;
            else value = watchdog;
            return true;
        case 0x9000001c: return reg(write, value, osEnable, 15);
        case 0x90010000: return reg(write, value, rtcAlarm);
        case 0x90010004: return reg(write, value, rtcCount);
        case 0x90010008:
            if (write) {
                rtcTrim = value & 0x03ffffff;
                rtcTicks %= (rtcTrim & 0xffff) + 1;
            } else if (!write) value = rtcTrim;
            return true;
        case 0x90010010:
            if (write) rtcStatus = (rtcStatus & ~value & 3) | (value & 12);
            else value = rtcStatus;
            return true;
        default: return false;
    }
}

bool Sa11x0::accessSystem(uint32_t address, bool write, uint32_t& value) {
    switch (address) {
        case 0x90020000:
            if (!write) { value = sleep ? 1 : 0; return true; }
            if (value & 1) { sleep = true; pmStatus |= 1; }
            return true;
        case 0x90020004: return statusReg(write, value, pmStatus);
        case 0x90020008: return reg(write, value, scratchPad);
        case 0x9002000c: return reg(write, value, wakeEnable, 0x8fffffff);
        case 0x90020010: return reg(write, value, pmConfig, 15);
        case 0x90020014:
            if (write && !sa1100ClockHz(value)) return false;
            return reg(write, value, pll, 31);
        case 0x90020018: return reg(write, value, gpioSleep, gpioMask);
        case 0x9002001c: return readOnly(write, value, 1);
        case 0x90030000:
            if (!write) value = 0;
            else if (value & 1) resetPending = Reset::software;
            return true;
        case 0x90030004: return statusReg(write, value, resetStatus);
        case 0x90030008: return reg(write, value, testControl);
        case 0x90040000: {
            const uint32_t outputs = sleep || (pmStatus & 0x10) ? gpioSleep : gpioOut;
            if (!write) value = (gpioIn & ~gpioDir) | (outputs & gpioDir);
            return true; // The pin level register ignores writes.
        }
        case 0x90040004: return reg(write, value, gpioDir, gpioMask);
        case 0x90040008:
            if (write) gpioOut |= value & gpioMask;
            else value = 0;
            return true;
        case 0x9004000c:
            if (write) gpioOut &= ~value;
            else value = 0;
            return true;
        case 0x90040010: return reg(write, value, gpioRise, gpioMask);
        case 0x90040014: return reg(write, value, gpioFall, gpioMask);
        case 0x90040018: return statusReg(write, value, gpioEdge);
        case 0x9004001c: return reg(write, value, gpioAlt, gpioMask);
        case 0x90050000: return readOnly(write, value, pending() & interruptMask & ~interruptLevel);
        case 0x90050004: return reg(write, value, interruptMask);
        case 0x90050008: return reg(write, value, interruptLevel);
        case 0x9005000c: return reg(write, value, interruptControl, 1);
        case 0x90050010: return readOnly(write, value, pending() & interruptMask & interruptLevel);
        case 0x90050020: return readOnly(write, value, pending());
        case 0x90060000: return reg(write, value, ppDirection, 0x3fffff);
        case 0x90060004: return reg(write, value, ppLevel, ppDirection);
        case 0x90060008: return reg(write, value, ppAssign);
        case 0x9006000c: return reg(write, value, ppSleep, 0x3fffff);
        case 0x90060010:
            if (!write) value = peripheralPins();
            return true; // PPFR flags are read-only.
        case 0x90060028: return reg(write, value, hsspControl);
        case 0x90060030:
            reg(write, value, mcpControl);
            if (write && mcpAudioTransfer) mcpAudio.updateClock(mcp[0], mcpControl, mcpExternalClock);
            return true;
        default: return false;
    }
}

bool Sa11x0::access(uint32_t address, unsigned width, bool write, uint32_t& value) {
    // SSP registers and UART data registers also accept accesses to their low byte or halfword.
    if (address & 3) return false;
    if (liveDmaUsb && address >= 0x80000000 && address <= 0x80000030) {
        const uint32_t offset = address - 0x80000000;
        const bool narrow = offset == 0x1c || offset == 0x28 || (offset == 0x20 && !write);
        if (width != 4 && !((width == 1 || width == 2) && narrow)) return false;
        return udc.access(offset, write, value);
    }
    if (width != 4) {
        const bool narrow = address == 0x80010014 || address == 0x80030014 || address == 0x80050014 ||
                            address == 0x80070060 || address == 0x80070064 ||
                            address == 0x8007006c || address == 0x80070074;
        if (!narrow || (width != 1 && width != 2)) return false;
        const uint32_t mask = width == 1 ? 0xff : 0xffff;
        uint32_t data = write ? value & mask : 0;
        // Preserve SCR when only the low byte of SSCR0 is written.
        if (write && address == 0x80070060 && width == 1) data |= sspControl[0] & 0xff00;
        if (!accessSerial(address, write, data)) return false;
        if (!write) value = data & mask;
        return true;
    }
    if (address >= 0x90000000 && address < 0x90020000) return accessTimers(address, write, value);
    if (address >= 0x90020000 && address < 0x90070000) return accessSystem(address, write, value);
    if (address >= 0x80000000 && address <= 0x80000030 && address != 0x80000024 && address != 0x8000002c)
        return reg(write, value, usb[(address - 0x80000000) >> 2]);
    if (address >= 0x80010000 && address < 0x80080000) return accessSerial(address, write, value);
    if (address >= 0xa0000000 && address <= (sa1110 ? 0xa0000030 : 0xa0000018))
        return reg(write, value, memory[(address - 0xa0000000) >> 2]);
    if (address >= 0xb0000000 && address < 0xb00000c0) {
        auto& channel = dma[(address - 0xb0000000) >> 5];
        const unsigned n = (address >> 2) & 7;
        if (dmaChannelLive(channel) || (n == 0 && write && dmaRequestLive((value >> 4) & 15)))
            return Sa1110Dma::access(channel, n, write, value);
        if (n == 1 || n == 2) {
            if (!write) return false;
            if (n == 1) channel[3] |= value & 0x7f;
            else channel[3] &= ~value;
            return true;
        }
        if (n == 3) return readOnly(write, value, channel[3]);
        return reg(write, value, channel[n]);
    }
    if (address >= 0xb0100000 && address <= 0xb0100028)
        return lcd.access(address - 0xb0100000, write, value, cpuHz());
    return false;
}

bool Sa11x0::accessCard(uint32_t address, unsigned width, bool write, uint32_t& value) {
    if (address < cardBase || address >= cardEnd || (width != 1 && width != 2 && width != 4)) return false;
    const unsigned slot = (address - cardBase) >> 28;
    const unsigned window = (address >> 26) & 3;
    if (window == 1) return false;
    const CardSpace space = window == 0 ? CardSpace::io : window == 2 ? CardSpace::attribute : CardSpace::memory;
    if (card && card(slot, space, address & 0x03ffffff, width, write, value)) return true;
    if (!write) value = UINT32_MAX;
    return true;
}
