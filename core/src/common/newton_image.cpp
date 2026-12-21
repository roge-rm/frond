#include "newton_image.h"

#include <algorithm>
#include <cstring>
#include "ZipfileWalker.h"
#include "sync/Sha256.h"

namespace newtonImage {
namespace {

constexpr size_t MiB = 1u << 20;
constexpr size_t versionOffset = 0x13dc;

struct Image {
    size_t size;
    uint32_t version, stage, hardware, manufacturer;
    DeviceType5 device;
    const char* digest;
    Status status{Status::accepted};
    bool shiftedData{};
};

constexpr Image images[] = {
    {4 * MiB, 0x00010000, 0x08000, 0x10001000, 0x01000000, deviceTypeNewtonOmp,
     "e348a3056dceeaee27304f8bb75701238f820c7fc5232bf7a9897c00e43413be"},
    {4 * MiB, 0x00010003, 0x08000, 0x10001000, 0x01000000, deviceTypeNewtonOmp,
     "3033a093c5b5945af153de12fb196c4dc9765bfab947e9ae70edc970a377350e", Status::accepted, true},
    {4 * MiB, 0x00010003, 0x08000, 0x10001000, 0x01000000, deviceTypeNewtonOmp,
     "9d8333382fa0470064f4ecc924fcc48bcff6d46f18e4f25a7a9f8b9e321dc1c5"},
    {4 * MiB, 0x00000000, 0x00000, 0x6e206a31, 0x00000001, deviceTypeNewtonNotepad,
     "0f40b37cded801ee14cd177e295d5a3a7787212c592ff57cd9135ebda9cab52f", Status::stagedPrototype},
    {4 * MiB, 0x00010001, 0x08000, 0x10001000, 0x01000000, deviceTypeSharpPi7000,
     "25cbc2850f466701ee0ba065548e93fa0174a78d8266c1b1bd01464bfb360772"},
    {4 * MiB, 0x00010001, 0x38000, 0x00706120, 0x01000000, deviceTypeSiemensNotePhone,
     "376531ad241646dd6048d46db90e8d7f5403e5ea549024f2fb5181073dc141eb"},
    {4 * MiB, 0x00010002, 0x08000, 0x00726377, 0x01000000, deviceTypeNewtonMp110,
     "5fe5d71336fb0480010ac64012dcd5367480d9bbd629b97d06385211992a87e4"},
    {4 * MiB, 0x00010004, 0x08000, 0x00726377, 0x01000000, deviceTypeNewtonMp120,
     "777c5d014ab82043f3a344391e39fc1609caa27f99af35e5298f835b12efb9ad"},
    {4 * MiB, 0x00010004, 0x08000, 0x00726377, 0x01000200, deviceTypeMotorolaMarco,
     "2d911eb76dcaea8787d56c2a1a079ede46d380bd1043650461184b08ecbdade5"},
    {4 * MiB, 0x06290000, 0x00000, 0x10001000, 0x01000000, deviceTypeNewtonJ1,
     "d5b9609139ed5de4388845d7a95cee635b204ad43bda90e2bec811b0265e957e", Status::prototype},
    {8 * MiB, 0x08030000, 0x00000, 0x00726377, 0x01000000, deviceTypeNewtonLindy,
     "7eb0ffdaa1454741e789aa7ba35d623b6a1081b459aa1618dbbd43ca74f4e8b3", Status::stagedPrototype},
    {8 * MiB, 0x00020001, 0x08000, 0x00726377, 0x01000000, deviceTypeNewtonMp130,
     "a9a8ffe43ef94e95479ae95e99e983334dcf52278e3e083e0ccac0ec2b64edd9"},
    {8 * MiB, 0x00020002, 0x08000, 0x10004000, 0x01000000, deviceTypeEmate300,
     "5d374ee71773fec7830f02540ff0be49dc747e458359b5ba81266fb88a872635"},
    {8 * MiB, 0x00020002, 0x08000, 0x10003000, 0x01000000, deviceTypeNewtonMp2000,
     "2f2ce27d59203d0ce48165b20d6b578749f10a7e5fbded552ee7d104eb776b76"},
    {8 * MiB, 0x00020002, 0x08000, 0x10003000, 0x01000000, deviceTypeNewtonMp2100,
     "f2f3450ee08a67e325933a57f96301bc17d97129a9f2c60aecadb795b872febe"},
};

uint32_t Word(const uint8_t* bytes) {
    return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

Result Raw(const uint8_t* bytes, size_t size, bool* shiftedData = nullptr) {
    if ((size == MiB || size == 8 * MiB) && !std::memcmp(bytes + 0x20, "DIS_", 4) &&
        frondSync::Sha256Hex(bytes, MiB) == "80bb3f4b6650aa9b843ad9c62d85a769d5c5a2973fb6d96d7f0dbd5fbc2ac781" &&
        std::all_of(bytes + MiB, bytes + size, [](uint8_t byte) { return byte == 0xff; }))
        return {Status::diagnostic, deviceTypeEmate300};
    // These Newton AIF images start with two NOPs, a branch and an exit SWI.
    if (size >= 0x80 + 0x13f4 && Word(bytes) == 0xe1a00000 && Word(bytes + 4) == 0xe1a00000 &&
        (Word(bytes + 8) & 0xff000000) == 0xeb000000 && Word(bytes + 16) == 0xef000011) {
        const auto hardware = Word(bytes + 0x80 + 0x13ec);
        if (hardware == 0x10001000 && Word(bytes + 0x80 + versionOffset) == 0x06290000)
            return frondSync::Sha256Hex(bytes, size) ==
                       "1ea0adc7b9d209b47ce25b4fe608513fe8808c3f42018d94679de7b520857a84"
                       ? Result{Status::prototype, deviceTypeNewtonJ1} : Result{Status::aif};
        if (hardware == 0x10003000 || hardware == 0x10004000) return {Status::aif};
    }
    if (size == 16 * MiB && Word(bytes + versionOffset) == 0x08030000 &&
        Word(bytes + 0x13ec) == 0x00726377) {
        constexpr size_t part = 4 * MiB;
        if (std::memcmp(bytes, bytes + part, part) ||
            std::memcmp(bytes + 2 * part, bytes + 3 * part, part)) return {Status::unknownBuild};
        std::vector<uint8_t> folded(bytes, bytes + part);
        folded.insert(folded.end(), bytes + 2 * part, bytes + 3 * part);
        return Raw(folded.data(), folded.size());
    }
    if (size != 4 * MiB && size != 8 * MiB) return {};
    bool matchedHeader = false;
    std::string digest;
    for (const auto& image : images) {
        if (size != image.size || Word(bytes + versionOffset) != image.version ||
            Word(bytes + 0x13e0) != image.stage || Word(bytes + 0x13ec) != image.hardware ||
            Word(bytes + 0x13f0) != image.manufacturer)
            continue;
        matchedHeader = true;
        if (digest.empty()) digest = frondSync::Sha256Hex(bytes, size);
        if (digest == image.digest) {
            if (shiftedData) *shiftedData = image.shiftedData;
            return {image.status, image.device};
        }
    }
    return {matchedHeader ? Status::unknownBuild : Status::unrelated};
}

void CopyRom(std::vector<uint8_t>& rom, const uint8_t* bytes, size_t size, Result image, bool shiftedData) {
    if (image.device == deviceTypeNewtonJ1 && size != 4 * MiB) {
        // The AIF's 128-byte wrapper and debug trailer are not part of the ROM.
        constexpr size_t header = 0x80, body = 0x3f65b4 + 0x2bd8;
        rom.assign(bytes + header, bytes + header + body);
        rom.resize(4 * MiB, 0xff);
    } else {
        rom.assign(bytes, bytes + size);
        if (image.status == Status::diagnostic) rom.resize(8 * MiB, 0xff);
    }
    if (shiftedData) {
        // This dump's initial writable data is shifted left by one byte.
        constexpr size_t begin = 0x3e60be, end = 0x3e741f;
        std::memmove(rom.data() + begin + 1, rom.data() + begin, end - begin - 1);
        rom[begin] = 0;
    }
}

bool LooksLikeMember(const char* name) {
    if (!name) return false;
    const size_t length = std::strlen(name);
    return length >= 4 && !std::strcmp(name + length - 4, ".rom");
}

}  // namespace

Result Inspect(uint8_t* bytes, size_t size, std::vector<uint8_t>* rom) {
    if (rom) rom->clear();
    if (!bytes || size < 4 || size > maxInputBytes) return {};
    if (std::memcmp(bytes, "PK\x03\x04", 4)) {
        bool shiftedData = false;
        const auto result = Raw(bytes, size, &shiftedData);
        if (rom && result.bootable(true)) CopyRom(*rom, bytes, size, result, shiftedData);
        return result;
    }

    ZipfileWalker zip(size, bytes);
    if (zip.GetState() == ZipfileWalker::stateError || zip.GetTotalEntries() > 16) return {};
    Result best;
    uint32_t bestVersion = 0;
    std::vector<uint8_t> selected;
    bool badArchive = false;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        if (!LooksLikeMember(zip.GetCurrentEntryName())) continue;
        const auto length = zip.GetCurrentEntrySize();
        if (length != 4 * MiB && length != 8 * MiB && length != 16 * MiB) continue;
        const auto* member = zip.GetCurrentEntryContent();
        if (!member) {
            badArchive = true;
            break;
        }
        bool shiftedData = false;
        const auto current = Raw(member, length, &shiftedData);
        if (current.status == Status::unrelated) continue;
        const auto version = Word(member + versionOffset);
        if (best.status == Status::accepted && current.status == Status::accepted &&
            (best.device != deviceTypeNewtonOmp || current.device != deviceTypeNewtonOmp ||
             bestVersion == version))
            return {Status::badArchive};
        if (current.status != Status::accepted) {
            if (best.status == Status::unrelated) {
                best = current;
                if (rom && current.otherFirmware()) CopyRom(selected, member, length, current, shiftedData);
            }
            continue;
        }
        // MAME's original MessagePad archive contains both 1.00 and 1.3.
        if (best.status == Status::accepted && version < bestVersion) continue;
        best = current;
        bestVersion = version;
        if (rom) CopyRom(selected, member, length, current, shiftedData);
    }
    if (badArchive || zip.GetState() == ZipfileWalker::stateError)
        return best.status != Status::unrelated ? Result{Status::badArchive} : Result{};
    if (rom && best.bootable(true)) rom->swap(selected);
    return best;
}

const char* Error(Status status) {
    switch (status) {
        case Status::accepted: return "This Newton model isn't available yet.";
        case Status::unknownBuild: return "This Newton ROM build isn't supported.";
        case Status::prototype: return "Turn on Allow unsupported ROMs to use this Newton prototype.";
        case Status::stagedPrototype: return "Support for this Newton prototype is pending.";
        case Status::diagnostic: return "Turn on Allow unsupported ROMs to use eMate factory diagnostics.";
        case Status::aif: return "This Newton AIF image isn't supported. Choose a stock Newton ROM.";
        case Status::badArchive: return "Choose an intact ZIP with firmware for one Newton model.";
        case Status::unrelated: return "Choose a stock Newton ROM or MAME ZIP.";
    }
    return "";
}

}  // namespace newtonImage
