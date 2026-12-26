#ifndef FROND_RX5915_IMAGE_H
#define FROND_RX5915_IMAGE_H

// The HP iPAQ rx5915's OS disk (DSK1, TRUEFFS_DOC) as romdump or FrondCeDump copy it: an MBR, the MSFLSH50
// table, an XPRESS compressed kernel XIP (partition 0x23) and IMGFS (partition 0x25). The file is untrusted.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace rx5915Image {

// What IsCandidate reads from the start of a file: enough for the MBR, MSFLSH50 and the root store's boot sector.
inline constexpr size_t headBytes = 11 * 512;
// Larger files aren't read.
inline constexpr size_t maxInputBytes = size_t{256} << 20;

enum class Status {
    unrelated,
    accepted,
    userStore,    // DSK3, the root store with the user's own files
    rx1950Image,  // an HP iPAQ rx1950 .nbf or NAND store
    otherDisk,    // a Windows Mobile disk of another device
    damaged
};

struct Info {
    uint16_t language{0};  // Windows LCID of the ROM's .mui files, 0 when it has none
};

// Whether the file is worth reading whole and passing to Inspect. head is its first min(headBytes, size) bytes.
bool IsCandidate(const uint8_t* head, size_t headSize, uint64_t size);

Status Inspect(const uint8_t* data, size_t size, Info* info = nullptr);

// The kernel XIP decompressed from partition 0x23 of a DSK1 image, ROMHDR's physfirst to physlast.
bool ReadXip(const uint8_t* data, size_t size, std::vector<uint8_t>& xip);

// The message for a file that isn't started. For an accepted ROM it's the one to show when another device is chosen.
std::string Message(Status status, const Info& info = {});

}  // namespace rx5915Image

#endif
