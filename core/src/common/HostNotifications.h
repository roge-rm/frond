#pragma once

#include "AttentionState.h"
#include "device_profile5.h"

namespace frondNotifications {

struct HostNotifications {
    uint8_t colours{};
    bool vibrate{}, accessory{};

    explicit HostNotifications(int type) {
        if (const auto* p = deviceProfile5(type)) {
            colours = p->capabilities.ledColours;
            vibrate = p->capabilities.vibrate;
            accessory = deviceTypeHasSpringboard5(type);
        }
    }
    bool motor() const { return vibrate || accessory; }
    AttentionState guest(AttentionState state, bool paused) const {
        state.ledColour &= colours;
        if (paused) state.vibrate = false;
        return state;
    }
    static bool active(bool requested, bool enabled, bool foreground) {
        return requested && enabled && foreground;
    }
};

// Stop only the host motor. The next guest sample resumes normal output without
// restarting the LED debounce interval or changing the guest's saved state.
class Output {
    AttentionThrottle throttle;
    AttentionState shown{};
public:
    const AttentionState& Shown() const { return shown; }
    bool stopMotor() {
        if (!shown.vibrate) return false;
        shown.vibrate = false;
        return true;
    }
    const AttentionState& Update(const AttentionState& guest, uint64_t nowUsec, bool& changed) {
        const auto& next = throttle.Update(guest, nowUsec, changed);
        changed = shown != next;
        shown = next;
        return shown;
    }
};

// SQLite assigns increasing IDs. Keep only the highest incoming ID for the open conversation.
struct Incoming {
    int64_t last = -1;
    bool update(int64_t newest) {
        const bool cue = last >= 0 && newest > last;
        if (newest > last) last = newest;
        return cue;
    }
};

}  // namespace frondNotifications
