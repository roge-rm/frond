#ifndef FROND_JORNADA820_IMAGE_H
#define FROND_JORNADA820_IMAGE_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace jornada820Image {

inline constexpr size_t romBytes = 0xef4538;
inline constexpr size_t mappedBytes = 16u << 20;
inline constexpr size_t headerBytes = 0x44;

enum class Status { unrelated, wrongSize, invalid, accepted };

inline constexpr const char* zipError = "ZIPs aren't accepted for the HP Jornada 820. Choose the raw ROM dump.";

// The header contains the first min(size, headerBytes) bytes.
bool IsCandidate(const uint8_t* header, size_t size);

// An accepted dump yields a 16 MiB image with the unused tail filled with 0xff.
Status Inspect(const uint8_t* data, size_t size, std::vector<uint8_t>* mapped = nullptr);
const char* Error(Status status);

}  // namespace jornada820Image

#endif
