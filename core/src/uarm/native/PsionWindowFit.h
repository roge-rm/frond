#pragma once
// The Psion window sizes the desktop fits a scale to, in lid units; tests/series5-art.cpp checks
// them against revoDeviceSize for every family, shown and hidden.
#include "device_type5.h"

struct PsionFitSize { int width, height; };

inline PsionFitSize psionWindowFit(int type, bool keyboard) {
    if (type == deviceTypeGeofoxOne) return keyboard ? PsionFitSize{780, 384 + 446} : PsionFitSize{640, 320};
    if (type == deviceTypeOregonOsaris) return keyboard ? PsionFitSize{551, 252 + 248} : PsionFitSize{440, 200};
    if (type == deviceTypePsionSeries5 || deviceTypeIsPsion5mxFamily5(type))
        return keyboard ? PsionFitSize{723, 324 + 292} : PsionFitSize{695, type == deviceTypePsionSeries5 ? 294 : 280};
    return keyboard ? PsionFitSize{551, 246 + 248} : PsionFitSize{527, 224};
}
