#ifndef FROND_JORNADA720_IMAGE_H
#define FROND_JORNADA720_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace jornada720Image {

inline constexpr size_t flashBytes = 32u << 20;
inline constexpr size_t maxInputBytes = flashBytes + (1u << 20);
inline constexpr size_t headerBytes = 0x48;

enum class Status {
    unrelated, invalid, wrongSize, jornada680, jornada820, otherFirmware, accepted, jornada820Zip
};

// The header contains the first min(size, headerBytes) bytes. True for a ZIP, a CE image with the ECEC
// marker or the 820 ROM.
bool IsCandidate(const uint8_t* header, size_t size);

// An accepted ZIP yields its flash member when requested. Raw and rejected inputs leave flash empty.
Status Inspect(const uint8_t* data, size_t size, bool allowOther = false,
               std::vector<uint8_t>* flash = nullptr);
const char* Error(Status status);

}  // namespace jornada720Image

#endif
