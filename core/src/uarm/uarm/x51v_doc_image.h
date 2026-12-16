#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "mmiodev_DiskOnChip.h"

namespace X51vDoc {
constexpr unsigned floorCount = 4;
constexpr size_t imageSize = floorCount * DiskOnChip::imageSize;

// os is the uncompressed 40 MiB logical OS disk. Returns raw pages with their spare bytes.
std::vector<uint8_t> MakeImage(const uint8_t* os, size_t size);
}
