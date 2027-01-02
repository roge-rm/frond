#include "x51v_image.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <string_view>

#include "sync/Sha256.h"
#include "zip/zip.h"

namespace x51vImage {
namespace {

constexpr size_t sectorBytes = 512;
// Smaller executables can't hold the updater.
constexpr size_t minUpdaterExeBytes = 1u << 20;
constexpr uint32_t kernelBase = 0x8c200000;
constexpr std::string_view versionPrefix = "Dell Axim X51v ";
constexpr std::array<uint8_t, 16> imgfsGuid{
    0xf8, 0xac, 0x2c, 0x9d, 0xe3, 0xd4, 0x2b, 0x4d,
    0xbd, 0x30, 0x91, 0x6e, 0xd8, 0x4f, 0x31, 0xdc,
};

uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
}

struct Partition {
    size_t offset{};
    size_t bytes{};
};

std::string_view kernelVersion(const uint8_t* kernel, size_t size) {
    if (size < sectorBytes || std::memcmp(kernel + 0x40, "ECEC", 4) != 0) return {};
    const auto hdrOffset = read32(kernel + 0x48);
    constexpr size_t hdrBytes = 0x54;
    if (hdrOffset < 0x4c || hdrOffset > size - hdrBytes ||
        read32(kernel + 0x44) != kernelBase + hdrOffset) return {};
    const auto* hdr = kernel + hdrOffset;
    const auto end = read32(hdr + 0xc);
    const auto modules = read32(hdr + 0x10);
    if (read32(hdr + 0x8) != kernelBase || end <= kernelBase || end - kernelBase > size ||
        hdrOffset + hdrBytes > end - kernelBase || modules == 0 ||
        modules > (end - kernelBase - hdrOffset - hdrBytes) / 32) return {};

    const std::string_view xip(reinterpret_cast<const char*>(kernel), end - kernelBase);
    const auto at = xip.find(versionPrefix);
    if (at == xip.npos || xip.size() - at < versionPrefix.size() + 13) return {};
    const auto version = xip.substr(at + versionPrefix.size(), 13);
    const auto digits = [](char c) { return c >= '0' && c <= '9'; };
    const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
    if (version.front() != '\0' || version.back() != '\0' ||
        !upper(version[1]) || !digits(version[2]) || !digits(version[3]) ||
        version.substr(4, 5) != "     " ||
        !std::all_of(version.begin() + 9, version.begin() + 12, upper)) return {};
    return version.substr(1, 11);
}

bool diskSize(size_t size) {
    return size >= 2 * sectorBytes && size <= diskBytes && size % sectorBytes == 0;
}

Status diskLayout(const uint8_t* data, size_t size, Partition& kernel, Partition& imgfs) {
    if (size < probeBytes || std::memcmp(data + sectorBytes, "MSFLSH50", 8) != 0)
        return Status::unrelated;
    if (!diskSize(size) || data[510] != 0x55 || data[511] != 0xaa) return Status::invalid;

    size_t previousEnd = 2 * sectorBytes;
    for (size_t i = 0; i < 4; ++i) {
        const auto* entry = data + 0x1be + 16 * i;
        if (!entry[4]) continue;
        const auto sector = read32(entry + 8);
        const auto count = read32(entry + 12);
        if (!count || sector >= size / sectorBytes || count > size / sectorBytes - sector)
            return Status::invalid;
        const Partition part{sector * sectorBytes, count * sectorBytes};
        if (part.offset < previousEnd) return Status::invalid;
        previousEnd = part.offset + part.bytes;
        if (entry[4] == 0x23 && !kernel.bytes) kernel = part;
        else if (entry[4] == 0x25 && !imgfs.bytes) imgfs = part;
        else if (entry[4] != 0x20) return Status::invalid;
    }
    if (!kernel.bytes || !imgfs.bytes || kernel.offset >= imgfs.offset) return Status::invalid;
    return Status::accepted;
}

Status inspectDisk(const uint8_t* data, size_t size, bool allowOther,
                   std::vector<uint8_t>* disk, bool fromZip) {
    Partition kernel, imgfs;
    const auto layout = diskLayout(data, size, kernel, imgfs);
    if (layout != Status::accepted) return layout;
    if (!std::equal(imgfsGuid.begin(), imgfsGuid.end(), data + imgfs.offset)) return Status::invalid;
    const auto version = kernelVersion(data + kernel.offset, kernel.bytes);
    if (version.empty()) return Status::invalid;

    constexpr const char* a12 = "653ddcbc75d4da4b9e425e972af1a1e4e3efd55c47a36b39a0bb738649d00bb8";
    constexpr const char* a04 = "95a3271da075cfc16863b3e20dd6f1512836bfc37b1ad9e61d21b70974aa42b4";
    if (!allowOther) {
        if (size != diskBytes) return Status::otherFirmware;
        const auto hash = frondSync::Sha256Hex(data, size);
        if (!((version == "A12     ENG" && hash == a12) || (version == "A04     ESN" && hash == a04)))
            return Status::otherFirmware;
    }

    // Some SD updates omit the unused tail. Check every partition against
    // the original length before filling the remaining space with erased bytes.
    if (disk && (fromZip || size < diskBytes)) {
        disk->reserve(diskBytes);
        disk->assign(data, data + size);
        disk->resize(diskBytes, 0xff);
    }
    return Status::accepted;
}

bool hasExtension(std::string_view name, std::string_view extension) {
    return name.size() >= extension.size() &&
           std::equal(extension.begin(), extension.end(), name.end() - extension.size(),
                      [](char want, char c) { return want == (c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
}

Status inspectUpdater(std::vector<uint8_t>& image, bool allowOther, std::vector<uint8_t>* disk) {
    if (!aximUpdater::Decode(image)) return Status::updater;
    const auto status = inspectDisk(image.data(), image.size(), allowOther, nullptr, false);
    if (status == Status::unrelated || status == Status::invalid) return Status::updater;
    if (status == Status::accepted && disk) *disk = std::move(image);
    return status;
}

// A ZIP is looked through for a disk image or the updater IMG, a self-extracting
// EXE only for the updater IMG.
Status inspectZip(const uint8_t* data, size_t size, bool exe, bool allowOther, std::vector<uint8_t>* disk) {
    const std::unique_ptr<zip_t, void (*)(zip_t*)> zip(
        zip_stream_open(reinterpret_cast<const char*>(data), size, 0, 'r'), zip_stream_close);
    if (!zip) return Status::unrelated;
    const auto entries = zip_entries_total(zip.get());
    if (entries < 0 || entries > 32) return Status::unrelated;
    Status status = Status::unrelated;
    for (int i = 0; i < entries; ++i, zip_entry_close(zip.get())) {
        if (zip_entry_openbyindex(zip.get(), i) < 0 || zip_entry_isdir(zip.get())) continue;
        const char* name = zip_entry_name(zip.get());
        if (!name) continue;
        const auto bytes = zip_entry_size(zip.get());
        const bool updater = hasExtension(name, ".img") && bytes <= maxInputBytes && aximUpdater::IsImageSize(size_t(bytes));
        if (!updater && (exe || !hasExtension(name, ".nb0"))) continue;
        if (status != Status::unrelated) {
            if (disk) disk->clear();
            return Status::invalid;
        }
        status = updater ? Status::updater : Status::invalid;
        if (!updater && (bytes > diskBytes || !diskSize(size_t(bytes)))) continue;
        std::vector<uint8_t> content(static_cast<size_t>(bytes));
        // Fails on a bad CRC too.
        if (zip_entry_noallocread(zip.get(), content.data(), content.size()) != ssize_t(content.size())) continue;
        if (updater) {
            status = inspectUpdater(content, allowOther, disk);
            continue;
        }
        const auto result = inspectDisk(content.data(), content.size(), allowOther, disk, true);
        if (result != Status::unrelated) status = result;
    }
    return status;
}

// Dell's EXE is a ZIP after a program stub. Its entry offsets may count from the
// start of the file or of the ZIP, so the central directory says where that is.
Status inspectExe(const uint8_t* data, size_t size, bool allowOther, std::vector<uint8_t>* disk) {
    constexpr size_t endBytes = 22, maxComment = 0xffff;
    if (size < minUpdaterExeBytes) return Status::unrelated;
    for (size_t at = size - endBytes; at + endBytes + maxComment >= size && at; --at) {
        if (std::memcmp(data + at, "PK\x05\x06", 4) != 0) continue;
        const size_t directory = read32(data + at + 12), offset = read32(data + at + 16);
        if (directory > at || offset > at - directory) continue;
        const size_t start = at - directory - offset;
        return inspectZip(data + start, size - start, true, allowOther, disk);
    }
    return Status::unrelated;
}

}  // namespace

bool IsCandidate(const uint8_t* header, size_t available, size_t size) {
    if (!header || available < 4 || size < 4 || size > maxInputBytes) return false;
    if (aximUpdater::IsImageSize(size) || (size >= minUpdaterExeBytes && std::memcmp(header, "MZ", 2) == 0) ||
        std::memcmp(header, "PK\x03\x04", 4) == 0) return true;
    Partition kernel, imgfs;
    return available >= probeBytes && diskLayout(header, size, kernel, imgfs) == Status::accepted;
}

Status Inspect(const uint8_t* data, size_t size, bool allowOther, std::vector<uint8_t>* disk) {
    if (disk) disk->clear();
    if (!data || size < 4 || size > maxInputBytes) return Status::unrelated;

    if (std::memcmp(data, "PK\x03\x04", 4) == 0) return inspectZip(data, size, false, allowOther, disk);
    if (std::memcmp(data, "MZ", 2) == 0) return inspectExe(data, size, allowOther, disk);
    if (aximUpdater::IsImageSize(size)) {
        std::vector<uint8_t> image(data, data + size);
        return inspectUpdater(image, allowOther, disk);
    }
    return inspectDisk(data, size, allowOther, disk, false);
}

const char* Error(Status status) {
    switch (status) {
        case Status::updater: return "This Dell updater is damaged or isn't for the Axim X51v.";
        case Status::otherFirmware: return "This Axim X51v image needs Allow other firmware.";
        case Status::invalid:
        case Status::unrelated: return "Choose a full Dell Axim X51v disk image (.nb0 or ZIP) or Dell's updater.";
        case Status::accepted: return "";
    }
    return "";
}

}  // namespace x51vImage
