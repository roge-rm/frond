#pragma once

#include "BatteryPower.h"

namespace sibo {

class WorkaboutCharger {
public:
    BatteryPower configure(BatteryPower setting, const BatteryPower& battery) {
        const unsigned level = setting.Percent();
        // Plugging or unplugging the LIF adaptor keeps the fitted pack's charge.
        if (setting.mode == BatteryPower::Mode::level && setting.mode == battery.mode && level == configuredLevel)
            setting.percent = battery.Percent();
        else
            clocksTowardPercent = 0;
        configuredLevel = level;
        return setting;
    }

    bool advance(BatteryPower& battery, uint64_t clocks, uint32_t hz) {
        if (battery.mode != BatteryPower::Mode::level || !battery.ChargeInProgress())
            return false;
        const unsigned before = battery.percent;
        clocksTowardPercent += clocks;
        while (battery.percent < 100) {
            // The LIF adaptor takes 12 hours to reach 90%, then another two hours.
            const uint64_t step = uint64_t(hz) * (battery.percent < 90 ? 480 : 720);
            if (clocksTowardPercent < step) break;
            clocksTowardPercent -= step;
            ++battery.percent;
        }
        return battery.percent != before;
    }

private:
    unsigned configuredLevel = 100;
    uint64_t clocksTowardPercent = 0;
};

}
