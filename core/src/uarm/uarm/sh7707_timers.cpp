#include "sh7707_timers.h"

#include "sh7707_intc.h"

#include <algorithm>

namespace Sh7707 {

namespace {

constexpr uint32_t tmuBase = 0xfffffe90;
constexpr uint32_t rtcBase = 0xfffffec0;
constexpr uint32_t cmtBase = 0x04000070;
constexpr std::array<unsigned, 4> tmuDivisorShifts{2, 4, 6, 8};
constexpr std::array<unsigned, 4> cmtDivisorShifts{2, 3, 4, 6};
constexpr std::array<unsigned, 8> rtcPeriodShifts{0, 7, 9, 11, 13, 14, 15, 16};
constexpr std::array<uint8_t, 7> calendarMasks{0x7f, 0x7f, 0x3f, 0x07, 0x3f, 0x1f, 0xff};
constexpr std::array<unsigned, 12> monthLengths{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};

constexpr uint16_t underflowFlag = 0x100;
constexpr uint16_t captureFlag = 0x200;
constexpr uint16_t compareFlag = 0x80;
constexpr uint8_t rtcAlarmFlag = 0x01;
constexpr uint8_t rtcCarryFlag = 0x80;
constexpr uint8_t rtcCarryEnable = 0x10;
constexpr uint8_t rtcPeriodicFlag = 0x80;
constexpr unsigned rtcClockShift = 15;
constexpr unsigned rtcClock = 1u << rtcClockShift;

enum CalendarField : unsigned { second, minute, hour, weekday, day, month, year };

uint64_t dividerEdges(unsigned phase, uint64_t cycles, unsigned shift) {
    const unsigned mask = (1u << shift) - 1;
    return (cycles >> shift) + (((phase & mask) + (cycles & mask)) >> shift);
}

uint64_t cyclesBeforeEdge(unsigned phase, unsigned shift, uint64_t ticks = 1) {
    const unsigned mask = (1u << shift) - 1;
    return (ticks << shift) - (phase & mask) - 1;
}

bool edgeSelected(uint16_t control, bool high) {
    unsigned selection = (control >> 3) & 3;
    return selection >= 2 || high == (selection == 0);
}

unsigned fromBcd(uint8_t value) {
    return 10 * (value >> 4) + (value & 15);
}

uint8_t toBcd(unsigned value) {
    return uint8_t(((value / 10) << 4) | (value % 10));
}

bool validCmtAccess(uint32_t address, unsigned size) {
    return (size == 1 || size == 2 || size == 4) &&
           address >= cmtBase && address <= cmtBase + 8 - size &&
           (address & (size - 1)) == 0;
}

}  // namespace

void Timers::reset(bool powerOn) {
    // The battery-backed date and divider keep their state across either reset.
    const auto savedCalendar = calendar;
    const auto savedAlarm = alarm;
    const auto savedPhase = rtcPhase;
    const auto savedClockControl = rtcControl2;
    *this = Timers{};
    calendar = savedCalendar;
    rtcPhase = savedPhase;
    alarm = savedAlarm;
    if (powerOn) {
        for (auto& entry : alarm) entry &= 0x7f;
    } else {
        rtcControl2 = savedClockControl & 9;
    }
}

bool Timers::read(uint32_t address, unsigned size, uint32_t& value) {
    if (address >= tmuBase && address < rtcBase) return readTmu(address, size, value);
    if (address >= rtcBase && address <= rtcBase + 0x1e) return readRtc(address, size, value);
    if (address >= 0x80000000 && address < 0xc0000000) address &= 0x1fffffff;
    return readCmt(address, size, value);
}

bool Timers::write(uint32_t address, unsigned size, uint32_t value) {
    if (address >= tmuBase && address < rtcBase) return writeTmu(address, size, value);
    if (address >= rtcBase && address <= rtcBase + 0x1e) return writeRtc(address, size, value);
    if (address >= 0x80000000 && address < 0xc0000000) address &= 0x1fffffff;
    return writeCmt(address, size, value);
}

bool Timers::readTmu(uint32_t address, unsigned size, uint32_t& value) const {
    unsigned offset = address - tmuBase;
    if (size == 1 && offset == 0) {
        value = timerOutputControl;
    } else if (size == 1 && offset == 2) {
        value = timerStart;
    } else if (size == 4 && offset == 0x28) {
        value = timerCapture;
    } else if (offset >= 4 && offset < 0x28) {
        auto& channel = tmu[(offset - 4) / 12];
        unsigned reg = (offset - 4) % 12;
        if (size == 4 && reg == 0) value = channel.reload;
        else if (size == 4 && reg == 4) value = channel.counter;
        else if (size == 2 && reg == 8) value = channel.control;
        else return false;
    } else {
        return false;
    }
    return true;
}

bool Timers::writeTmu(uint32_t address, unsigned size, uint32_t value) {
    unsigned offset = address - tmuBase;
    if (size == 1 && offset == 0) {
        timerOutputControl = value & 1;
    } else if (size == 1 && offset == 2) {
        timerStart = value & 7;
    } else if (offset >= 4 && offset < 0x28) {
        unsigned index = (offset - 4) / 12;
        auto& channel = tmu[index];
        unsigned reg = (offset - 4) % 12;
        if (size == 4 && reg == 0) {
            channel.reload = value;
        } else if (size == 4 && reg == 4) {
            channel.counter = value;
        } else if (size == 2 && reg == 8) {
            unsigned controls = index == 2 ? 0xff : 0x3f;
            channel.control = (value & controls) |
                              (channel.control & value & (underflowFlag | captureFlag));
        } else {
            return false;
        }
    } else {
        return false;
    }
    return true;
}

bool Timers::TmuChannel::count(uint64_t ticks) {
    if (ticks <= counter) {
        counter -= uint32_t(ticks);
    } else {
        uint64_t afterUnderflow = ticks - counter - 1;
        counter = reload - uint32_t(afterUnderflow % (uint64_t(reload) + 1));
        const bool newInterrupt = (control & (underflowFlag | 0x20)) == 0x20;
        control |= underflowFlag;
        return newInterrupt;
    }
    return false;
}

void Timers::stopTmuPeripheralInputs() {
    for (unsigned i = 0; i < tmu.size(); ++i) {
        if (!tmuUsesRtc(i)) timerStart &= ~(1u << i);
    }
    tmuPhase = 0;
}

void Timers::enterStandby() {
    stopTmuPeripheralInputs();
    for (auto& channel : tmu) channel.control &= ~(underflowFlag | captureFlag);
    cmtPhase = 0;
}

void Timers::setTimerClockPin(bool high, bool tmuEnabled) {
    bool changed = timerClockHigh != high;
    timerClockHigh = high;
    if (!changed || timerOutputControl || !tmuEnabled) return;

    auto& captureChannel = tmu[2];
    if ((captureChannel.control & 0x80) &&
        (captureChannel.control & 7) <= 4 && edgeSelected(captureChannel.control, high)) {
        timerCapture = captureChannel.counter;
        captureChannel.control |= captureFlag;
        irqChanged = true;
    }

    for (unsigned i = 0; i < tmu.size(); ++i) {
        auto& channel = tmu[i];
        if ((timerStart & (1u << i)) && (channel.control & 7) == 5 &&
            edgeSelected(channel.control, high))
            irqChanged |= channel.count(1);
    }
}

bool Timers::tmuUsesRtc(unsigned channel) const {
    return channel < tmu.size() && (tmu[channel].control & 7) == 4;
}

bool Timers::tmuInterrupt(unsigned channel) const {
    constexpr uint16_t mask = underflowFlag | 0x20;
    return channel < tmu.size() && (tmu[channel].control & mask) == mask;
}

bool Timers::tmuCaptureInterrupt() const {
    constexpr uint16_t mask = captureFlag | 0xc0;
    return (tmu[2].control & mask) == mask;
}

uint32_t Timers::moduleInterrupts(bool tmuClock) const {
    uint32_t sources = 0;
    for (unsigned channel = 0; channel < tmu.size(); ++channel) {
        if (tmuInterrupt(channel) && (tmuClock || tmuUsesRtc(channel)))
            sources |= Intc::sourceBit(0x400 + channel * 0x20);
    }
    if (tmuClock && tmuCaptureInterrupt()) sources |= Intc::sourceBit(0x460);
    if (rtcAlarmInterrupt()) sources |= Intc::sourceBit(0x480);
    if (rtcPeriodicInterrupt()) sources |= Intc::sourceBit(0x4a0);
    if (rtcCarryInterrupt()) sources |= Intc::sourceBit(0x4c0);
    return sources;
}

bool Timers::readRtc(uint32_t address, unsigned size, uint32_t& value) const {
    if (size != 1 || (address & 1)) return false;

    unsigned index = (address - rtcBase) / 2;
    if (index == 0) value = (rtcPhase / 256) & 0x7f;
    else if (index <= 7) value = calendar[index - 1];
    else if (index <= 13) value = alarm[index - 8];
    else if (index == 14) value = rtcControl1;
    else value = rtcControl2;
    return true;
}

bool Timers::writeRtc(uint32_t address, unsigned size, uint32_t value) {
    if (size != 1 || (address & 1)) return false;

    unsigned index = (address - rtcBase) / 2;
    if (index == 0) return false;
    if (index <= 7) {
        calendar[index - 1] = value & calendarMasks[index - 1];
    } else if (index <= 13) {
        alarm[index - 8] = value & (0x80 | calendarMasks[index - 8]);
    } else if (index == 14) {
        rtcControl1 = (value & 0x98) | (rtcControl1 & value & rtcAlarmFlag);
    } else {
        rtcControl2 = value & 0xf9;
        if (value & 6) rtcPhase = 0;
        if (value & 4) {
            if (fromBcd(calendar[second]) >= 30) incrementMinute();
            calendar[second] = 0;
        }
    }
    return true;
}

bool Timers::rtcOscillatorEnabled() const {
    return (rtcControl2 & 8) != 0;
}

bool Timers::rtcAlarmInterrupt() const {
    return (rtcControl1 & 0x09) == 0x09;
}

bool Timers::rtcPeriodicInterrupt() const {
    return (rtcControl2 & rtcPeriodicFlag) != 0;
}

bool Timers::rtcCarryInterrupt() const {
    return (rtcControl1 & (rtcCarryFlag | rtcCarryEnable)) == (rtcCarryFlag | rtcCarryEnable);
}

void Timers::incrementSecond() {
    unsigned seconds = fromBcd(calendar[second]) + 1;
    calendar[second] = seconds < 60 ? toBcd(seconds) : 0;
    if (seconds >= 60) incrementMinute();
}

void Timers::incrementMinute() {
    unsigned minutes = fromBcd(calendar[minute]) + 1;
    calendar[minute] = minutes < 60 ? toBcd(minutes) : 0;
    if (minutes < 60) return;

    unsigned hours = fromBcd(calendar[hour]) + 1;
    calendar[hour] = hours < 24 ? toBcd(hours) : 0;
    if (hours < 24) return;

    calendar[weekday] = (calendar[weekday] + 1) % 7;
    unsigned date = fromBcd(calendar[day]) + 1;
    unsigned months = fromBcd(calendar[month]);
    unsigned years = fromBcd(calendar[year]);
    unsigned daysInMonth = months >= 1 && months <= 12 ? monthLengths[months - 1] : 31;
    if (months == 2 && years % 4 == 0) ++daysInMonth;
    calendar[day] = date <= daysInMonth ? toBcd(date) : 1;
    if (date <= daysInMonth) return;

    ++months;
    calendar[month] = months <= 12 ? toBcd(months) : 1;
    if (months > 12) calendar[year] = toBcd((years + 1) % 100);
}

void Timers::checkAlarm() {
    bool anyEnabled = false;
    for (unsigned i = 0; i < alarm.size(); ++i) {
        if (!(alarm[i] & 0x80)) continue;
        if ((alarm[i] & 0x7f) != calendar[i]) return;
        anyEnabled = true;
    }
    if (anyEnabled) {
        if ((rtcControl1 & 0x09) == 0x08) irqChanged = true;
        rtcControl1 |= rtcAlarmFlag;
    }
}

uint64_t Timers::advanceRtc(uint64_t cycles) {
    if (!rtcOscillatorEnabled() || !cycles) return 0;

    uint64_t timerTicks = dividerEdges(rtcPhase, cycles, 1);
    if (dividerEdges(rtcPhase, cycles, 8)) {
        if ((rtcControl1 & (rtcCarryFlag | rtcCarryEnable)) == rtcCarryEnable) irqChanged = true;
        rtcControl1 |= rtcCarryFlag;
    }

    unsigned periodShift = rtcPeriodShifts[(rtcControl2 >> 4) & 7];
    if (periodShift && !(rtcControl2 & rtcPeriodicFlag) && dividerEdges(rtcPhase, cycles, periodShift)) {
        rtcControl2 |= rtcPeriodicFlag;
        irqChanged = true;
    }

    uint64_t seconds = dividerEdges(rtcPhase, cycles, rtcClockShift);
    rtcPhase = uint16_t(rtcPhase + (cycles % (2 * rtcClock)));
    if (rtcControl2 & 1) {
        for (uint64_t i = 0; i < seconds; ++i) {
            incrementSecond();
            checkAlarm();
        }
    }
    return timerTicks;
}

bool Timers::readCmt(uint32_t address, unsigned size, uint32_t& value) {
    if (!validCmtAccess(address, size)) return false;

    unsigned offset = address - cmtBase;
    std::array<uint16_t, 4> registers{cmtStart, cmtControl, cmtCounter, cmtCompare};
    unsigned index = offset / 2;
    value = registers[index];
    if (size == 1) value = (value >> (8 * (offset & 1))) & 0xff;
    if (size == 4) value |= uint32_t(registers[index + 1]) << 16;
    if (offset <= 2 && offset + size > 2 && (cmtControl & compareFlag)) cmtFlagRead = true;
    return true;
}

void Timers::writeCmtRegister(unsigned index, uint16_t value) {
    switch (index) {
        case 0:
            cmtStart = value & 1;
            break;
        case 1:
            if (!(value & compareFlag) && cmtFlagRead) {
                cmtControl &= ~compareFlag;
                cmtFlagRead = false;
            }
            cmtControl = (cmtControl & compareFlag) | (value & 3);
            break;
        case 2:
            cmtCounter = value;
            break;
        case 3:
            cmtCompare = value;
            break;
    }
}

bool Timers::writeCmt(uint32_t address, unsigned size, uint32_t value) {
    if (!validCmtAccess(address, size)) return false;

    unsigned offset = address - cmtBase;
    unsigned index = offset / 2;
    if (size == 1) {
        std::array<uint16_t, 4> registers{cmtStart, cmtControl, cmtCounter, cmtCompare};
        unsigned shift = 8 * (offset & 1);
        value = (registers[index] & ~(0xffu << shift)) | ((value & 0xff) << shift);
    }
    writeCmtRegister(index, uint16_t(value));
    if (size == 4) writeCmtRegister(index + 1, uint16_t(value >> 16));
    return true;
}

unsigned Timers::cmtTicksUntilCompare() const {
    // The compare signal occurs on the input edge following equality.
    return uint16_t(cmtCompare - cmtCounter) + 1u;
}

uint64_t Timers::idlePeripheralLimit(bool tmuEnabled) const {
    uint64_t limit = UINT64_MAX;
    if (cmtStart)
        limit = cyclesBeforeEdge(cmtPhase, cmtDivisorShifts[cmtControl & 3], cmtTicksUntilCompare());

    if (!tmuEnabled) return limit;
    for (unsigned i = 0; i < tmu.size(); ++i) {
        const auto& channel = tmu[i];
        const unsigned select = channel.control & 7;
        if ((timerStart & (1u << i)) && select < tmuDivisorShifts.size() && !tmuInterrupt(i)) {
            limit = std::min(limit, cyclesBeforeEdge(tmuPhase, tmuDivisorShifts[select],
                                                    uint64_t(channel.counter) + 1));
        }
    }
    return limit;
}

uint64_t Timers::idleRtcLimit() const {
    if (!rtcOscillatorEnabled()) return UINT64_MAX;
    uint64_t limit = rtcControl2 & 1 ? cyclesBeforeEdge(rtcPhase, rtcClockShift) : UINT64_MAX;
    if ((rtcControl1 & rtcCarryEnable) && !rtcCarryInterrupt())
        limit = std::min(limit, cyclesBeforeEdge(rtcPhase, 8));
    const unsigned periodShift = rtcPeriodShifts[(rtcControl2 >> 4) & 7];
    if (periodShift && !rtcPeriodicInterrupt())
        limit = std::min(limit, cyclesBeforeEdge(rtcPhase, periodShift));

    for (unsigned i = 0; i < tmu.size(); ++i) {
        if ((timerStart & (1u << i)) && tmuUsesRtc(i) && !tmuInterrupt(i))
            limit = std::min(limit, cyclesBeforeEdge(rtcPhase, 1, uint64_t(tmu[i].counter) + 1));
    }
    return limit;
}

uint64_t Timers::advanceCmt(uint64_t cycles) {
    const unsigned phase = cmtPhase;
    cmtPhase = (cmtPhase + (cycles % 64)) % 64;
    if (!cmtStart) return 0;
    uint64_t ticks = dividerEdges(phase, cycles, cmtDivisorShifts[cmtControl & 3]);
    if (!ticks) return 0;

    const unsigned firstMatch = cmtTicksUntilCompare();
    if (ticks < firstMatch) {
        cmtCounter += uint16_t(ticks);
        return 0;
    }

    ticks -= firstMatch;
    unsigned period = cmtCompare + 1u;
    cmtCounter = uint16_t(ticks % period);
    cmtControl |= compareFlag;
    return 1 + ticks / period;
}

uint64_t Timers::advance(uint64_t peripheralCycles, uint64_t rtcCycles, bool tmuEnabled,
                        bool cmtEnabled) {
    uint64_t rtcTicks = advanceRtc(rtcCycles);
    for (unsigned i = 0; i < tmu.size(); ++i) {
        if (!(timerStart & (1u << i))) continue;
        auto& channel = tmu[i];
        unsigned select = channel.control & 7;
        if (select == 4) {
            irqChanged |= channel.count(rtcTicks);
        } else if (tmuEnabled && select < tmuDivisorShifts.size()) {
            irqChanged |= channel.count(dividerEdges(tmuPhase, peripheralCycles, tmuDivisorShifts[select]));
        }
    }
    if (tmuEnabled) tmuPhase = (tmuPhase + (peripheralCycles % 256)) % 256;
    return cmtEnabled ? advanceCmt(peripheralCycles) : 0;
}

}  // namespace Sh7707
