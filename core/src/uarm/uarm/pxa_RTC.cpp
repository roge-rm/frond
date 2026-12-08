//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_RTC.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"
#include "timeutil.h"

#define PXA_RTC_BASE 0x40900000UL
#define PXA_RTC_SIZE 0x00001000UL

#define SAVESTATE_VERSION 4

struct PxaRtc {
    struct PxaIc *ic;

    uint64_t lastAlarmCheck;
    uint32_t counterOffset;
    bool unixEpoch;
    uint32_t (*guestSeconds)(void*);
    void* guestClockContext;
    bool calendarEnabled;
    bool calendarSet;
    bool calendarDatePending;
    uint32_t calendarTime, calendarDate, stagedDate, calendarAnchor;
    bool hostTimed;  // a guest-clock RTC counting the host's Palm-epoch time instead

    uint32_t RTAR;  // RTC alarm
    uint32_t RTTR;  // RTC trim - we ignore this alltogether
    uint32_t RTSR;  // RTC status
    void (*wakeCallback)(void*);
    void* wakeContext;
    uint32_t calendarAlarms[4];

    template <typename T>
    void DoSaveLoad(T &chunkHelper, uint32_t version) {
        uint8_t legacyStatus = uint8_t(RTSR);
        if (version == 0) {
            uint32_t lastSeenTime = 0, RCNR = 0;
            chunkHelper.Do32(lastSeenTime).Do32(RCNR).Do32(RTAR).Do32(RTTR).Do8(legacyStatus);
        } else {
            chunkHelper.Do32(RTAR).Do32(RTTR);
            if (version >= 4) chunkHelper.Do32(RTSR);
            else chunkHelper.Do8(legacyStatus);
            chunkHelper.Do64(lastAlarmCheck);
        }
        if (version < 4) RTSR = legacyStatus;
        if (version >= 2) chunkHelper.Do32(counterOffset);
        if (version >= 3)
            chunkHelper.DoBool(calendarSet).DoBool(calendarDatePending)
                .Do32(calendarTime).Do32(calendarDate).Do32(stagedDate).Do32(calendarAnchor);
        for (auto& alarm : calendarAlarms) {
            if (version >= 4) chunkHelper.Do32(alarm);
            else alarm = 0;
        }
    }
};

static uint32_t pxaRtcAlarmFlags(const PxaRtc* rtc) {
    return rtc->calendarEnabled ? 0x51 : 1;
}

static void pxaRtcPrvUpdateInterrupts(struct PxaRtc *rtc) {
    pxaIcInt(rtc->ic, PXA_I_RTC_ALM, !!(rtc->RTSR & pxaRtcAlarmFlags(rtc)));
    pxaIcInt(rtc->ic, PXA_I_RTC_HZ, !!(rtc->RTSR & 2));
}

uint32_t (*pxaRtcUnixNow)() = nullptr;

static uint32_t pxaRtcHostNow() { return pxaRtcUnixNow ? pxaRtcUnixNow() : uint32_t(std::time(nullptr)); }

static bool pxaRtcWritableCounter(const PxaRtc* rtc) {
    return rtc->unixEpoch || rtc->guestSeconds;
}

static uint32_t pxaRtcSourceSeconds(const PxaRtc* rtc) {
    if (rtc->guestSeconds)
        return rtc->hostTimed ? uint32_t(palmEpochSeconds()) : rtc->guestSeconds(rtc->guestClockContext);
    return pxaRtcHostNow();
}

static uint64_t pxaRtcCounter(const PxaRtc* rtc) {
    return pxaRtcWritableCounter(rtc) ? pxaRtcSourceSeconds(rtc) + rtc->counterOffset : palmEpochSeconds();
}

void pxaRtcEnableCalendar(PxaRtc* rtc) { rtc->calendarEnabled = true; }

static unsigned daysInMonth(unsigned year, unsigned month) {
    constexpr uint8_t days[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0)) return 29;
    return month >= 1 && month <= 12 ? days[month - 1] : 31;
}

