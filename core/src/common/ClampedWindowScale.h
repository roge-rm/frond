#pragma once

#include <atomic>

// The scale a fixed window fit was brought down to so the device fits, in window units per device pixel, or 0.
// Written where the window is laid out, read by the control channel.
inline std::atomic<float>& clampedWindowScale() {
    static std::atomic<float> scale{0};
    return scale;
}
