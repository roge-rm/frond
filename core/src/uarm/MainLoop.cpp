#include "MainLoop.h"

#include <algorithm>
#include <cmath>
#include <ctime>

#include "cputil.h"

using namespace std;

namespace {
    constexpr int AVERAGE_TIMESLICES = 30;
    constexpr uint32_t BIN_SIZE = 1000000;
    constexpr uint32_t CYCLES_PER_SECOND_LIMIT_DEFAULT = 100000000;
    constexpr uint32_t MAX_LOAD_MAX = 97;
    constexpr uint32_t MAX_LOAD_CATCHUP_MARGIN = 10;
    // With a minimum rate the guest makes up this much lag in its idle stretches.
    constexpr uint64_t minimumRateCatchUpUsec = 1000000;
    constexpr int PRESERVE_TIMESLICES_FOR_CATCHUP = 3;
}  // namespace

MainLoop::MainLoop(SoC* soc)
    : soc(soc),
      lastCyclesPerSecond(CYCLES_PER_SECOND_LIMIT_DEFAULT),
      cyclesPerSecondAverage(AVERAGE_TIMESLICES),
      maxLoad(MAX_LOAD_MAX),
      cyclesPerSecondLimit(CYCLES_PER_SECOND_LIMIT_DEFAULT) {
    uint64_t now = timestampUsec();

    realTimeUsec = now;
    virtualTimeUsec = now;
    cyclesPerSecondAverage.Add(cyclesPerSecondLimit);
}

void MainLoop::PauseAt(uint64_t now) {
    // Audio pacing intentionally pauses guest time; discard the resulting host-time lag.
    realTimeUsec = now;
    virtualTimeUsec = now;
    lastDeltaUsec = 0;
}

void MainLoop::SetTimesliceUsec(uint64_t usec) {
    timesliceUsec = std::clamp<uint64_t>(usec,1000,1000000);
}

double MainLoop::Cycle(uint64_t now, bool paused) {
    held = paused;
    if (!hostWait && emulatedTime) {
        PauseAt(now);
        virtualTimeUsec -= timesliceUsec;
    }
    if (paused) {
        PauseAt(now);
        return 0;
    }

    const uint64_t lagCatchup = 3 * timesliceUsec / 2;
    const uint64_t minimum = soc->MinimumHz();
    const uint64_t lagSkip = std::max(minimum ? std::max(catchUpUsec, minimumRateCatchUpUsec) : catchUpUsec, 3 * timesliceUsec);
    // virtualTimeUsec += static_cast<double>(socGetInjectedTimeNsec(soc)) / 1000;
    soc->ResetInjectedTimeNsec();

    double deltaUsec = now - virtualTimeUsec;
    if (deltaUsec < 0) return 0;

    if (deltaUsec > lagSkip) {
        droppedUsec += deltaUsec - timesliceUsec;
        deltaUsec = timesliceUsec;
        virtualTimeUsec = now - deltaUsec;
        cyclesPerSecondAverage.Reset(1);

        // cerr << "too much lag, skipping forward" << endl << flush;
    } else if (lastDeltaUsec < lagCatchup &&
               deltaUsec >= lagCatchup) {
        cyclesPerSecondAverage.Reset(PRESERVE_TIMESLICES_FOR_CATCHUP);
    }

    lastDeltaUsec = deltaUsec;
    realTimeUsec = now;

    // The Treo's stock hard reset checks Power at a point in the boot. Keep the
    // boot and the held key at the same guest rate even when the host falls behind.
    const uint64_t limit = CurrentLimit();
    const bool fixedGuestRate = emulatedTime || soc->TreoHardResetPowerHeld();
    double cyclesPerSecond = fixedGuestRate ? double(limit) : CalculateCyclesPerSecond(
        deltaUsec >= lagCatchup ? (maxLoad - MAX_LOAD_CATCHUP_MARGIN) : maxLoad, limit);
    cyclesPerSecond = std::max(cyclesPerSecond, double(std::min(minimum, limit)));
    const double runUsec = std::min(deltaUsec, double(timesliceUsec));
    const uint64_t cyclesEmulated =
        soc->Run(runUsec * cyclesPerSecond / 1E6, round(cyclesPerSecond));

    const double slizeSizeSeconds = cyclesEmulated / cyclesPerSecond;

    virtualTimeUsec += slizeSizeSeconds * 1E6;
    uint64_t now2 = timestampUsec();

    if (now2 != now) cyclesPerSecondAverage.Add((cyclesEmulated * 1000000) / (now2 - now));

    currentIps = cyclesPerSecond;
    currentIpsMax = cyclesPerSecondAverage.Calculate();

    return slizeSizeSeconds;
}

