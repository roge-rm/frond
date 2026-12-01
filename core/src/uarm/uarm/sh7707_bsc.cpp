#include "sh7707_bsc.h"

#include <algorithm>

namespace Sh7707 {
namespace {

constexpr uint32_t bcr1Address = 0xffffff60;
constexpr uint32_t bcr2Address = 0xffffff62;
constexpr uint32_t wcr1Address = 0xffffff64;
constexpr uint32_t wcr2Address = 0xffffff66;
constexpr uint32_t mcrAddress = 0xffffff68;
constexpr uint32_t dcrAddress = 0xffffff6a;
constexpr uint32_t pcrAddress = 0xffffff6c;
constexpr uint32_t rtcsrAddress = 0xffffff6e;
constexpr uint32_t rtcntAddress = 0xffffff70;
constexpr uint32_t rtcorAddress = 0xffffff72;
constexpr uint32_t rfcrAddress = 0xffffff74;
constexpr uint32_t bcr3Address = 0xffffff7e;

constexpr uint16_t endian = 0x0800;
constexpr uint8_t cmf = 0x80;
constexpr uint8_t cmie = 0x40;
constexpr uint8_t cks = 0x38;
constexpr uint8_t ovf = 0x04;
constexpr uint8_t ovie = 0x02;
constexpr uint8_t lmts = 0x01;
constexpr unsigned refreshDivisorShifts[] = {0, 2, 4, 6, 8, 10, 11, 12};
constexpr unsigned waitCounts[] = {0, 1, 2, 3, 4, 6, 8, 10};
constexpr unsigned burstPitch[] = {2, 2, 3, 4, 4, 6, 8, 10};
constexpr unsigned waitShifts[] = {0, 0, 3, 5, 7, 10, 13};

unsigned busArea(uint32_t address) { return (address >> 26) & 7; }
bool externalArea(unsigned area) { return area != 1 && area != 7; }

}  // namespace

Bsc::Bsc(unsigned area0Bytes, bool littleEndian)
    : area0Width(area0Bytes == 1 || area0Bytes == 4 ? area0Bytes : 2), bcr1(littleEndian ? endian : 0) {}

bool Bsc::read(uint32_t address, unsigned size, uint32_t& value) const {
    if (size != 2) return false;
    switch (address) {
        case bcr1Address: value = bcr1; return true;
        case bcr2Address: value = bcr2; return true;
        case bcr3Address: value = bcr3; return true;
        case wcr1Address: value = wcr1; return true;
        case wcr2Address: value = wcr2; return true;
        case mcrAddress: value = mcr; return true;
        case dcrAddress: value = dcr; return true;
        case pcrAddress: value = pcr; return true;
        case rtcsrAddress: value = rtcsr; return true;
        case rtcntAddress: value = rtcnt; return true;
        case rtcorAddress: value = rtcor; return true;
        case rfcrAddress: value = rfcr; return true;
        default: return false;
    }
}

bool Bsc::write(uint32_t address, unsigned size, uint32_t value) {
    if (size != 2) return false;
    const bool refreshKey = (value & 0xff00) == 0xa500;
    switch (address) {
        case bcr1Address:
            bcr1 = (bcr1 & endian) | (value & 0x17ff);
            updateRefreshMode();
            for (unsigned area : {2u, 3u})
                if (!dram(area)) selfRefreshExitAreas &= ~(1u << area);
            return true;
        case bcr2Address: bcr2 = value & 0x3ff0; return true;
        case bcr3Address: bcr3 = value & 0xbf3f; return true;
        case wcr1Address: wcr1 = value & 0x3ff3; return true;
        case wcr2Address: wcr2 = value; return true;
        case mcrAddress: setDramControl(mcr, value & 0xf37f); return true;
        case dcrAddress: setDramControl(dcr, value & 0xf35e); return true;
        case pcrAddress: pcr = value; return true;
        case rtcsrAddress:
            if (refreshKey) {
                if ((rtcsr ^ value) & cks) refreshPhase = 0;
                const uint8_t status = cmf | ovf;
                rtcsr = (value & ~status) | (rtcsr & value & status);
            }
            return true;
        case rtcntAddress:
            if (refreshKey) rtcnt = value;
            return true;
        case rtcorAddress:
            if (refreshKey) rtcor = value;
            return true;
        case rfcrAddress:
            if ((value & 0xfc00) == 0x9400) rfcr = value & 0x03ff;
            return true;
        default: return false;
    }
}

bool Bsc::dram(unsigned area) const {
    const unsigned type = (bcr1 >> 2) & 7;
    return (area == 3 && (type == 4 || type == 5)) || (area == 2 && type == 5);
}

bool Bsc::pcmcia(unsigned area) const {
    return (area == 5 && (bcr1 & 2)) || (area == 6 && (bcr1 & 1));
}

Bsc::RefreshMode Bsc::refreshMode(unsigned area) const {
    if (!dram(area)) return RefreshMode::disabled;
    const uint16_t control = area == 2 ? dcr : mcr;
    if (!(control & 4)) return RefreshMode::disabled;
    return control & 2 ? RefreshMode::selfRefresh : RefreshMode::casBeforeRas;
}

void Bsc::updateRefreshMode() {
    casBeforeRas = refreshMode(2) == RefreshMode::casBeforeRas || refreshMode(3) == RefreshMode::casBeforeRas;
}

void Bsc::setDramControl(uint16_t& control, uint16_t value) {
    const unsigned area = &control == &dcr ? 2 : 3;
    const bool wasSelfRefresh = refreshMode(area) == RefreshMode::selfRefresh;
    control = value;
    updateRefreshMode();
    if (refreshMode(area) == RefreshMode::selfRefresh) selfRefreshExitAreas &= ~(1u << area);
    else if (wasSelfRefresh) selfRefreshExitAreas |= 1u << area;
}

unsigned Bsc::pendingRefreshTicks() const {
    if (!selfRefreshExitAreas && !(rtcsr & cmf)) return 0;
    unsigned duration = 0;
    for (unsigned area : {2u, 3u}) {
        if (!(selfRefreshExitAreas & (1u << area)) &&
            (!(rtcsr & cmf) || refreshMode(area) != RefreshMode::casBeforeRas))
            continue;

        // TRc and TRr1 lead into the RAS assertion, then DRAM needs precharge.
        const uint16_t control = area == 2 ? dcr : mcr;
        const unsigned ras = 2 + ((control >> 8) & 3);
        const unsigned precharge = 1 + ((control >> 14) & 1);
        duration = std::max(duration, 2 + ras + precharge);
    }
    return duration;
}

unsigned Bsc::ticksUntilCompare() const {
    // After a match the counter restarts at zero. A zero compare wraps at 256.
    const unsigned untilMatch = (unsigned(rtcor) - rtcnt) & 0xff;
    return untilMatch ? untilMatch : 256;
}

uint64_t Bsc::clocksBeforeCompare(bool quarterClock) const {
    const unsigned shift = refreshDivisorShifts[(rtcsr & cks) >> 3];
    if (!shift) return UINT64_MAX;
    return ((ticksUntilCompare() << shift) - refreshPhase - 1) >> (quarterClock ? 2 : 0);
}

uint64_t Bsc::idleBusLimit(bool quarterClock) const {
    if (pendingRefreshTicks() || refreshBusy) return 0;
    return clocksBeforeCompare(quarterClock);
}

void Bsc::advanceRefreshTimer(uint64_t busCycles, bool quarterClock) {
    const unsigned shift = refreshDivisorShifts[(rtcsr & cks) >> 3];
    if (!shift) return;

    const unsigned quantumShift = quarterClock ? 2 : 0;
    const unsigned inputShift = shift - quantumShift;
    const unsigned inputMask = (1u << inputShift) - 1;
    const unsigned fraction = refreshPhase + ((busCycles & inputMask) << quantumShift);
    const uint64_t ticks = (busCycles >> inputShift) + (fraction >> shift);
    refreshPhase = fraction & ((1u << shift) - 1);
    if (!ticks) return;

    const unsigned untilMatch = ticksUntilCompare();
    if (ticks < untilMatch) {
        rtcnt = uint8_t(rtcnt + ticks);
        return;
    }

    const unsigned period = rtcor ? rtcor : 256;
    const uint64_t afterFirstMatch = ticks - untilMatch;
    const uint64_t matches = 1 + afterFirstMatch / period;
    rtcnt = afterFirstMatch % period;
    if ((rtcsr & (cmf | cmie)) == cmie) irqChanged = true;
    rtcsr |= cmf;

    const unsigned limit = rtcsr & lmts ? 512 : 1024;
    const unsigned untilOverflow = rfcr < limit ? limit - rfcr : 1;
    if (matches >= untilOverflow) {
        if ((rtcsr & (ovf | ovie)) == ovie) irqChanged = true;
        rtcsr |= ovf;
        rfcr = (matches - untilOverflow) % limit;
    } else {
        rfcr += matches;
    }
}

uint64_t Bsc::advance(uint64_t busCycles, bool quarterClock, bool busAvailable) {
    uint64_t started = 0;
    while (busCycles) {
        if (!refreshBusy && busAvailable) {
            refreshBusy = pendingRefreshTicks();
            if (refreshBusy) {
                ++started;
                selfRefreshExitAreas = 0;
                if (casBeforeRas) {
                    if (compareInterrupt()) irqChanged = true;
                    rtcsr &= ~cmf;
                }
            }
        }

        uint64_t span = busCycles;
        if (refreshBusy) {
            span = std::min<uint64_t>(span, refreshBusy);
            refreshBusy -= span;
        } else if (span > 1 && busAvailable && casBeforeRas) {
            const auto before = clocksBeforeCompare(quarterClock);
            if (span - 1 > before) span = before + 1;
        }
        advanceRefreshTimer(span, quarterClock);
        busCycles -= span;
    }
    return started;
}

bool Bsc::compareInterrupt() const { return (rtcsr & (cmf | cmie)) == (cmf | cmie); }

bool Bsc::overflowInterrupt() const { return (rtcsr & (ovf | ovie)) == (ovf | ovie); }

unsigned Bsc::busWidth(uint32_t physicalAddress) const {
    const unsigned area = busArea(physicalAddress);
    if (area == 0) return area0Width;
    if (!externalArea(area)) return 0;
    if (dram(2) && (area == 2 || area == 3)) return 2;
    const unsigned widths[] = {0, 1, 2, 4};
    return widths[(bcr2 >> (2 * area)) & 3];
}

unsigned Bsc::singleBeatWait(unsigned area, bool peripheralBus) const {
    const bool smallWaitField = area == 2 || area == 3;
    const unsigned field = (wcr2 >> waitShifts[area]) & (smallWaitField ? 3 : 7);
    if (dram(area)) {
        const unsigned delay = dramRowToColumn(area, peripheralBus) - 1;
        if (peripheralBus && (bcr3 & 0x8000)) return delay;
        return delay + std::max(1u, field);
    }
    if (pcmcia(area)) {
        const unsigned shift = area == 5 ? 2 : 0;
        const unsigned hold = (pcr >> shift) & 3;
        const unsigned setup = (pcr >> (shift + 4)) & 3;
        return waitCounts[field] + setup + hold;
    }
    return waitCounts[field];
}

unsigned Bsc::waitStates(uint32_t physicalAddress, unsigned size, bool peripheralBus) const {
    const unsigned width = busWidth(physicalAddress);
    if (!width || !size) return 0;
    const unsigned offset = physicalAddress & (width - 1);
    const unsigned beats = 1 + (uint64_t(size) + offset - 1) / width;
    return singleBeatWait(busArea(physicalAddress), peripheralBus) * beats;
}

unsigned Bsc::dramPrecharge(unsigned area, bool peripheralBus) const {
    if (peripheralBus && (bcr3 & 0x8000)) return 1 + ((bcr3 >> (area == 2 ? 4 : 12)) & 1);
    return 1 + (((area == 2 ? dcr : mcr) >> 14) & 1);
}

unsigned Bsc::dramRowToColumn(unsigned area, bool peripheralBus) const {
    if (peripheralBus && (bcr3 & 0x8000)) return 1 + ((bcr3 >> (area == 2 ? 2 : 10)) & 3);
    return 1 + (((area == 2 ? dcr : mcr) >> 12) & 3);
}

unsigned Bsc::accessCycles(uint32_t physicalAddress, unsigned size, bool write, bool peripheralBus) const {
    const unsigned width = busWidth(physicalAddress);
    if (!width || !size) return 0;
    const unsigned beats = 1 + ((physicalAddress & (width - 1)) + size - 1) / width;
    const unsigned area = busArea(physicalAddress);
    if (dram(area)) {
        const uint16_t control = area == 2 ? dcr : mcr;
        const unsigned row = dramRowToColumn(area, peripheralBus);
        const unsigned columnWait = (wcr2 >> waitShifts[area]) & 3;
        const bool shortPitch = peripheralBus && (bcr3 & 0x8000) && !columnWait;
        const unsigned column = shortPitch ? 1 : 1 + std::max(1u, columnWait);
        if (control & 0x40) return row + column * beats;
        return (row + column) * beats + dramPrecharge(area, peripheralBus) * (beats - 1);
    }

    const unsigned wait = singleBeatWait(area, peripheralBus);
    if (!write && beats > 1 && (area == 0 || area == 5 || area == 6)) {
        const unsigned shift = area == 0 ? 9 : area == 5 ? 7 : 5;
        const unsigned burst = (bcr1 >> shift) & 3;
        if (burst) {
            const unsigned beatsPerBurst = 2u << burst;
            const unsigned starts = (beats + beatsPerBurst - 1) / beatsPerBurst;
            const unsigned pitch = burstPitch[(wcr2 >> waitShifts[area]) & 7];
            return (2 + wait) * starts + pitch * (beats - starts);
        }
    }
    return (2 + wait) * beats;
}

unsigned Bsc::intercycleIdle(uint32_t previousAddress, bool previousWrite, uint32_t address, bool write,
                             bool peripheralBus) const {
    const unsigned previousArea = busArea(previousAddress);
    if (!externalArea(previousArea)) return 0;
    const bool sameArea = previousArea == busArea(address);
    const unsigned turnaround = sameArea && (previousWrite || !write) ? 0 :
                                std::max(1u, (wcr1 >> (2 * previousArea)) & 3u);
    if (!sameArea || !dram(previousArea)) return turnaround;
    return std::max(turnaround, dramPrecharge(previousArea, peripheralBus));
}

}  // namespace Sh7707
