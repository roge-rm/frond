#ifndef FROND_MAGICCAP_IMAGE_H
#define FROND_MAGICCAP_IMAGE_H

#include <cstddef>
#include <cstdint>
#include "device_type5.h"

namespace magiccapImage {
enum class Status { unrelated, accepted, otherFirmware, damagedRom, invalidRom, telebug, mips };

struct Result {
    Status status;
    DeviceType5 device = deviceTypeInvalid;
};

inline constexpr size_t headerBytes = 0x58;
inline constexpr size_t maxInputBytes = 8u << 20;

// The leading header bytes must be readable before examining a whole image.
bool IsCandidate(const uint8_t* header, size_t size);
Result Inspect(const uint8_t* data, size_t size);
const char* Error(Status status);
}

#endif
