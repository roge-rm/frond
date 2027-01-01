#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace nokia9210Firmware {
enum class Model { unknown, nokia9210, nokia9210i };

inline constexpr size_t packedSize(Model model) {
    return (model == Model::nokia9210 ? 12u : model == Model::nokia9210i ? 16u : 0u) << 20;
}

inline Model identify(const uint8_t* nor, size_t size) {
    if (!nor || (size != packedSize(Model::nokia9210) && size != packedSize(Model::nokia9210i)))
        return Model::unknown;
    const bool i = size == packedSize(Model::nokia9210i);
    // The last bank holds the language pack at 0x023d0000 or 0x017d0000 before packing.
    if (nor[3] != 0xea || std::memcmp(nor + size - 0x30000, "\0MPPV ", 6) != 0)
        return Model::unknown;
    return i ? Model::nokia9210i : Model::nokia9210;
}
}  // namespace nokia9210Firmware
