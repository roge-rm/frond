#ifndef FROND_X51V_IMAGE_H
#define FROND_X51V_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "axim_updater.h"

namespace x51vImage {

inline constexpr size_t diskBytes = aximUpdater::diskBytes;
inline constexpr size_t maxInputBytes = 48u << 20;

// The partition table and the flash signature in the next sector.
inline constexpr size_t probeBytes = 512 + 8;
bool IsCandidate(const uint8_t* header, size_t available, size_t size);

// updater: a Dell updater that is damaged or for another model.
enum class Status {
    unrelated, invalid, updater, otherFirmware, accepted
};

// Takes a disk image, a ZIP holding one, Dell's updater IMG (alone or zipped)
// or the updater EXE. Return a full disk for an accepted ZIP, updater or short
// image. A full raw disk can be used in place. For it and for rejected inputs,
// disk stays empty.
Status Inspect(const uint8_t* data, size_t size, bool allowOther = false,
               std::vector<uint8_t>* disk = nullptr);
const char* Error(Status status);

}  // namespace x51vImage

#endif  // FROND_X51V_IMAGE_H
