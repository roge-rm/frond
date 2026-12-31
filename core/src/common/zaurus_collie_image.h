#ifndef FROND_ZAURUS_COLLIE_IMAGE_H
#define FROND_ZAURUS_COLLIE_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace zaurusCollieImage {

constexpr size_t flashBytes = 16u << 20;

template <typename Reader>
bool Matches(uint64_t size, Reader read) {
    if (size != flashBytes) return false;
    uint8_t bytes[16];
    return read(0x1d64, bytes, 16) && !std::memcmp(bytes, "SHARP-ROMIMAGE00", 16) &&
           read(0xc0024, bytes, 4) && !std::memcmp(bytes, "\x18\x28\x6f\x01", 4) &&
           read(0x1c0000, bytes, 4) && !std::memcmp(bytes, "\x45\x3d\xcd\x28", 4);
}

inline bool Matches(const uint8_t* image, size_t size) {
    return image && Matches(size, [image](uint64_t offset, uint8_t* data, size_t count) {
        std::memcpy(data, image + offset, count);
        return true;
    });
}

inline bool UsesLegacyPcLink(const uint8_t* image, size_t size) {
    if (!image || size != flashBytes) return false;
    // The 1.2b and 2.58 stock kernels use this gzip offset with distinct build times.
    constexpr size_t oldKernel = 0xc29e4;
    constexpr uint8_t version12b[] = {0x1f, 0x8b, 0x08, 0x00, 0x8d, 0xd8, 0x45, 0x3d, 0x02, 0x03};
    constexpr uint8_t version258[] = {0x1f, 0x8b, 0x08, 0x00, 0x79, 0x58, 0x3b, 0x3d, 0x02, 0x03};
    return std::memcmp(image + oldKernel, version12b, sizeof(version12b)) == 0 ||
           std::memcmp(image + oldKernel, version258, sizeof(version258)) == 0;
}

}  // namespace zaurusCollieImage

#endif
