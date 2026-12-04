#ifndef TREO650_FIRMWARE_H
#define TREO650_FIRMWARE_H

#include <cstring>
#include <string_view>

#include "device_profile5.h"
#include "sync/Sha256.h"

namespace treo650Firmware {
enum class Variant { Unknown, Gsm120, Sprint112 };

inline Variant identifyIpl(const uint8_t* bytes, size_t size) {
    if (!bytes || size != treo650IplBytes5) return Variant::Unknown;
    const auto sha = frondSync::Sha256Hex(bytes, size);
    if (sha == "ea2b84a35f4d7b8702cf41fb0d49b82d35e9f29b2d3aa3ef079545cd29fcd4cf")
        return Variant::Gsm120;
    if (sha == "f4fd1424a43fc6cbd631835f4f31ddab913fb7250eb9827abee30fb5218285f5")
        return Variant::Sprint112;
    return Variant::Unknown;
}

inline Variant identifyUpdater(size_t size, std::string_view sha) {
    if ((size == 15845798 && sha == "a86ec80c001c544a8028d80e894ae2320b81d2c504c3754681c926d976b738a2") ||
        (size == 15945263 && sha == "ada241d0fcea026a5b41fb6c3c9761ad0dd29330356b7df7cfe5ffa9c9c94554"))
        return Variant::Gsm120;
    if ((size == 9875218 && sha == "a5a5f4b9e13903c4ad744efdefc52c3e775d4123f1da9c77505c864857357dab") ||
        (size == 9976547 && sha == "7ae18f2d6c85708bcbb627d04c6d0cadc677f2f4f21f75a2e00d5e0e15eca00a"))
        return Variant::Sprint112;
    return Variant::Unknown;
}

inline bool updaterSize(size_t size) {
    return size == 15845798 || size == 15945263 || size == 9875218 || size == 9976547;
}

inline bool isIpl(const uint8_t* bytes, size_t size) {
    return identifyIpl(bytes, size) != Variant::Unknown;
}

// What --any-firmware still asks of an IPL: its size. The DiskOnChip image must still pass isBootImage.
inline bool iplLayout(size_t size) { return size == treo650IplBytes5; }

inline bool isBootImage(const uint8_t* bytes, size_t size) {
    return bytes && size == treo650DiskOnChipBytes5 &&
           std::memcmp(bytes + 13 * 128 * 528, "CNAND", 6) == 0 &&
           std::memcmp(bytes + 5 * 128 * 528 + 512, "BIPO", 4) == 0;
}
}

#endif
