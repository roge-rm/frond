#pragma once

#include "device_type5.h"
// The Psion SIBO window sizes the desktop fits a scale to, in body units; tests/sibo-art.cpp checks
// them against siboDeviceSize for every variant, shown and hidden.
enum class SiboVariant { series3a, pocketBook2, series3c, series3mx, series3, pocketBook1, siena, workabout, workaboutMx, workaboutLaser };

inline SiboVariant siboVariant(DeviceType5 type) {
    switch (type) {
        case deviceTypePsion3: return SiboVariant::series3;
        case deviceTypeAcornPocketBook: return SiboVariant::pocketBook1;
        case deviceTypePsion3mx: return SiboVariant::series3mx;
        case deviceTypePsion3c: return SiboVariant::series3c;
        case deviceTypePsionSiena: return SiboVariant::siena;
        case deviceTypePsionWorkabout: return SiboVariant::workabout;
        case deviceTypePsionWorkaboutMx: return SiboVariant::workaboutMx;
        case deviceTypeAcornPocketBook2: return SiboVariant::pocketBook2;
        default: return SiboVariant::series3a;
    }
}

struct SiboFitSize { int width, height; };

inline SiboFitSize siboWindowFit(SiboVariant variant, bool keyboard) {
    switch (variant) {
        case SiboVariant::series3a: return keyboard ? SiboFitSize{640, 571} : SiboFitSize{508, 268};
        case SiboVariant::pocketBook2: return keyboard ? SiboFitSize{640, 571} : SiboFitSize{508, 256};
        case SiboVariant::series3c: case SiboVariant::series3mx:
            return keyboard ? SiboFitSize{640, 571} : SiboFitSize{547, 268};
        case SiboVariant::series3: case SiboVariant::pocketBook1:
            return keyboard ? SiboFitSize{640, 571} : SiboFitSize{480, 248};
        case SiboVariant::siena: return keyboard ? SiboFitSize{680, 572} : SiboFitSize{514, 268};
        case SiboVariant::workabout: case SiboVariant::workaboutMx: case SiboVariant::workaboutLaser:
            return keyboard ? SiboFitSize{420, 860} : SiboFitSize{346, 164};
    }
    return {640, 571};
}
