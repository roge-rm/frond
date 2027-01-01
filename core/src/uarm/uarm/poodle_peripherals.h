#pragma once

#include "pxa_GPIO.h"
#include "zaurus_locomo.h"

namespace zaurus::poodle {

inline constexpr unsigned sdDetect = 9;
inline constexpr unsigned sdWriteProtect = 7;
inline constexpr unsigned sdPower = 33;
inline constexpr unsigned usbPullup = 20;
inline constexpr unsigned irShutdown = 22;
inline constexpr unsigned headphoneDetect = 4;

// The headphone switch pulls GPIO4 low when a plug is inserted.
inline void setHeadphones(PxaGpio* gpio, bool inserted) {
    pxaGpioSetState(gpio, headphoneDetect, !inserted);
}

inline bool sdPowered(PxaGpio* gpio) {
    return pxaGpioGetState(gpio, sdPower) == PxaGpioStateHigh;
}

inline bool usbConnected(PxaGpio* gpio, bool cableAttached) {
    return cableAttached && pxaGpioGetState(gpio, usbPullup) == PxaGpioStateHigh;
}

inline bool irEnabled(PxaGpio* gpio) {
    return pxaGpioGetState(gpio, irShutdown) == PxaGpioStateLow;
}

inline bool speakerEnabled(const LoCoMo& locomo) {
    return !locomo.gpioOutput(8);
}

inline unsigned headphoneChannels(const LoCoMo& locomo) {
    return unsigned(locomo.gpioOutput(10)) | (unsigned(locomo.gpioOutput(11)) << 1);
}

}  // namespace zaurus::poodle