static void pxaRtcSyncCalendar(PxaRtc* rtc) {
    if (!rtc->calendarSet) return;
    const uint32_t now = pxaRtcSourceSeconds(rtc);
    const uint32_t elapsed = now - rtc->calendarAnchor;
    if (!elapsed) return;
    rtc->calendarAnchor = now;

    const uint32_t time = rtc->calendarTime;
    const uint64_t seconds = uint64_t(elapsed) + (time & 63) +
        ((time >> 6) & 63) * 60 + ((time >> 12) & 31) * 3600;
    const uint32_t days = seconds / 86400;
    const uint32_t today = seconds % 86400;
    uint32_t weekday = (time >> 17) & 7;
    uint32_t month = (rtc->calendarDate >> 5) & 15;
    uint32_t year = rtc->calendarDate >> 9;
    uint32_t date = rtc->calendarDate & 31;
    for (uint32_t i = 0; i < days; ++i) {
        weekday = weekday == 7 ? 1 : weekday + 1;
        if (++date > daysInMonth(year, month)) {
            date = 1;
            if (++month == 13) {
                month = 1;
                year = (year + 1) & 0xfff;
            }
        }
    }
    const uint32_t week = days ? (date - 1) / 7 + 1 : (time >> 20) & 7;
    rtc->calendarDate = (year << 9) | (month << 5) | date;
    rtc->calendarTime = (week << 20) | (weekday << 17) | ((today / 3600) << 12) |
        (((today / 60) % 60) << 6) | (today % 60);
}

static void pxaRtcAlarmMatch(PxaRtc* rtc) {
    if (rtc->RTSR & 0x04) rtc->RTSR |= 1;
    // PXA27x 21.4.6.2: sleep wake is independent of RTSR[ALE].
    if (rtc->wakeCallback && (!rtc->calendarEnabled || (rtc->RTSR & 4)))
        rtc->wakeCallback(rtc->wakeContext);
}

static void pxaRtcPrvUpdateAlarm(struct PxaRtc *rtc) {
    const uint64_t now = pxaRtcCounter(rtc);
    if (pxaRtcWritableCounter(rtc)) {
        // Compare elapsed counts so a match can cross the 32-bit counter rollover.
        const uint32_t elapsed = now - rtc->lastAlarmCheck;
        const uint32_t untilMatch = rtc->RTAR - rtc->lastAlarmCheck;
        if (elapsed < 0x80000000 && untilMatch && untilMatch <= elapsed) pxaRtcAlarmMatch(rtc);
        rtc->lastAlarmCheck = now;
    } else if (rtc->lastAlarmCheck < rtc->RTAR) {
        if (now >= rtc->RTAR) pxaRtcAlarmMatch(rtc);
        rtc->lastAlarmCheck = now;
    }

    pxaIcInt(rtc->ic, PXA_I_RTC_ALM, !!(rtc->RTSR & pxaRtcAlarmFlags(rtc)));
}

PxaRtcRetained pxaRtcRetained(const PxaRtc* rtc) {
    return {rtc->lastAlarmCheck, rtc->counterOffset, rtc->RTAR, rtc->RTTR, uint8_t(rtc->RTSR)};
}

void pxaRtcRestoreRetained(PxaRtc* rtc, const PxaRtcRetained& retained) {
    rtc->lastAlarmCheck = retained.lastAlarmCheck;
    rtc->counterOffset = retained.counterOffset;
    rtc->RTAR = retained.RTAR;
    rtc->RTTR = retained.RTTR;
    rtc->RTSR = retained.RTSR;
    pxaRtcPrvUpdateInterrupts(rtc);
}

static void pxaRtcTickHz(struct PxaRtc *rtc) {
    if (rtc->RTSR & 0x8)  // send HZ interrupt
        rtc->RTSR |= 2;

    pxaIcInt(rtc->ic, PXA_I_RTC_HZ, !!(rtc->RTSR & 2));
}

