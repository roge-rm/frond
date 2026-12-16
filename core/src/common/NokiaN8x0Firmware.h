#pragma once

#include "Nokia770Firmware.h"

namespace nokiaN8x0Firmware {
using nokia770Firmware::kernelLength;
using nokia770Firmware::kernelOffset;
using nokia770Firmware::rawOffset;

template <typename Read>
DeviceType5 model(size_t size, Read read) {
    if (size != nokiaN8x0OneNandBytes5) return deviceTypeInvalid;
    uint8_t cal[42], header[48];
    if (!read(rawOffset(0x20000), cal, sizeof cal) || std::memcmp(cal, "ConF", 4) ||
        std::memcmp(cal + 8, "product", 8) ||
        !read(rawOffset(kernelOffset), header, sizeof header) || !kernelLength(header, sizeof header))
        return deviceTypeInvalid;
    if (!std::memcmp(cal + 36, "RX-34", 6)) return deviceTypeNokiaN800;
    if (!std::memcmp(cal + 36, "RX-44", 6)) return deviceTypeNokiaN810;
    return deviceTypeInvalid;
}
}
