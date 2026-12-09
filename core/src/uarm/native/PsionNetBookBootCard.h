#ifndef FROND_PSION_NETBOOK_BOOT_CARD_H
#define FROND_PSION_NETBOOK_BOOT_CARD_H

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <vector>

#include "CardStoreBlocks.h"
#include "SdCards.h"
#include "ZipfileWalker.h"
#include "storage/FatImage.h"

namespace frondNative {

inline bool psionNetBookPayload(const uint8_t* data, size_t size, const DeviceFirmwareFile5& expected) {
    return data && size == expected.bytes && frondSync::Sha256Hex(data, size) == expected.sha256;
}

inline std::unique_ptr<uint8_t[]> psionNetBookZipMember(uint8_t* data, size_t size,
                                                       const DeviceFirmwareFile5& expected) {
    // The ROM and OS archives fit within the uncompressed member's size plus ZIP overhead.
    constexpr size_t zipOverhead = 1u << 20;
    if (size < 4 || size > expected.bytes + zipOverhead || std::memcmp(data, "PK\x03\x04", 4)) return {};
    ZipfileWalker zip(size, data);
    std::unique_ptr<uint8_t[]> member;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        if (std::strcmp(zip.GetCurrentEntryName(), expected.name)) continue;
        if (member || zip.GetCurrentEntrySize() != expected.bytes) return {};
        const auto* bytes = zip.GetCurrentEntryContent();
        if (!psionNetBookPayload(bytes, expected.bytes, expected)) return {};
        member = std::make_unique<uint8_t[]>(expected.bytes);
        std::memcpy(member.get(), bytes, expected.bytes);
    }
    return zip.GetState() == ZipfileWalker::stateDone ? std::move(member) : nullptr;
}

inline SdResult createPsionNetBookBootCard(const std::filesystem::path& folder, const std::filesystem::path& source,
                                          const std::filesystem::path& existing) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(source, ec);
    constexpr const char* invalidImage = "Choose an intact netBook OS.IMG or nb_450uk.zip (1.05 build 450 UK).";
    if (ec || size > psionNetBookOs5.bytes + (1u << 20)) return frondSdCandidate::fail("firmware", invalidImage);

    std::vector<uint8_t> image;
    if (!frondMachine::readBytes(source, image) || image.size() != size)
        return frondSdCandidate::fail("read", "Could not read the netBook OS image.");
    std::unique_ptr<uint8_t[]> extracted;
    if (!psionNetBookPayload(image.data(), image.size(), psionNetBookOs5)) {
        extracted = psionNetBookZipMember(image.data(), image.size(), psionNetBookOs5);
        if (!extracted) return frondSdCandidate::fail("firmware", invalidImage);
    }
    const auto* os = extracted ? extracted.get() : image.data();
    auto& store = sdCardStore(1);
    if (store.initialized()) return frondSdCandidate::fail("busy", "The machine already has a CompactFlash card.");
    const auto prepared = existing.empty() ? createSdCard(folder, deviceTypePsionNetBook, 32, {}, 1, true) :
        loadSdImage(folder, deviceTypePsionNetBook, existing, {}, 1, true);
    if (!prepared.ok) return prepared;
    try {
        CardStoreBlocks blocks(store);
        frondStorage::FatImage fat(blocks);
        fat.batch([&] {
            if (const auto entry = fat.find("/OS.IMG")) {
                if (entry->directory) throw frondStorage::Error("OS.IMG is a folder on this card.");
                fat.remove("/OS.IMG");
            }
            size_t offset = 0;
            fat.add("/", "OS.IMG", [&](char* buffer, int64_t n) {
                const auto bytes = std::min(size_t(n), psionNetBookOs5.bytes - offset);
                std::memcpy(buffer, os + offset, bytes);
                offset += bytes;
                return int64_t(bytes);
            }, psionNetBookOs5.bytes);
        });
        if (!store.fileBacked()) store.rekey(frondSdCandidate::randomIdentity().c_str());
    } catch (const std::exception& e) {
        store.reset();
        frondSdCandidate::releaseUnused(1);
        return frondSdCandidate::fail("write", e.what());
    }
    return prepared;
}

}  // namespace frondNative

#endif
