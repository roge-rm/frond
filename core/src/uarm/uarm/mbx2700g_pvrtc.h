#pragma once

#include <cstdint>

namespace pvr {
uint32_t PVRTDecompressPVRTC(const void* compressedData, uint32_t do2bitMode, uint32_t width,
                            uint32_t height, uint8_t* result);
}
