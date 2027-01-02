#ifndef FROND_SD_CARDS_H
#define FROND_SD_CARDS_H

#include "MachineFolder.h"
#include "NokiaGeosMmcImage.h"
#include "SdCandidate.h"
#include "SdImage.h"
#include "SdhcImage.h"
#include "device_profile5.h"
#include "md5.h"
#include "sdcard.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <string>
#include <sys/stat.h>
#include <vector>

// SD card create, import and export for the CLI and the desktop control socket. `slot` is the
// card store (sdCardStore): 0, or 1 for the Zodiac's second SD slot.
namespace frondNative {

using SdResult = frondSdCandidate::Result;

// Sizes sd-create makes for this device: the SdImage.h FAT16 layouts and, past 2 GiB, the
// SdhcImage.h FAT32 ones, within the profile's bounds.
inline bool sdCreateAllowed(int32_t deviceType, unsigned mib) {
    return (frondSd::validCardMib(mib) || frondSd::validSdhcMib(mib)) &&
           deviceProfileSdSizeValid5(deviceType, uint64_t(mib) << 20);
}

inline std::string sdCreateSizes(int32_t deviceType) {
    std::vector<unsigned> sizes;
    for (unsigned mib : frondSd::cardMibs)
        if (sdCreateAllowed(deviceType, mib)) sizes.push_back(mib);
    for (unsigned mib : frondSd::sdhcCardMibs)
        if (sdCreateAllowed(deviceType, mib)) sizes.push_back(mib);
    std::string out = "Choose ";
    for (size_t i = 0; i < sizes.size(); ++i) {
        if (i) out += i + 1 == sizes.size() ? " or " : ", ";
        out += std::to_string(sizes[i]);
    }
    return out + " MiB.";
}

// A raw image this device takes: whole sectors within the profile's bounds.
inline bool sdImageFits(int32_t deviceType, uint64_t bytes) {
    if (deviceType == deviceTypeNokia9110 || deviceType == deviceTypeNokia9110i)
        return frondNokiaGeosMmcImage::fits(bytes);
    return frondSdFile::validPayloadSize(bytes) &&
           (deviceTypeIsPsionThera5(deviceType) || deviceProfileSdSizeValid5(deviceType, bytes));
}

inline std::string sdImageSizes(int32_t deviceType) {
    if (deviceTypeIsPsionThera5(deviceType)) return "Use a raw ATA PC Card image aligned to 512 bytes.";
    if (deviceType == deviceTypePsionNetPad) return "Use a raw MMC image of 8 to 64 MiB with a legacy MMC capacity.";
    const auto* profile = deviceProfile5(deviceType);
    const bool sdhc = profile && deviceProfileTakesSdhc5(*profile);
    const uint64_t most = std::min<uint64_t>(profile ? profile->sdMax : frondSdFile::classicMaxBytes,
                                             sdhc ? frondSdFile::maxPayloadBytes : frondSdFile::classicMaxBytes);
    return "Use a raw SD image of 32 to " + std::to_string(most >> 20) + " MiB, aligned to 512 bytes" +
           (sdhc ? ", and to 512 KiB past 2048 MiB." : ".");
}

inline SdResult sdInRam(std::vector<uint8_t>& image, unsigned slot = 0) {
    auto* owned = static_cast<uint8_t*>(malloc(image.size()));
    if (!owned) throw std::bad_alloc();
    std::memcpy(owned, image.data(), image.size());
    const auto id = md5(owned, image.size());
    sdCardStore(slot).initializeWithData(image.size() / SD_SECTOR_SIZE, owned, id.c_str());
    frondSdCandidate::releaseUnused(slot);
    return {true, "inserted", {}};
}

inline constexpr const char* sdNeedsFolder = "SD cards above 128 MiB need a saved session.";

// Fresh CF in a machine folder uses a locked candidate until its first save.
// Other cards up to 128 MiB and CF on a bare ROM can use RAM.
inline SdResult createSdCard(const std::filesystem::path& folder, int32_t deviceType, unsigned mib,
                             const frondSdCandidate::Progress& progress = {}, unsigned slot = 0,
                             bool compactFlash = false) {
    if (compactFlash ? !frondSd::validCardMib(mib) : !sdCreateAllowed(deviceType, mib))
        return frondSdCandidate::fail("size", compactFlash ? "Choose a supported CompactFlash size." : sdCreateSizes(deviceType));
    const uint64_t bytes = uint64_t(mib) << 20;
    if (bytes <= frondSdCandidate::ramMaxBytes && (!compactFlash || folder.empty())) {
        auto image = frondSd::create(mib);
        return sdInRam(image, slot);
    }
    if (folder.empty()) return frondSdCandidate::fail("folder", sdNeedsFolder);
    const auto layout = !compactFlash && frondSd::validSdhcMib(mib) ? frondSd::sdhcLayout(mib) : frondSd::layout(mib);
    std::vector<frondSdCandidate::LayoutSector> sectors;
    for (const auto& sector : layout) sectors.push_back({sector.index, sector.bytes.data()});
    frondSdCandidate::Candidate candidate;
    auto result = frondSdCandidate::create(folder, bytes, sectors, candidate, progress);
    if (!result.ok) return result;
    if (!frondSdCandidate::attach(candidate, bytes, frondSdCandidate::randomIdentity(), slot))
        return frondSdCandidate::fail("write", "Could not open the card file.");
    return {true, "inserted", {}};
}

// The N810's built-in iNAND has fixed 2 GiB geometry and a FAT32 data partition.
inline SdResult createNokiaN810InternalStorage(const std::filesystem::path& folder) {
    constexpr uint64_t bytes = 2ull << 30;
    const auto layout = frondSd::fat32CardLayout(2048, 32);
    std::vector<frondSdCandidate::LayoutSector> sectors;
    for (const auto& sector : layout) sectors.push_back({sector.index, sector.bytes.data()});
    frondSdCandidate::Candidate candidate;
    auto result = frondSdCandidate::create(folder, bytes, sectors, candidate, {});
    if (!result.ok) return result;
    if (!frondSdCandidate::attach(candidate, bytes, frondSdCandidate::randomIdentity(), 1))
        return frondSdCandidate::fail("write", "Could not open Internal Storage.");
    return {true, "inserted", {}};
}

// Copies a raw image into a candidate or RAM, as for a new card.
inline SdResult loadSdImage(const std::filesystem::path& folder, int32_t deviceType,
                            const std::filesystem::path& source, const frondSdCandidate::Progress& progress = {},
                            unsigned slot = 0, bool compactFlash = false) {
    struct stat st{};
    if (::stat(source.c_str(), &st) < 0 || !S_ISREG(st.st_mode))
        return frondSdCandidate::fail("read", "Could not read the card image.");
    const uint64_t bytes = uint64_t(st.st_size);
    if (!(compactFlash ? frondSdFile::validClassicSize(bytes) : sdImageFits(deviceType, bytes))) return frondSdCandidate::fail("size", "sd card image has bad size");
    if (bytes <= frondSdCandidate::ramMaxBytes && (!compactFlash || folder.empty())) {
        std::vector<uint8_t> image;
        if (!frondMachine::readBytes(source, image) || image.size() != bytes)
            return frondSdCandidate::fail("read", "Could not read the card image.");
        return sdInRam(image, slot);
    }
    if (folder.empty()) return frondSdCandidate::fail("folder", sdNeedsFolder);
    frondSdCandidate::Candidate candidate;
    auto result = frondSdCandidate::importImage(folder, source, bytes, candidate, progress);
    if (!result.ok) return result;
    if (!frondSdCandidate::attach(candidate, bytes, frondSdCandidate::randomIdentity(), slot))
        return frondSdCandidate::fail("write", "Could not open the card file.");
    return {true, "inserted", {}};
}

// Writes the card's raw sectors to `dest` from a pinned snapshot.
inline SdResult exportSd(const std::filesystem::path& dest, const frondSdCandidate::Progress& progress = {},
                         unsigned slot = 0) {
    auto pin = sdCardStore(slot).snapshot();
    if (!pin) return frondSdCandidate::fail("empty", "This session has no card.");
    return frondSdCandidate::exportRaw(*pin, dest, progress);
}

}  // namespace frondNative

#endif
