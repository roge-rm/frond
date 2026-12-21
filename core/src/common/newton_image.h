#ifndef FROND_NEWTON_IMAGE_H
#define FROND_NEWTON_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>
#include "device_type5.h"

namespace newtonImage {

enum class Status { unrelated, accepted, unknownBuild, prototype, diagnostic, aif, badArchive, stagedPrototype };

struct Result {
    Status status{Status::unrelated};
    DeviceType5 device{deviceTypeInvalid};

    bool otherFirmware() const {
        return status == Status::prototype || status == Status::diagnostic;
    }
    bool bootable(bool allowOther) const {
        return status == Status::accepted || (allowOther && otherFirmware());
    }
};

inline constexpr bool IsFirstBoard(DeviceType5 device) {
    return device == deviceTypeNewtonOmp || device == deviceTypeSharpPi7000 ||
           device == deviceTypeSiemensNotePhone || device == deviceTypeNewtonJ1;
}

inline constexpr bool RunsVoyager(DeviceType5 device) {
    return device == deviceTypeEmate300 || device == deviceTypeNewtonMp2000 || device == deviceTypeNewtonMp2100;
}

inline constexpr bool RunsRunt(DeviceType5 device) {
    return IsFirstBoard(device) || device == deviceTypeNewtonMp110 ||
           device == deviceTypeNewtonMp120 || device == deviceTypeMotorolaMarco ||
           device == deviceTypeNewtonMp130;
}

inline constexpr size_t maxInputBytes = 17u << 20;

// An accepted image is returned in the ROM's big-endian byte order.
Result Inspect(uint8_t* bytes, size_t size, std::vector<uint8_t>* rom = nullptr);
const char* Error(Status status);

}  // namespace newtonImage

#endif