static bool pxaRtcPrvMemAccessF(void *userData, uint32_t pa, uint_fast8_t size, bool write,
                                void *buf) {
    struct PxaRtc *rtc = (struct PxaRtc *)userData;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    pa = (pa - PXA_RTC_BASE) >> 2;

    if (rtc->calendarEnabled && (pa == 4 || pa == 5)) {
        pxaRtcSyncCalendar(rtc);
        if (!write) {
            *(uint32_t*)buf = pa == 4 ? rtc->calendarTime : rtc->calendarDate;
        } else if (pa == 5) {
            // RYCR is staged until the following write to RDCR.
            rtc->stagedDate = *(uint32_t*)buf & 0x1fffff;
            rtc->calendarDatePending = true;
        } else {
            if (rtc->calendarDatePending) rtc->calendarDate = rtc->stagedDate;
            rtc->calendarDatePending = false;
            rtc->calendarSet = true;
            rtc->calendarAnchor = pxaRtcSourceSeconds(rtc);
            rtc->calendarTime = *(uint32_t*)buf & 0x7fffff;
        }
        return true;
    }

    if (rtc->calendarEnabled && pa >= 6 && pa <= 9) {
        auto& alarm = rtc->calendarAlarms[pa - 6];
        if (write) alarm = *(uint32_t*)buf & (pa & 1 ? 0x1fffff : 0x7fffff);
        else *(uint32_t*)buf = alarm;
        return true;
    }

    if (write) {
        val = *(uint32_t *)buf;

        switch (pa) {
            case 0:
                if (pxaRtcWritableCounter(rtc)) {
                    rtc->counterOffset = val - pxaRtcSourceSeconds(rtc);
                    rtc->lastAlarmCheck = val;
                    if (val == rtc->RTAR) pxaRtcAlarmMatch(rtc);
                    pxaRtcPrvUpdateInterrupts(rtc);
                }
                break;

            case 1: {
                rtc->RTAR = val;
                const uint64_t now = pxaRtcCounter(rtc);
                rtc->lastAlarmCheck = pxaRtcWritableCounter(rtc) ? uint32_t(now - 1) : now - 1;
                pxaRtcPrvUpdateAlarm(rtc);
                break;
            }

            case 2: {
                const uint32_t status = rtc->calendarEnabled ? 0x53 : 3;
                rtc->RTSR = (val & ~status) | ((rtc->RTSR & ~val) & status);
                if (!rtc->calendarEnabled) rtc->RTSR &= 0xff;
                pxaRtcPrvUpdateInterrupts(rtc);
                break;
            }

            case 3:
                if (!(rtc->RTTR & 0x80000000UL)) rtc->RTTR = val;
                break;
        }
    } else {
        switch (pa) {
            case 0:
                val = pxaRtcCounter(rtc);
                break;

            case 1:
                val = rtc->RTAR;
                break;

            case 2:
                val = rtc->RTSR;
                break;

            case 3:
                val = rtc->RTTR;
                break;
        }
        *(uint32_t *)buf = val;
    }

    return true;
}

struct PxaRtc *pxaRtcInit(struct ArmMem *physMem, struct PxaIc *ic, bool unixEpoch) {
    struct PxaRtc *rtc = (struct PxaRtc *)malloc(sizeof(*rtc));

    if (!rtc) ERR("cannot alloc RTC");

    memset(rtc, 0, sizeof(*rtc));
    rtc->ic = ic;
    rtc->unixEpoch = unixEpoch;
    if (unixEpoch) rtc->lastAlarmCheck = pxaRtcCounter(rtc);
    rtc->RTTR = 0x7FFF;  // nice default value

    if (!memRegionAdd(physMem, PXA_RTC_BASE, PXA_RTC_SIZE, pxaRtcPrvMemAccessF, rtc))
        ERR("cannot add RTC to MEM\n");

    return rtc;
}

void pxaRtcTick(struct PxaRtc *rtc) {
    pxaRtcPrvUpdateAlarm(rtc);
    pxaRtcTickHz(rtc);
    if (!rtc->calendarEnabled || !rtc->calendarSet) return;
    pxaRtcSyncCalendar(rtc);
    for (unsigned alarm = 0; alarm < 2; ++alarm) {
        const uint32_t status = 1u << (4 + alarm * 2), enable = status << 1;
        const uint32_t day = rtc->calendarAlarms[2 * alarm], year = rtc->calendarAlarms[2 * alarm + 1];
        // A zero day of month in RYAR compares week of month and day of week from RDAR instead.
        const bool byDate = year & 31;
        const uint32_t dayMask = byDate ? 0x1ffff : 0x7fffff, dateMask = byDate ? ~0u : ~31u;
        if (!(rtc->RTSR & enable) || (rtc->RTSR & status) || (rtc->calendarTime & dayMask) != (day & dayMask) ||
            (rtc->calendarDate & dateMask) != (year & dateMask)) continue;
        rtc->RTSR |= status;
        if (rtc->wakeCallback) rtc->wakeCallback(rtc->wakeContext);
    }
    pxaRtcPrvUpdateInterrupts(rtc);
}

