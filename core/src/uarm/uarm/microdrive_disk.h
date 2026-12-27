#ifndef FROND_MICRODRIVE_DISK_H
#define FROND_MICRODRIVE_DISK_H

#include <array>
#include <cstdint>
#include <memory>

#include "FileCardBacking.h"
#include "sdcard.h"

// The raw image of an internal Microdrive. With a media ID the machine folder owns the image: writes stay in
// an overlay until the session is saved. It is copied while a state loads, so Unmount closes the file.
struct MicrodriveDisk {
    static constexpr uint32_t sectorBytes = 512;
    static constexpr uint32_t maxSectors = 1u << 28;
    using MediaId = std::array<uint8_t, SD_CARD_ID_MAX_LEN>;

    int disk = -1;
    uint64_t diskDevice = 0, diskInode = 0;
    MediaId mediaId{};
    std::shared_ptr<FileCardBacking> overlay{};
    uint32_t sectors = 0;
    bool writable = false;

    bool Mounted() const { return disk >= 0; }
    // Attach an uncompressed sector image while the guest is stopped.
    bool Mount(const char* path, bool writable, const char* mediaId);
    void Unmount();

    bool ReadDisk(uint32_t lba, uint8_t* data) const;
    bool WriteDisk(uint32_t lba, const uint8_t* data) const;
    bool FlushDisk() const;

    // For the save journal: the image itself, and the overlay's changes to it.
    bool FlushImage() const;
    bool ForEachChange(const CardBacking::OverlayFn& fn) const;
    bool WriteBase(uint64_t offset, const void* data, size_t count) const;
    // Changes the image under the overlay, keeping what the guest sees.
    bool Rebase(uint64_t offset, const void* data, size_t count) const;
    bool ResetOverlay() const;
};

#endif
