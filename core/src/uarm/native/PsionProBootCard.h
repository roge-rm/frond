#ifndef FROND_PSION_PRO_BOOT_CARD_H
#define FROND_PSION_PRO_BOOT_CARD_H

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

#include "CPCrc.h"
#include "CardStoreBlocks.h"
#include "SdCards.h"
#include "storage/FatImage.h"

namespace frondNative {

inline SdResult createPsionProBootCard(const std::filesystem::path& folder, const std::filesystem::path& source) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(source, ec))
        return frondSdCandidate::fail("read", "Could not read the Series 5mx Pro OS image.");
    const auto size = std::filesystem::file_size(source, ec);
    constexpr const char* invalidImage = "Choose an intact Series 5mx Pro 1.05 (319) OS image.";
    const auto& expected = size == psion5mxProGermanOs5.bytes ? psion5mxProGermanOs5 : psion5mxProEnglishOs5;
    if (ec || size != expected.bytes) return frondSdCandidate::fail("firmware", invalidImage);
    std::ifstream file(source, std::ios::binary);
    std::vector<uint8_t> image(expected.bytes);
    if (!file.read(reinterpret_cast<char*>(image.data()), image.size()) ||
        file.peek() != std::ifstream::traits_type::eof() || file.bad() ||
        crc::CRC32(image.data(), image.size()) != expected.crc32)
        return frondSdCandidate::fail("firmware", invalidImage);

    auto& store = sdCardStore(1);
    if (store.initialized()) return frondSdCandidate::fail("busy", "The machine already has a CompactFlash card.");
    const auto created = createSdCard(folder, deviceTypePsion5mxPro, 32, {}, 1, true);
    if (!created.ok) return created;
    try {
        CardStoreBlocks blocks(store);
        // The v1.09 bootloader checks the first MBR partition's active flag.
        const char active = char(0x80);
        blocks.write(446, &active, 1);
        frondStorage::FatImage fat(blocks);
        size_t offset = 0;
        fat.add("/", "SYS$ROM.BIN", [&](char* buffer, int64_t n) {
            const auto bytes = std::min(size_t(n), image.size() - offset);
            std::memcpy(buffer, image.data() + offset, bytes);
            offset += bytes;
            return int64_t(bytes);
        }, int64_t(image.size()));
        if (!store.fileBacked()) store.rekey(frondSdCandidate::randomIdentity().c_str());
    } catch (const std::exception& e) {
        store.reset();
        frondSdCandidate::releaseUnused(1);
        return frondSdCandidate::fail("write", e.what());
    }
    return created;
}

}  // namespace frondNative

#endif
