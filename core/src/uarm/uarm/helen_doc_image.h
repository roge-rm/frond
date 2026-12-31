#ifndef FROND_HELEN_DOC_IMAGE_H
#define FROND_HELEN_DOC_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mmiodev_DiskOnChip.h"

// The DiskOnChip of Nokia's Series 80 board. Two translated disks: the user disk, then the read-only
// file systems behind a partition table that the flash files don't have.
namespace HelenDoc {
constexpr unsigned floorCount = 2;
constexpr size_t imageSize = floorCount * DiskOnChip::imageSize;

constexpr size_t tableBytes = 0x400;
constexpr unsigned rofsPartition = 5, rofxPartition = 6;
// Room for the ROFS and ROFx together. The ROFx is linked to follow the ROFS.
constexpr size_t rofsBytes = 0x1e00000;

// Raw pages with their spare bytes. Empty if a part doesn't fit.
std::vector<uint8_t> MakeImage(const std::vector<uint8_t>& rofs, const std::vector<uint8_t>& rofx,
                               const std::vector<uint8_t>& user);
}  // namespace HelenDoc

#endif
