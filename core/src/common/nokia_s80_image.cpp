#include "nokia_s80_image.h"

#include <algorithm>

#include "sync/Sha256.h"
#include "zip/miniz.h"

namespace nokiaS80Image {
namespace {

constexpr size_t maxCore = 64u << 20;
constexpr size_t maxVolume = 256u << 20;
constexpr std::string_view signedMagic{"V4\x12\x99", 4};

struct KnownCore {
    std::string_view hash;
    Model model;
};
constexpr KnownCore knownCores[] = {
    {"59e8c88c52ad3926d8a8115124117c886f3f8235cdad4c0ed9850dd983b07b36", Model::nokia9300},
    {"96a02bd0347b82560a32327fc29a5862b1eb24fd8918d2278262c43379ad83bc", Model::nokia9300i},
    {"3ebde1b3ba9c8f7150540463cd0f01de5959b3d5e2cb67962cd2b3692c8308ef", Model::nokia9500},
};

uint8_t byteAt(std::string_view data, size_t offset) { return uint8_t(data[offset]); }

uint32_t read16(std::string_view data, size_t offset) {
    return byteAt(data, offset) | uint32_t(byteAt(data, offset + 1)) << 8;
}

uint32_t read32(std::string_view data, size_t offset) {
    return read16(data, offset) | read16(data, offset + 2) << 16;
}

uint32_t readBig32(std::string_view data, size_t offset) {
    return uint32_t(byteAt(data, offset)) << 24 | uint32_t(byteAt(data, offset + 1)) << 16 |
           uint32_t(byteAt(data, offset + 2)) << 8 | byteAt(data, offset + 3);
}

uint8_t sum(std::string_view data) {
    uint8_t total = 0;
    for (const char value : data) total += uint8_t(value);
    return total;
}

bool startsWith(std::string_view data, std::string_view magic) {
    return data.substr(0, magic.size()) == magic;
}

bool digit(char value) { return value >= '0' && value <= '9'; }

// 0xa2, a big-endian header length, the header, then 0x28 blocks. A block's 16 header bytes add up
// to 0x27 and its data and header byte 5 to 0.
bool readBlocks(std::string_view data, std::vector<std::string_view>& blocks) {
    if (data.size() < 5 || byteAt(data, 0) != 0xa2) return false;
    uint64_t offset = 5 + uint64_t(readBig32(data, 1));
    while (offset < data.size()) {
        if (data.size() - offset < 16) return false;
        const auto header = data.substr(size_t(offset), 16);
        const uint32_t length = readBig32(header, 8);
        offset += 16;
        if (byteAt(header, 0) != 0x28 || sum(header) != 0x27 || length > data.size() - offset) return false;
        const auto body = data.substr(size_t(offset), length);
        if (uint8_t(sum(body) + byteAt(header, 5)) != 0) return false;
        blocks.push_back(body);
        offset += length;
    }
    return offset == data.size() && !blocks.empty();
}

std::string_view onlyBlock(const std::vector<std::string_view>& blocks, std::string_view magic) {
    std::string_view found;
    for (const auto block : blocks) {
        if (!startsWith(block, magic)) continue;
        if (!found.empty()) return {};
        found = block;
    }
    return found;
}

// The ID of a signed block, like 001C03060505.22(01), or nothing.
std::string_view signedId(std::string_view block) {
    if (!startsWith(block, signedMagic) || block.size() < 0x44) return {};
    const auto id = block.substr(0x24, 0x20).substr(0, block.substr(0x24, 0x20).find('\0'));
    return std::any_of(id.begin(), id.end(), [](char c) { return c < 32 || c >= 127; }) ? std::string_view{} : id;
}

// A signed block with a version like 05.22(01) and then a raw deflate stream.
bool inflateSigned(std::string_view block, std::vector<uint8_t>& out, std::string& version) {
    constexpr std::string_view shape{"00.00(00)\0", 10};
    if (!startsWith(block, signedMagic)) return false;
    const size_t end = std::min<size_t>(block.size(), 0x100);
    for (size_t at = 0; at + shape.size() <= end; ++at) {
        bool match = true;
        for (size_t i = 0; match && i < shape.size(); ++i)
            match = shape[i] == '0' ? digit(block[at + i]) : block[at + i] == shape[i];
        if (!match) continue;
        const auto stream = block.substr(at + shape.size());
        std::vector<uint8_t> data(maxCore);
        const auto bytes = tinfl_decompress_mem_to_mem(data.data(), data.size(), stream.data(), stream.size(), 0);
        if (!bytes || bytes == TINFL_DECOMPRESS_MEM_TO_MEM_FAILED) return false;
        out.assign(data.begin(), data.begin() + bytes);
        version = block.substr(at, shape.size() - 1);
        return true;
    }
    return false;
}

// The core is the first signed block with a version.
bool inflateCore(const std::vector<std::string_view>& blocks, std::vector<uint8_t>& core, std::string& version) {
    for (const auto block : blocks)
        if (signedId(block).substr(0, 4) == "001C")
            return inflateSigned(block, core, version);
    return false;
}

// The ROM header fields a core and its extensions share, from offset 0x80 in a core and 0 in an extension.
struct RomHeader {
    uint32_t base{0}, size{0}, checksum{0};
};

RomHeader readRom(std::string_view image, size_t at) {
    if (image.size() < at + 0x2c) return {};
    return {read32(image, at + 0xc), read32(image, at + 0x10), read32(image, at + 0x28)};
}

std::string_view text(const std::vector<uint8_t>& data) {
    return {reinterpret_cast<const char*>(data.data()), data.size()};
}

// A pack has an extension ROM for each of its languages. English, language 1, is in all of them.
bool inflateExtension(const std::vector<std::string_view>& blocks, const std::vector<uint8_t>& core,
                      std::vector<uint8_t>& extension) {
    const auto main = readRom(text(core), 0x80);
    for (const auto block : blocks) {
        if (signedId(block).substr(0, 4) != "001V") continue;
        std::string version;
        if (!inflateSigned(block, extension, version)) return false;
        const auto header = readRom(text(extension), 0);
        return main.size >= core.size() && main.size <= maxCore && header.base == main.base + main.size &&
               header.size >= extension.size() && header.checksum == main.checksum;
    }
    return false;
}

struct RofsHeader {
    uint32_t directory{0}, used{0}, maximum{0};
};

bool readRofs(std::string_view image, RofsHeader& header) {
    if (image.size() < 0x30 || byteAt(image, 4) != 0x30 || read16(image, 6) != 0x200) return false;
    header = {read32(image, 8), read32(image, 0x24), read32(image, 0x2c)};
    return header.used >= 0x30 && header.used <= image.size() && header.used <= header.maximum;
}

// Every signed block of a language pack names the firmware version it goes with.
bool packMatches(const std::vector<std::string_view>& blocks, std::string_view version) {
    bool found = false;
    for (const auto block : blocks) {
        const auto id = signedId(block);
        if (id.empty()) continue;
        if (id.size() < version.size() || id.substr(id.size() - version.size()) != version) return false;
        found = true;
    }
    return found;
}

// The file can stop before the end of the volume, the rest is empty. Returns 0 if it's bad.
size_t volumeBytes(std::string_view volume) {
    if (volume.size() < 512 || volume.substr(3, 4) != "EPOC" || volume.substr(0x36, 5) != "FAT16" ||
        read16(volume, 510) != 0xaa55 || read16(volume, 11) != 512)
        return 0;
    const uint32_t reserved = read16(volume, 14), fats = byteAt(volume, 16), root = read16(volume, 17),
                   perFat = read16(volume, 22);
    uint64_t sectors = read16(volume, 19);
    if (!sectors) sectors = read32(volume, 32);
    if (!byteAt(volume, 13) || !reserved || !fats || !root || !perFat) return 0;
    const uint64_t metadata = uint64_t(reserved + fats * perFat) * 512 + root * 32;
    if (metadata > volume.size() || volume.size() > sectors * 512 || sectors * 512 > maxVolume ||
        volume.size() % 512)
        return 0;
    return size_t(sectors * 512);
}

std::vector<uint8_t> copy(std::string_view data) { return {data.begin(), data.end()}; }

Status readCore(std::string_view coreFile, Firmware& result, std::string_view& rofs, RofsHeader& rofsHeader) {
    std::vector<std::string_view> blocks;
    if (coreFile.empty() || byteAt(coreFile, 0) != 0xa2) return Status::unrelated;
    if (!readBlocks(coreFile, blocks) || !inflateCore(blocks, result.core, result.version))
        return Status::invalidCore;
    rofs = onlyBlock(blocks, "ROFS");
    if (!readRofs(rofs, rofsHeader) || rofsHeader.directory != 0x30 || rofsHeader.maximum != rofs.size())
        return Status::invalidCore;
    const auto hash = frondSync::Sha256Hex(result.core.data(), result.core.size());
    for (const auto& known : knownCores)
        if (hash == known.hash) result.model = known.model;
    if (result.model == Model::unknown) return Status::otherFirmware;
    return Status::accepted;
}

}  // namespace

std::vector<uint8_t> Firmware::rom() const {
    auto image = core;
    if (extension.empty()) return image;
    image.resize(readRom(text(core), 0x80).size, 0xff);
    image.insert(image.end(), extension.begin(), extension.end());
    return image;
}

bool LooksLikeCore(std::string_view input) {
    std::vector<std::string_view> blocks;
    return readBlocks(input, blocks) && !onlyBlock(blocks, "ROFS").empty();
}

Status Import(std::string_view coreFile, std::string_view language, std::string_view user,
              Model wanted, Firmware& firmware) {
    Firmware result;
    std::string_view rofs;
    RofsHeader rofsHeader;
    const auto coreStatus = readCore(coreFile, result, rofs, rofsHeader);
    if (coreStatus != Status::accepted) return coreStatus;
    if (wanted != Model::unknown && result.model != wanted) return Status::wrongModel;

    if (language.empty()) return Status::missingLanguage;
    std::vector<std::string_view> blocks;
    if (!readBlocks(language, blocks)) return Status::invalidLanguage;
    const auto rofx = onlyBlock(blocks, "ROFx");
    RofsHeader rofxHeader;
    if (!readRofs(rofx, rofxHeader)) return Status::invalidLanguage;
    // ROFx is linked to sit where the ROFS partition ends.
    if (rofxHeader.directory != uint64_t(rofsHeader.maximum) + 0x30 || !packMatches(blocks, result.version))
        return Status::otherLanguage;
    if (!inflateExtension(blocks, result.core, result.extension)) return Status::invalidLanguage;

    if (user.empty()) return Status::missingUser;
    blocks.clear();
    if (!readBlocks(user, blocks)) return Status::invalidUser;
    const auto volume = onlyBlock(blocks, "\xe9");
    const size_t bytes = volumeBytes(volume);
    if (!bytes) return Status::invalidUser;

    result.rofs = copy(rofs);
    result.rofx = copy(rofx);
    result.user = copy(volume);
    result.user.resize(bytes);
    firmware = std::move(result);
    return Status::accepted;
}

Model DetectCore(std::string_view input) {
    Firmware firmware;
    std::string_view rofs;
    RofsHeader header;
    return readCore(input, firmware, rofs, header) == Status::accepted ? firmware.model : Model::unknown;
}

const char* Error(Status status) {
    switch (status) {
        case Status::unrelated: return "This isn't a Nokia flash file.";
        case Status::invalidCore: return "The Nokia core file (.c01) is damaged or incomplete.";
        case Status::otherFirmware: return "This Nokia firmware version isn't supported.";
        case Status::wrongModel: return "This firmware is for another Nokia Communicator.";
        case Status::missingLanguage: return "The Nokia Communicator also needs its language pack (.l18 or similar).";
        case Status::invalidLanguage: return "The Nokia language pack is damaged or incomplete.";
        case Status::otherLanguage: return "The Nokia language pack is for a different firmware version.";
        case Status::missingUser: return "The Nokia Communicator also needs its user disk (.u18 or similar).";
        case Status::invalidUser: return "The Nokia user disk is damaged or incomplete.";
        case Status::accepted: return "";
    }
    return "";
}

}  // namespace nokiaS80Image
