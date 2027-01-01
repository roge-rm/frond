#pragma once
#include <array>
#include <cstdint>
#include <vector>

// Simulated 802.11 data frames, three addresses, no aggregation or fragmentation.
namespace frondNet::wifi {
using Frame = std::vector<uint8_t>;
bool Seal(Frame& frame, const uint8_t* key, unsigned length, unsigned index, uint64_t pn);
bool Open(Frame& frame, const uint8_t* key, unsigned length, unsigned index, uint64_t& last);
}