void pxaRtcUseGuestClock(PxaRtc* rtc, uint32_t (*seconds)(void*), void* context) {
    rtc->guestSeconds = seconds;
    rtc->guestClockContext = context;
    rtc->counterOffset = uint32_t(palmEpochSeconds()) - seconds(context);
    rtc->lastAlarmCheck = pxaRtcCounter(rtc);
}

void pxaRtcSetHostTimed(PxaRtc* rtc, bool hostTimed) {
    if (!rtc->guestSeconds || rtc->hostTimed == hostTimed) return;
    const uint32_t value = pxaRtcCounter(rtc);
    rtc->hostTimed = hostTimed;
    rtc->counterOffset = value - pxaRtcSourceSeconds(rtc);
}

bool pxaRtcHostTimed(const PxaRtc* rtc) { return rtc->guestSeconds && rtc->hostTimed; }

void pxaRtcForward(PxaRtc* rtc, uint64_t seconds) {
    // The next tick matches any alarm passed, as the elapsed-count compare allows.
    if (pxaRtcWritableCounter(rtc)) rtc->counterOffset += uint32_t(seconds);
}

void pxaRtcSetWakeCallback(PxaRtc* rtc, void (*callback)(void*), void* context) {
    rtc->wakeCallback = callback;
    rtc->wakeContext = context;
}

void pxaRtcRefreshInterrupts(PxaRtc* rtc) { pxaRtcPrvUpdateInterrupts(rtc); }

template <typename T>
void pxaRtcSave(struct PxaRtc *rtc, T &savestate) {
    const uint32_t version = rtc->calendarEnabled ? SAVESTATE_VERSION : pxaRtcWritableCounter(rtc) ? 2 : 1;
    auto chunk = savestate.GetChunk(ChunkType::pxaRtc, version);
    if (!chunk) ERR("unable to allocate chunk");

    // A guest-clock counter saves its offset from guest seconds either way, so the state restores the same in
    // guest-timed runs.
    const uint32_t offset = rtc->counterOffset;
    if (pxaRtcHostTimed(rtc))
        rtc->counterOffset = uint32_t(pxaRtcCounter(rtc)) - rtc->guestSeconds(rtc->guestClockContext);
    SaveChunkHelper helper(*chunk);
    rtc->DoSaveLoad(helper, version);
    rtc->counterOffset = offset;
}

template <typename T>
void pxaRtcLoad(struct PxaRtc *rtc, T &loader) {
    uint32_t gotVersion;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaRtc, rtc->calendarEnabled ? SAVESTATE_VERSION : 2,
                                       "pxa rtc", gotVersion);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    rtc->DoSaveLoad(helper, gotVersion);

    if (rtc->unixEpoch && gotVersion < 2) {
        // Older Zaurus sessions read the Palm counter. Move any future alarm
        // with the epoch shift, retaining the current host UTC as the clock.
        rtc->counterOffset = 0;
        const uint64_t now = pxaRtcCounter(rtc);
        const uint64_t oldNow = palmEpochSeconds();
        if (rtc->RTAR >= oldNow) rtc->RTAR -= oldNow - now;
        rtc->lastAlarmCheck = now;
    } else if (gotVersion == 0) {
        rtc->lastAlarmCheck = pxaRtcCounter(rtc);
    } else if (pxaRtcHostTimed(rtc) && gotVersion >= 2) {
        // The saved time goes on from the host's clock; the scheduler is restored first.
        rtc->counterOffset += rtc->guestSeconds(rtc->guestClockContext) - uint32_t(palmEpochSeconds());
    }
}

template void pxaRtcSave<Savestate<ChunkType>>(PxaRtc *rtc, Savestate<ChunkType> &savestate);
template void pxaRtcSave<SavestateProbe<ChunkType>>(PxaRtc *rtc,
                                                    SavestateProbe<ChunkType> &savestate);
template void pxaRtcLoad<SavestateLoader<ChunkType>>(PxaRtc *rtc,
                                                     SavestateLoader<ChunkType> &loader);
