#include "microdrive_disk.h"

#include <algorithm>
#include <cerrno>
#include <string_view>
#include <sys/file.h>

#include "PosixCompat.h"
#include "storage/Io.h"

namespace {
bool validMediaId(std::string_view id) {
    return id.size() == MicrodriveDisk::MediaId{}.size() &&
           std::all_of(id.begin(), id.end(), [](char c) {
               return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
           });
}
}  // namespace

bool MicrodriveDisk::Mount(const char* path, bool write, const char* id) {
    if (!path || Mounted() || (id && !validMediaId(id))) return false;
    int flags = (write ? O_RDWR : O_RDONLY) | O_CLOEXEC;
    if (id) flags |= O_NOFOLLOW;
#ifdef O_BINARY
    flags |= O_BINARY;
#endif
    frondStorage::Fd candidate(open(path, flags));
    if (candidate.fd < 0 || flock(candidate.fd, (write ? LOCK_EX : LOCK_SH) | LOCK_NB) != 0)
        return false;
#ifndef _WIN32
    struct flock imageLock{};
    imageLock.l_type = write ? F_WRLCK : F_RDLCK;
    imageLock.l_whence = SEEK_SET;
    if (fcntl(candidate.fd, F_OFD_SETLK, &imageLock) != 0) return false;
#endif
    struct stat st{};
    frondPosix::FileStamp stamp;
    if (fstat(candidate.fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        !frondPosix::ReadFileStamp(candidate.fd, st, stamp)) return false;
    const auto bytes = frondStorage::sizeOf(candidate.fd);
    if (bytes <= 0 || bytes % sectorBytes || bytes / sectorBytes > maxSectors) return false;

    if (write && id) {
        const std::filesystem::path image(path);
        struct stat named{};
        if (stat(path, &named) != 0 || !frondPosix::FileMatchesPath(candidate.fd, image, st, named))
            return false;
        const auto root = image.parent_path() / (".gen-" + image.filename().string() + "-root");
        std::error_code ec;
        // The machine save owns the commit point. A working overlay has no published root.
        if (std::filesystem::exists(root, ec) || ec || !FileCardBacking::DiscardGenerations(image))
            return false;
        FileCardOptions options;
        options.identity = id;
        options.recoverRootlessBase = true;
        auto opened = FileCardBacking::Open(image, bytes, 0, options);
        if (!opened || !opened->DurableIs(image) || opened->RootGenerationId() != 0) return false;
        if (stat(path, &named) != 0 || !frondPosix::FileMatchesPath(candidate.fd, image, st, named))
            return false;
        overlay = std::move(opened);
    }

    disk = candidate.fd;
    diskDevice = stamp.dev;
    diskInode = stamp.ino;
    if (id) std::copy_n(id, mediaId.size(), mediaId.begin());
    candidate.fd = -1;
    sectors = bytes / sectorBytes;
    writable = write;
    return true;
}

void MicrodriveDisk::Unmount() {
    overlay.reset();
    if (disk >= 0) close(disk);
    disk = -1;
}

bool MicrodriveDisk::ReadDisk(uint32_t lba, uint8_t* data) const {
    const uint64_t offset = uint64_t(lba) * sectorBytes;
    if (overlay) return overlay->Read(offset, sectorBytes, data);
    return frondStorage::readAllAt(disk, data, sectorBytes, offset);
}

bool MicrodriveDisk::WriteDisk(uint32_t lba, const uint8_t* data) const {
    const uint64_t offset = uint64_t(lba) * sectorBytes;
    if (overlay) return overlay->Write(offset, sectorBytes, data);
    return frondStorage::writeAllAt(disk, data, sectorBytes, offset);
}

bool MicrodriveDisk::FlushDisk() const {
    if (overlay) return bool(overlay->Snapshot());
    int result;
    do result = fsync(disk); while (result != 0 && errno == EINTR);
    return result == 0;
}

bool MicrodriveDisk::FlushImage() const {
    if (!Mounted() || !writable) return true;
    int result;
    do result = fsync(disk); while (result != 0 && errno == EINTR);
    return result == 0;
}

bool MicrodriveDisk::ForEachChange(const CardBacking::OverlayFn& fn) const {
    if (!overlay) return true;
    auto pin = overlay->Snapshot();
    return pin && overlay->ForEachOverlayIn(*pin, fn);
}

bool MicrodriveDisk::WriteBase(uint64_t offset, const void* data, size_t count) const {
    return overlay && data && cardRangeOk(overlay->Size(), offset, count) &&
           frondStorage::writeAllAt(disk, data, count, offset);
}

bool MicrodriveDisk::Rebase(uint64_t offset, const void* data, size_t count) const {
    std::vector<uint8_t> guest(count);
    if (!overlay || !data || !overlay->Read(offset, count, guest.data())) return false;
    // The overlay notes a page that matches the image as unchanged, so one that won't match any more is written again.
    // It stays in the cache, and is compared with the new image when it leaves.
    if (std::memcmp(guest.data(), data, count) != 0 && !overlay->Write(offset, count, guest.data())) return false;
    return WriteBase(offset, data, count);
}

bool MicrodriveDisk::ResetOverlay() const { return !overlay || overlay->Rollback(); }
