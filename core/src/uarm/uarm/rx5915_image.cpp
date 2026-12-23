#include "rx5915_image.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "device_emulator_files.h"

namespace rx5915Image {
namespace {

using deviceEmulatorFiles::detail::contains;
using deviceEmulatorFiles::detail::le16;
using deviceEmulatorFiles::detail::le32;

constexpr size_t sectorBytes = 512;
constexpr size_t pageBytes = 4096;
// The XIP region is a few MB; this bounds what a header can ask for.
constexpr uint32_t maxXipPages = 4096;
constexpr std::array<uint8_t, 16> imgfsGuid{
    0xf8, 0xac, 0x2c, 0x9d, 0xe3, 0xd4, 0x2b, 0x4d,
    0xbd, 0x30, 0x91, 0x6e, 0xd8, 0x4f, 0x31, 0xdc,
};
// The rx1950's .nbf (a header, then 512 byte sectors with 8 bytes of SectorInfo) and its NAND store file (528 byte
// pages, the store starting at block 21).
constexpr size_t nbfHeader = 0xa5a, nbfSector = 520;
constexpr uint64_t rx1950StoreBytes = 69206016;
constexpr size_t rx1950StoreMbr = 21 * 32 * 528;

bool bootSignature(const uint8_t* sector) { return sector[510] == 0x55 && sector[511] == 0xaa; }

bool hasMsflsh(const uint8_t* data, size_t size) {
    return size >= 2 * sectorBytes && bootSignature(data) && std::memcmp(data + sectorBytes, "MSFLSH50", 8) == 0;
}

// DSK3, the root store: one FAT partition at sector 10, formatted by M-Systems' driver.
bool isUserStore(const uint8_t* data, size_t size) {
    if (size < 11 * sectorBytes || !bootSignature(data) || data[0x1be + 4] != 0x04 ||
        le32(data + 0x1be + 8) != 10)
        return false;
    for (size_t i = 1; i < 4; ++i)
        if (data[0x1be + 16 * i + 4]) return false;
    const auto* boot = data + 10 * sectorBytes;
    return std::memcmp(boot + 3, "MSystems", 8) == 0 && std::memcmp(boot + 54, "TFAT16", 6) == 0;
}

bool isNbf(const uint8_t* head, size_t headSize, uint64_t size) {
    return size >= nbfHeader + 2 * nbfSector && (size - nbfHeader) % nbfSector == 0 &&
           headSize >= nbfHeader + nbfSector + 8 && bootSignature(head + nbfHeader) &&
           std::memcmp(head + nbfHeader + nbfSector, "MSFLSH50", 8) == 0;
}

// Sector 1 is in the next page, after sector 0's 16 spare bytes.
bool isRx1950Store(const uint8_t* data, size_t size) {
    return size == rx1950StoreBytes && bootSignature(data + rx1950StoreMbr) &&
           std::memcmp(data + rx1950StoreMbr + 528, "MSFLSH50", 8) == 0;
}

struct Partition {
    size_t offset{0}, bytes{0};
};

// The first partition of a type, if all of it is in the file. present says the table lists one at all.
Partition partition(const uint8_t* data, size_t size, uint8_t type, bool& present) {
    present = false;
    for (size_t i = 0; i < 4; ++i) {
        const auto* entry = data + 0x1be + 16 * i;
        if (entry[4] != type) continue;
        present = true;
        const uint32_t first = le32(entry + 8), count = le32(entry + 12);
        if (!first || !count || first >= size / sectorBytes || count > size / sectorBytes - first) return {};
        return {size_t(first) * sectorBytes, size_t(count) * sectorBytes};
    }
    return {};
}

bool isSrpx(const uint8_t* part, size_t size) { return size >= 0x44 && std::memcmp(part + 0x40, "SRPX", 4) == 0; }

// The SRPX region: the data offset at 0x34, page count at 0x38, page size at 0x3c, then from 0x44 each page's
// packed size (a full page is stored as it is).
bool decompress(const uint8_t* part, size_t size, std::vector<uint8_t>& out) {
    if (!isSrpx(part, size)) return false;
    const uint32_t start = le32(part + 0x34), pages = le32(part + 0x38);
    if (le32(part + 0x3c) != pageBytes || !pages || pages > maxXipPages || start > size ||
        !contains(start, 0x44, 2 * size_t(pages)))
        return false;
    out.assign(size_t(pages) * pageBytes, 0);
    size_t at = start;
    for (uint32_t i = 0; i < pages; ++i) {
        const size_t packed = le16(part + 0x44 + 2 * size_t(i));
        if (!packed || packed > pageBytes || !contains(size, at, packed)) return false;
        uint8_t* page = out.data() + size_t(i) * pageBytes;
        if (packed == pageBytes)
            std::memcpy(page, part + at, pageBytes);
        else if (!deviceEmulatorFiles::decodeXpress(part + at, packed, page, pageBytes))
            return false;
        at += packed;
    }
    return true;
}

struct Rom {
    uint32_t base;
    size_t header;
};

// ECEC at 0x40, then ROMHDR's address and offset. Cuts xip to physlast.
bool romHeader(std::vector<uint8_t>& xip, Rom& rom) {
    constexpr size_t headerBytes = 0x54;
    if (xip.size() < 0x4c || std::memcmp(xip.data() + 0x40, "ECEC", 4) != 0) return false;
    const uint32_t address = le32(xip.data() + 0x44), offset = le32(xip.data() + 0x48);
    if (!contains(xip.size(), offset, headerBytes)) return false;
    const uint32_t first = le32(xip.data() + offset + 8), last = le32(xip.data() + offset + 12);
    if (address - first != offset || last <= first || last - first > xip.size() || offset + headerBytes > last - first)
        return false;
    xip.resize(last - first);
    rom = {first, offset};
    return true;
}

bool holds(std::string_view bytes, std::string_view text) {
    if (bytes.find(text) != bytes.npos) return true;
    std::string wide;
    for (char c : text) wide += {c, '\0'};
    return bytes.find(wide) != bytes.npos;
}

// Whether nk.exe in the module list names the board (NSTAR) and its CPU.
bool isNorthStar(const std::vector<uint8_t>& xip, const Rom& rom) {
    constexpr size_t headerBytes = 0x54, moduleBytes = 32, sectionBytes = 24;
    constexpr uint32_t compressed = 0x2000;
    // The offset of an address in the XIP, or its size when it's outside.
    const auto offset = [&](uint32_t address) {
        return address >= rom.base && address - rom.base < xip.size() ? size_t(address - rom.base) : xip.size();
    };
    const uint32_t modules = le32(xip.data() + rom.header + 16);
    if (modules > (xip.size() - rom.header - headerBytes) / moduleBytes) return false;
    for (uint32_t i = 0; i < modules; ++i) {
        const auto* module = xip.data() + rom.header + headerBytes + i * moduleBytes;
        const size_t name = offset(le32(module + 16));
        if (!contains(xip.size(), name, 7) || std::memcmp(xip.data() + name, "nk.exe", 7) != 0) continue;
        const size_t e32 = offset(le32(module + 20)), o32 = offset(le32(module + 24));
        if (!contains(xip.size(), e32, 2)) return false;
        const uint16_t sections = le16(xip.data() + e32);
        if (sections > 32 || !contains(xip.size(), o32, sections * sectionBytes)) return false;
        bool board = false, cpu = false;
        for (uint16_t j = 0; j < sections; ++j) {
            const auto* section = xip.data() + o32 + j * sectionBytes;
            const uint32_t bytes = le32(section + 8);
            const size_t data = offset(le32(section + 12));
            if ((le32(section + 20) & compressed) || !contains(xip.size(), data, bytes)) continue;
            const std::string_view text(reinterpret_cast<const char*>(xip.data() + data), bytes);
            board = board || holds(text, "NSTAR");
            cpu = cpu || holds(text, "S3C2442A");
        }
        return board && cpu;
    }
    return false;
}

// The LCID in a name like coredll.dll.040C.mui, which IMGFS keeps uncompressed in UTF-16.
uint16_t language(const uint8_t* imgfs, size_t size) {
    std::string wide;
    for (char c : std::string_view("coredll.dll.")) wide += {c, '\0'};
    const std::string_view bytes(reinterpret_cast<const char*>(imgfs), size);
    for (size_t at = bytes.find(wide); at != bytes.npos; at = bytes.find(wide, at + 1)) {
        const size_t digits = at + wide.size();
        if (!contains(size, digits, 16)) break;
        unsigned value = 0;
        bool hex = true;
        for (size_t i = 0; i < 4; ++i) {
            const uint8_t c = imgfs[digits + 2 * i];
            const int n = c >= '0' && c <= '9' ? c - '0' : c >= 'A' && c <= 'F' ? c - 'A' + 10
                          : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
            hex = hex && n >= 0 && !imgfs[digits + 2 * i + 1];
            value = value << 4 | unsigned(n & 15);
        }
        if (hex && std::memcmp(imgfs + digits + 8, ".\0m\0u\0i\0", 8) == 0) return uint16_t(value);
    }
    return 0;
}

}  // namespace

bool IsCandidate(const uint8_t* head, size_t headSize, uint64_t size) {
    if (!head || size > maxInputBytes || headSize > size) return false;
    return size == rx1950StoreBytes || hasMsflsh(head, headSize) || isUserStore(head, headSize) ||
           isNbf(head, headSize, size);
}

Status Inspect(const uint8_t* data, size_t size, Info* info) {
    if (info) *info = {};
    if (!data || size > maxInputBytes) return Status::unrelated;
    if (isNbf(data, size, size)) return Status::rx1950Image;
    if (isRx1950Store(data, size)) return Status::rx1950Image;
    if (isUserStore(data, size)) return Status::userStore;
    if (!hasMsflsh(data, size)) return Status::unrelated;

    bool hasXip, hasImgfs;
    const auto kernel = partition(data, size, 0x23, hasXip);
    const auto imgfs = partition(data, size, 0x25, hasImgfs);
    if (!hasXip || !hasImgfs) return Status::otherDisk;
    if (!kernel.bytes) return Status::damaged;
    // Other devices keep the XIP uncompressed. Their disk images can also stop short of IMGFS's end.
    if (!isSrpx(data + kernel.offset, kernel.bytes)) return Status::otherDisk;
    if (!imgfs.bytes) return Status::damaged;
    std::vector<uint8_t> xip;
    Rom rom;
    if (!decompress(data + kernel.offset, kernel.bytes, xip) || !romHeader(xip, rom)) return Status::damaged;
    if (!isNorthStar(xip, rom)) return Status::otherDisk;
    if (imgfs.bytes < imgfsGuid.size() || !std::equal(imgfsGuid.begin(), imgfsGuid.end(), data + imgfs.offset))
        return Status::damaged;
    if (info) info->language = language(data + imgfs.offset, imgfs.bytes);
    return Status::accepted;
}

bool ReadXip(const uint8_t* data, size_t size, std::vector<uint8_t>& xip) {
    xip.clear();
    if (!data || size > maxInputBytes || !hasMsflsh(data, size)) return false;
    bool present;
    const auto kernel = partition(data, size, 0x23, present);
    Rom rom;
    if (kernel.bytes && decompress(data + kernel.offset, kernel.bytes, xip) && romHeader(xip, rom)) return true;
    xip.clear();
    return false;
}

std::string Message(Status status, const Info& info) {
    switch (status) {
        case Status::accepted: {
            std::string rom = "HP iPAQ rx5915 ROM";
            if (info.language == 0x040c) rom += " (French)";
            else if (info.language == 0x0409) rom += " (English)";
            else if (info.language) {
                char code[24];
                std::snprintf(code, sizeof(code), " (language %04X)", info.language);
                rom += code;
            }
            return "This is an " + rom + ". The HP iPAQ rx5915 isn't supported yet.";
        }
        case Status::userStore:
            return "This is the HP iPAQ rx5915's root store (DSK3), not its ROM. Choose the DSK1 dump.";
        case Status::rx1950Image:
            return "This is an HP iPAQ rx1950 NAND image, not an HP iPAQ rx5915 DSK1 dump.";
        case Status::otherDisk:
            return "This is a Windows Mobile disk from another device, not an HP iPAQ rx5915 DSK1 dump.";
        case Status::damaged: return "This Windows Mobile disk image is damaged or cut short.";
        case Status::unrelated: break;
    }
    return "Choose the HP iPAQ rx5915 DSK1 dump.";
}

}  // namespace rx5915Image
