#ifndef FROND_X51V_IMAGE_H
#define FROND_X51V_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace x51vImage {

inline constexpr size_t diskBytes = 40u << 20;
inline constexpr size_t maxInputBytes = 48u << 20;

// The caller has read the first four bytes of a file of the given size.
bool IsCandidate(const uint8_t* header, size_t size);

enum class Status {
    unrelated, invalid, updater, otherFirmware, accepted
};

// For an accepted ZIP, disk receives the uncompressed image if requested.
// For a raw disk or a rejected input, disk is empty.
Status Inspect(const uint8_t* data, size_t size, bool allowOther = false,
               std::vector<uint8_t>* disk = nullptr);
const char* Error(Status status);

}  // namespace x51vImage

#endif  // FROND_X51V_IMAGE_H
