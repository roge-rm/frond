#pragma once

#include <cstddef>
#include <cstdint>

// One chunk of Windows CE's LZX, as IMGFS stores it: frames of {u32 packed, u32 size, LZX data} with a 64 KB window,
// each starting afresh. The input is untrusted. False unless it unpacks to exactly size bytes.
bool ceLzxDecode(const uint8_t* in, size_t inSize, uint8_t* out, size_t size);
