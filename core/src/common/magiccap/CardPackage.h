#pragma once

#include <cstdint>
#include <vector>

namespace MagicCap {

// Wrap a standalone Magic Cap package in a 4 MiB SRAM card for the guest link.
bool WrapPackage(const std::vector<uint8_t>& package, std::vector<uint8_t>& card);

}  // namespace MagicCap