uint64_t MainLoop::GetTimesliceSizeUsec() const { return timesliceUsec; }

int64_t MainLoop::GetSuggestedDelayUsec(uint64_t now) const {
    if (!hostWait && emulatedTime && !held) return 0;
    // Catch up in short batches without sleeping away the remaining headroom.
    return std::clamp<double>(timesliceUsec - (double(now) - virtualTimeUsec), 0, timesliceUsec);
}

uint64_t MainLoop::GetCurrentIps() const { return currentIps; }

uint64_t MainLoop::GetCurrentIpsMax() const { return currentIpsMax; }

void MainLoop::SetMaxLoad(uint32_t maxLoad) {
    if (maxLoad < MAX_LOAD_CATCHUP_MARGIN) maxLoad = MAX_LOAD_CATCHUP_MARGIN;
    if (maxLoad > MAX_LOAD_MAX) maxLoad = MAX_LOAD_MAX;

    this->maxLoad = maxLoad;
}

void MainLoop::SetCyclesPerSecondLimit(uint32_t cyclesPerSecondLimit) {
    if (cyclesPerSecondLimit < 10) cyclesPerSecondLimit = 10;

    this->cyclesPerSecondLimit = cyclesPerSecondLimit;
}

void MainLoop::SetFollowCoreClock(bool follow) {
    followCoreClock = follow;
    soc->SetFollowCoreClock(follow);
}

void MainLoop::SetFixedMips(uint32_t mips) {
    fixedMips = mips;
    soc->SetClockMultiplier(1, 1);
    SetFollowCoreClock(false);
    SetCyclesPerSecondLimit(uint32_t(std::min<uint64_t>(uint64_t(mips) * 1000000, UINT32_MAX)));
}

std::string MainLoop::SpeedName() const {
    return fixedMips ? "fixed " + std::to_string(fixedMips) + " MIPS" : speed.Name();
}

void MainLoop::SetSpeed(const SpeedSetting5& speed, uint32_t originalHz) {
    this->speed = speed;
    fixedMips = 0;
    if (speed.kind == SpeedSetting5::Kind::uncapped) {
        soc->SetClockMultiplier(1, 1);
        SetCyclesPerSecondLimit(UNCAPPED_MHZ * 1000000);
        SetFollowCoreClock(false);
        return;
    }
    soc->SetClockMultiplier(speed.num, speed.den);
    SetCyclesPerSecondLimit(originalHz);
    SetFollowCoreClock(true);
}

uint64_t MainLoop::CurrentLimit() const {
    if (followCoreClock) {
        const uint64_t hz = soc->FollowHz();
        if (hz) return hz;
    }
    return cyclesPerSecondLimit;
}

uint64_t MainLoop::CalculateCyclesPerSecond(uint64_t safetyMargin, uint64_t limit) {
    const uint64_t avg = (cyclesPerSecondAverage.Calculate() * safetyMargin) / 100;
    const uint64_t avgBinned = max((avg / BIN_SIZE) * BIN_SIZE, static_cast<uint64_t>(BIN_SIZE));

    if (avgBinned < lastCyclesPerSecond || avg > lastCyclesPerSecond + BIN_SIZE + BIN_SIZE / 2)
        lastCyclesPerSecond = avgBinned;

    if (lastCyclesPerSecond > limit) lastCyclesPerSecond = limit;

    return lastCyclesPerSecond;
}
