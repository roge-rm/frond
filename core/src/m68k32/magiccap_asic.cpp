#include "magiccap_asic.h"

#include <algorithm>

namespace MagicCap {
namespace {

constexpr unsigned pendingBase = 0xb8;
constexpr unsigned enableBase = 0xc0;
constexpr unsigned interruptGroups = 4;
constexpr unsigned status = 0xd0;
constexpr unsigned counter = 0xd4;
constexpr unsigned unlock = 0xfe;
constexpr unsigned peripheralHz = 128000;
constexpr unsigned astroCounterDivider = 1000;
constexpr uint32_t counterMask = 0x1fffffff;
constexpr unsigned peripheralPendingBase = 0xb0;
constexpr unsigned peripheralEnableBase = 0xb4;
constexpr unsigned adcTimerPending = 0xb2;
constexpr unsigned timerCompare = 0xd8;
constexpr unsigned delayTicks = 0xdc;
constexpr unsigned delayControl = 0xde;
constexpr unsigned delayTickScale = 1024;
constexpr unsigned sentrySelect = 0xd2;
constexpr unsigned adcControl = 0xe0;
constexpr unsigned adcSelect = 0xe2;
constexpr unsigned adcData = 0xe4;
constexpr unsigned streamControlLow = 0x91;
constexpr uint8_t streamReadyHigh = 0x0c;
constexpr unsigned audioControl = 0x4e;
constexpr unsigned audioRate = 0x52;
constexpr uint16_t penDownInterrupt = 0x0002;
constexpr uint16_t adcInterrupt = 0x0040;
constexpr uint16_t timerInterrupt = 0x2000;
constexpr uint16_t delayInterrupt = 0x4000;

bool reached(uint32_t before, uint32_t after, uint32_t target) {
    const auto distance = (target - before) & counterMask;
    return distance && distance <= ((after - before) & counterMask);
}

}  // namespace

uint16_t Asic::readWord(unsigned offset) const {
    return (uint16_t(readByte(offset)) << 8) | readByte(offset + 1);
}

std::optional<Asic::Lcd> Asic::lcd() const {
    const auto control = readWord(0x40);
    if (!unlocked() || (control & 0x14) != 0x14 || readWord(0x44) != (envoy ? 0x2c : 0x26))
        return std::nullopt;

    // Start and end count longwords. Control bits 6–15 carry the page.
    const uint32_t page = uint32_t(control & 0xffc0) << 12;
    const auto geometry = readWord(0x46);
    return Lcd{page + uint32_t(readWord(0x48)) * 4, page + uint32_t(readWord(0x4a)) * 4,
               ((geometry & 0x7f) + 1u) * 4, (geometry >> 7) + 1u};
}

bool Asic::mapped(unsigned offset) const {
    if (astro && ((offset >= 0x4e && offset < 0x62) || (offset >= 0x64 && offset < 0x6e) ||
                  (offset >= 0x90 && offset < 0xa2) || (offset >= 0xd8 && offset < 0xe6) || (offset >= 0xee && offset < 0xf2)))
        return true;

    // Boot configuration, the interrupt banks and the power block.
    return offset < 0x08 || (offset >= 0x10 && offset < 0x38) ||
           (offset >= 0x40 && offset < 0x4c) || (offset >= 0xb0 && offset < 0xca) ||
           (offset >= 0xd0 && offset < 0xd8) || (offset >= 0xe6 && offset < 0xee) ||
           offset == 0xef;
}

uint8_t Asic::readByte(unsigned offset) const {
    if (astro && (offset == adcData || offset == adcData + 1))
        return offset == adcData ? adcSample >> 8 : adcSample;
    // Report ready while the boot-time modem command stream is enabled.
    if (astro && offset == adcTimerPending && (registers[streamControlLow] & 1))
        return registers[offset] | streamReadyHigh;
    if (offset >= counter && offset < counter + 4)
        return (astro ? counterTicks : ticks) >> (8 * (counter + 3 - offset));
    if (offset == status) return powerStatus >> 8;
    if (offset == status + 1) return powerStatus;
    return registers[offset];
}

void Asic::writeByte(unsigned offset, uint8_t value) {
    if (astro && offset >= peripheralPendingBase && offset < peripheralEnableBase) {
        registers[offset] &= ~value;
        return;
    }
    if (offset == status || offset == status + 1 ||
        (offset >= counter && offset < counter + 4))
        return;
    if (offset >= pendingBase && offset < enableBase)
        registers[offset] &= ~value;
    else
        registers[offset] = value;
}

std::optional<M68k32::BusResult> Asic::access(const M68k32::Access& request) {
    const unsigned offset = request.address - base;
    if (request.write && offset == unlock && request.size == M68k32::Size::word) {
        if (request.value == 0x4253)
            unlockPhase = 1;
        else if (unlockPhase == 1 && request.value == 0x5446)
            unlockPhase = 2;
        else if (unlockPhase == 2 && request.value == 0)
            unlockPhase = 3;
        else
            unlockPhase = 0;
        return M68k32::BusResult{};
    }

    const auto width = static_cast<unsigned>(request.size);
    if (!unlocked() || offset > bytes - width) return std::nullopt;
    for (unsigned i = 0; i < width; ++i)
        if (!mapped(offset + i)) return std::nullopt;

    uint32_t value = 0;
    for (unsigned i = 0; i < width; ++i) {
        if (request.write)
            writeByte(offset + i, request.value >> (8 * (width - 1 - i)));
        else
            value = (value << 8) | readByte(offset + i);
    }
    if (astro && request.write) updatePeripherals(offset, width);
    return M68k32::BusResult{value};
}

unsigned Asic::idleClocks(unsigned grant, uint32_t clockHz) const {
    if (!astro || (tickClock && tickClock != clockHz)) return 4;
    const auto constrain = [&](uint64_t distance) {
        if (!distance || distance > (uint64_t{grant} * peripheralHz + tickFraction) / clockHz)
            return;
        const auto clocks = (distance * clockHz - tickFraction + peripheralHz - 1) / peripheralHz;
        grant = unsigned(std::min<uint64_t>(grant, (clocks + 3) & ~uint64_t{3}));
    };
    if (registers[audioControl + 1] & 1) constrain((audioDeadline - ticks) & counterMask);
    if (adcRunning) constrain((adcDeadline - ticks) & counterMask);
    if (delayRunning) constrain((delayDeadline - ticks) & counterMask);
    if (compareArmed) {
        const auto distance = (readLong(timerCompare) - counterTicks) & counterMask;
        if (distance) constrain(uint64_t{distance} * astroCounterDivider - counterFraction);
    }
    return grant;
}

Asic::AudioEvents Asic::advance(unsigned cycles, uint32_t clockHz, bool capture, bool render) {
    AudioEvents audio;
    // Astro converts the free-running counter to milliseconds using 125/16.
    if (tickClock && tickClock != clockHz)
        tickFraction = tickFraction * clockHz / tickClock;
    tickClock = clockHz;
    tickFraction += uint64_t{cycles} * peripheralHz;
    const auto before = ticks;
    const auto elapsed = tickFraction / clockHz;
    ticks = (ticks + elapsed) & counterMask;
    if (astro && before != ticks) {
        const auto signal = [this](uint16_t bits) {
            registers[adcTimerPending] |= bits >> 8;
            registers[adcTimerPending + 1] |= bits;
        };
        if (envoy && audioEnabled()) {
            // Envoy's codec setup waits on the next sample-clock edge.
            const auto rate = audioRateHz();
            const auto prior = uint64_t{before} * rate % peripheralHz;
            if (prior + elapsed * rate >= peripheralHz)
                registers[peripheralPendingBase + 1] |= 0x10;
        }
        if (audioEnabled()) {
            const auto halfElapsed = reached(before, ticks, audioDeadline);
            if (render && speakerEnabled()) {
                const auto rate = audioRateHz();
                const auto samplesBefore = [rate](uint32_t distance) {
                    return std::min<uint64_t>(1024, (distance * uint64_t{rate} + peripheralHz - 1) / peripheralHz);
                };
                audio.ringHalf = audioHalf;
                audio.firstSample = 1024 - samplesBefore((audioDeadline - before) & counterMask);
                audio.endSample = halfElapsed ? 1024
                                              : 1024 - samplesBefore((audioDeadline - ticks) & counterMask);
            }
            if (halfElapsed) {
                registers[peripheralPendingBase + 1] |= audioHalf;
                audioHalf ^= 0x0c;
                audioDeadline = (audioDeadline + audioBlockTicks()) & counterMask;
            }
        }
        if (capture && audioEnabled()) {
            const auto rate = audioRateHz();
            const auto prior = uint64_t{before} * rate % peripheralHz;
            audio.inputSample = prior + elapsed * rate >= peripheralHz;
        }
        if (adcRunning && reached(before, ticks, adcDeadline)) {
            adcRunning = false;
            adcSample = samplePen();
            signal(adcInterrupt);
        }
        if (delayRunning && reached(before, ticks, delayDeadline)) {
            delayRunning = false;
            signal(delayInterrupt);
        }
        const auto beforeCounter = counterTicks;
        const auto divided = counterFraction + elapsed;
        counterTicks = (counterTicks + divided / astroCounterDivider) & counterMask;
        counterFraction = divided % astroCounterDivider;
        if (compareArmed && reached(beforeCounter, counterTicks, readLong(timerCompare))) {
            compareArmed = false;
            signal(timerInterrupt);
        }
    }
    tickFraction %= clockHz;
    return audio;
}

void Asic::raiseInterrupt(unsigned group, uint16_t bits) {
    if (group >= interruptGroups) return;
    const unsigned offset = pendingBase + 2 * group;
    registers[offset] |= bits >> 8;
    registers[offset + 1] |= bits;
}

uint32_t Asic::readLong(unsigned offset) const {
    return (uint32_t(readWord(offset)) << 16) | readWord(offset + 2);
}

uint16_t Asic::samplePen() const {
    // The ROM uses 0x0080 for the main pack and 0x0100 for the backup cell.
    if (envoy) {
        if (!(readWord(adcControl) & 0x8000)) {
            // The Envoy radio checks the main pack before it changes power state.
            return registers[adcData] == 0 && registers[adcData + 1] == 0x80 ? battery.main : 0;
        }
        switch (readWord(adcSelect) & 0x7f) {
            case 0x35: return penDown ? penY << 6 : 0;
            case 0x55: return penDown ? penX << 6 : 0;
            case 0x66: return penDown ? 0x4000 : 0;
            case 0x69:
                if (!penDown) return 0;
                if (penSample == PenSample::x) return penX << 6;
                if (penSample == PenSample::y) return penY << 6;
                return 0x4000;
            default: return battery.main << 6;
        }
    }
    if (!(registers[adcControl] & 0x80))
        return registers[adcData] == 1 && registers[adcData + 1] == 0 ? battery.backup : battery.main;
    if (!penDown) return 0;
    unsigned value = 0;
    switch (registers[adcSelect + 1] & 0x7f) {
        case 0x35: value = penY; break;
        case 0x69:
            switch (penSample) {
                case PenSample::pressure: value = 512; break;
                case PenSample::x: value = penX; break;
                case PenSample::y: value = penY; break;
            }
            break;
        case 0x55: value = penX; break;
        default: break;
    }
    return value << 6;
}

unsigned Asic::audioRateHz() const {
    switch (readWord(audioRate)) {
        case 0x0d20: return 7350;
        case 0x0c30: return 8820;
        case 0x0b40: return 11025;
        case 0x0a50: return 14700;
        case 0x0950: return 17640;
        default: return 22050;
    }
}

unsigned Asic::audioBlockTicks() const {
    // One event per half of the firmware's 4 KiB, 16-bit ring.
    return peripheralHz * 1024 / audioRateHz();
}

void Asic::updatePeripherals(unsigned offset, unsigned width) {
    const auto wrote = [offset, width](unsigned start, unsigned bytes) {
        return offset < start + bytes && offset + width > start;
    };
    if (wrote(audioControl, 2)) {
        audioHalf = 4;
        audioDeadline = (ticks + audioBlockTicks()) & counterMask;
    }
    if (wrote(timerCompare, 4)) compareArmed = true;
    if (wrote(delayControl, 2)) {
        delayRunning = readWord(delayControl) & 1;
        delayDeadline = (ticks + (readWord(delayTicks) + 1u) * delayTickScale) & counterMask;
    }
    if (envoy && wrote(sentrySelect, 2) && (readWord(sentrySelect) & 1)) {
        if (sentryBytes == 3) sentryLatch = sentryShift;
        sentryShift = 0;
        sentryBytes = 0;
    }
    if (wrote(adcData, 2)) {
        // The Sentry shares the converter data register. D2 bit 0
        // latches the three bytes written with E0 set to serial mode.
        if (envoy && wrote(adcData + 1, 1) && readWord(adcControl) == 1 &&
            !(readWord(sentrySelect) & 1)) {
            if (sentryBytes < 3) {
                sentryShift = (sentryShift << 8) | registers[adcData + 1];
            }
            if (sentryBytes < 4) ++sentryBytes;
        }
        if ((registers[adcSelect + 1] & 0x7f) == 0x69) {
            // The pen-down sequence reads pressure with hold set, then scans X and Y.
            if (registers[adcData] & 0x10)
                penSample = PenSample::pressure;
            else
                penSample = penSample == PenSample::x ? PenSample::y : PenSample::x;
        }
        adcDeadline = (ticks + 2) & counterMask;
        adcRunning = true;
    }
}

Asic::EnvoyDisplay Asic::envoyDisplay() const {
    return {bool(sentryLatch & 0x200), bool(sentryLatch & 0x400),
            bool(sentryLatch & 0x40), bool(sentryLatch & 0x80),
            static_cast<uint8_t>(sentryLatch >> 13)};
}

void Asic::setPen(unsigned x, unsigned y, bool down) {
    penX = std::min(x, 1023u);
    penY = std::min(y, 1023u);
    if (down && !penDown) registers[adcTimerPending + 1] |= penDownInterrupt;
    penDown = down;
}

bool Asic::setPowerButton(bool down) {
    constexpr uint16_t button = 2;
    if (down == bool(powerStatus & button)) return false;
    powerStatus ^= button;
    raiseInterrupt(0, down ? 2 : 1);
    return true;
}

void Asic::setLockSwitch(bool locked) {
    constexpr uint16_t lock = 4;
    if (locked == bool(powerStatus & lock)) return;
    powerStatus ^= lock;
    raiseInterrupt(0, locked ? 8 : 4);
}

void Asic::magicBusInterrupt(bool asserted) {
    registers[adcTimerPending] |= asserted ? 2 : 1;
}

void Asic::magicBusReceiveComplete() {
    registers[adcTimerPending] |= 4;
}

void Asic::infraredInterrupt(uint16_t bits) {
    registers[peripheralPendingBase] |= bits >> 8;
    registers[peripheralPendingBase + 1] |= bits;
}

bool Asic::peripheralInterruptPending() const {
    if (!astro) return false;
    for (unsigned i = 0; i < 4; ++i)
        if (registers[peripheralPendingBase + i] & registers[peripheralEnableBase + i])
            return true;
    return false;
}

bool Asic::interruptPending() const {
    for (unsigned i = 0; i < 2 * interruptGroups; ++i)
        if (registers[pendingBase + i] & registers[enableBase + i]) return true;
    return false;
}

}  // namespace MagicCap
