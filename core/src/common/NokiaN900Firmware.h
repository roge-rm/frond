#pragma once

#include "Nokia770Firmware.h"

namespace nokiaN900Firmware {

constexpr size_t kernelOffset = 0xc0000;
constexpr size_t kernelPartitionBytes = 2u << 20;
constexpr size_t otpBytes = 64u * nokia770Firmware::pageRaw;

template <typename Read>
size_t kernelSize(Read read) {
    uint8_t header[48];
    if (!read(nokia770Firmware::rawOffset(kernelOffset), header, sizeof header)) return 0;
    const size_t bytes = nokia770Firmware::kernelLength(header, sizeof header);
    return bytes <= kernelPartitionBytes ? bytes : 0;
}

template <typename Read>
bool matches(size_t size, Read read) {
    if (size != nokiaN900OneNandBytes5) return false;
    uint8_t cal[42];
    const auto product = [&](size_t at) {
        return read(nokia770Firmware::rawOffset(at), cal, sizeof cal) &&
            !std::memcmp(cal, "ConF\x02\x00\x00\x00product", 15) && !std::memcmp(cal + 36, "RX-51", 6);
    };
    return (product(0x20000) || product(0x40000)) && kernelSize(read);
}

template <typename Read>
std::string hardwareBuild(Read read) {
    uint8_t cal[40];
    if (!read(nokia770Firmware::rawOffset(0x60000), cal, sizeof cal) ||
        std::memcmp(cal, "ConF\x02\x00\x01\x00hw-ver", 15)) return {};
    for (size_t i = 36; i < sizeof cal; ++i)
        if (cal[i] < '0' || cal[i] > '9') return {};
    return std::string(reinterpret_cast<const char*>(cal + 36), 4);
}

}  // namespace nokiaN900Firmware
