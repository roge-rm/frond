#pragma once

#include "mmiodev_DiskOnChip.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace Vz90Doc {
constexpr unsigned floorCount = 2;
constexpr size_t imageSize = floorCount * DiskOnChip::imageSize;
using LcdConfig = std::array<uint8_t, 20>;

// CNAND with the system files and a 95 MiB Internal Media FAT volume.
std::vector<uint8_t> MakeImage(std::string_view serial, const std::optional<LcdConfig>& lcdConfig = {});
}
