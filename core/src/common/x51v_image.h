#ifndef FROND_X51V_IMAGE_H
#define FROND_X51V_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace x51vImage {

inline constexpr size_t diskBytes = 40u << 20;
inline constexpr size_t maxInputBytes = 48u << 20;

// The partition table and the flash signature in the next sector.
inline constexpr size_t probeBytes = 512 + 8;
bool IsCandidate(const uint8_t* header, size_t available, size_t size);

enum class Status {
    unrelated, invalid, updater, otherFirmware, accepted
};

// Return a full disk for an accepted ZIP or short image. A full raw image
// can be used in place. For it and for rejected inputs, disk stays empty.
Status Inspect(const uint8_t* data, size_t size, bool allowOther = false,
               std::vector<uint8_t>* disk = nullptr);
const char* Error(Status status);

}  // namespace x51vImage

#endif  // FROND_X51V_IMAGE_H
