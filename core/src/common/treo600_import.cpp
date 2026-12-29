#include "treo600_import.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>
#include <vector>

#define ZLIB_CONST
#include <zlib.h>

#include "ZipfileWalker.h"
#include "plp/PlpLink.h"
#include "storage/WriteNew.h"

namespace treo600Firmware {
namespace {

using Bytes = std::vector<uint8_t>;
using View = std::string_view;
namespace fs = std::filesystem;

constexpr size_t maxUpdater = 16u << 20;
constexpr size_t maxInner = 16u << 20;  // the unpacked updater, a little larger than the flash
constexpr size_t romBlock = 16384;
constexpr size_t tokens = 0x10000;
constexpr char damaged[] = "The Treo 600 updater is damaged.";

void Require(bool condition, const char* message = "Could not read the Treo 600 updater.") {
    if (!condition) throw std::runtime_error(message);
}

View AsView(const Bytes& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

uint32_t Big(View input, size_t offset, size_t width) {
    Require(offset <= input.size() && width <= input.size() - offset);
    uint32_t value = 0;
    for (const char byte : input.substr(offset, width)) value = (value << 8) | uint8_t(byte);
    return value;
}

struct Resource {
    View type;
    uint16_t id;
    View data;
};

std::vector<Resource> Resources(View prc) {
    Require(prc.size() >= 78 && (Big(prc, 32, 2) & 1));
    const size_t count = Big(prc, 76, 2);
    const size_t data = 78 + 10 * count;
    Require(count && data <= prc.size());
    std::vector<Resource> result;
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const size_t entry = 78 + 10 * i;
        const size_t start = Big(prc, entry + 6, 4);
        const size_t end = i + 1 == count ? prc.size() : Big(prc, entry + 16, 4);
        Require(start >= data && start <= end && end <= prc.size());
        result.push_back({prc.substr(entry, 4), uint16_t(Big(prc, entry + 4, 2)), prc.substr(start, end - start)});
    }
    return result;
}

// One type's resources joined in id order. A gap means a damaged file.
Bytes Join(const std::vector<Resource>& resources, View type) {
    std::vector<const Resource*> parts;
    for (const auto& resource : resources)
        if (resource.type == type) parts.push_back(&resource);
    std::sort(parts.begin(), parts.end(), [](const auto* a, const auto* b) { return a->id < b->id; });
    Bytes joined;
    for (size_t i = 0; i < parts.size(); ++i) {
        Require(parts[i]->id == parts[0]->id + i);
        joined.insert(joined.end(), parts[i]->data.begin(), parts[i]->data.end());
    }
    return joined;
}

Bytes Inflate(const Bytes& packed) {
    z_stream stream{};
    Require(inflateInit(&stream) == Z_OK);
    Bytes output(maxInner);
    stream.next_in = packed.data();
    stream.avail_in = uInt(packed.size());
    stream.next_out = output.data();
    stream.avail_out = uInt(output.size());
    const bool complete = inflate(&stream, Z_FINISH) == Z_STREAM_END;
    output.resize(stream.total_out);
    inflateEnd(&stream);
    Require(complete);
    return output;
}

bool IsPrc(View file) { return file.size() >= 78 && file.substr(60, 4) == "appl"; }

// The resource type that carries the ROM. The updater numbers its files, so it is found by the name inside.
View RomPart(const std::vector<Resource>& resources) {
    for (const auto& resource : resources)
        if (resource.id == 0 && resource.data.size() >= 78 && resource.data.substr(0, 9) == View("ROM0.prc\0", 9) &&
            resource.data.substr(60, 8) == "Lz7CLz7C")
            return resource.type;
    return {};
}

bool HasRom(const Bytes& prc) {
    try {
        return !RomPart(Resources(AsView(prc))).empty();
    } catch (const std::exception&) {
        return false;
    }
}

struct Found {
    Bytes prc;
    bool damaged = false;  // its zip entry doesn't unpack, and prc is what could be read
};

// The updater PRC, out of its zip if need be. With no whole updater in the zip it's a damaged entry, else another
// app, else empty.
Found FindPrc(const uint8_t* file, size_t size) {
    if (size < 78 || size > maxUpdater) return {};
    const View start(reinterpret_cast<const char*>(file), 78);
    if (start.substr(0, 4) != "PK\x03\x04") return IsPrc(start) ? Found{Bytes(file, file + size)} : Found{};

    ZipfileWalker zip(size, const_cast<uint8_t*>(file));  // only read
    if (zip.GetTotalEntries() > 64) return {};
    Found other, broken;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        std::string name(zip.GetCurrentEntryName());
        for (char& c : name)
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        const size_t length = zip.GetCurrentEntrySize();
        if (name.size() < 4 || name.substr(name.size() - 4) != ".prc" || length < 78 || length > maxUpdater) continue;
        if (const uint8_t* data = zip.GetCurrentEntryContent()) {
            if (!IsPrc({reinterpret_cast<const char*>(data), length})) continue;
            Bytes prc(data, data + length);
            if (HasRom(prc)) return {std::move(prc)};
            if (other.prc.empty()) other.prc = std::move(prc);
        } else if (!broken.damaged || !HasRom(broken.prc)) {
            broken = {zip.GetDamagedEntryContent(), true};
        }
    }
    return broken.damaged ? broken : other;
}

// The whole file, or empty when it can't be an updater.
Bytes ReadUpdater(const std::string& path) {
    std::ifstream stream(fs::u8path(path), std::ios::binary | std::ios::ate);
    const auto size = stream ? std::streamoff(stream.tellg()) : 0;
    if (size < 78 || size > std::streamoff(maxUpdater)) return {};
    char start[78];
    stream.seekg(0);
    if (!stream.read(start, sizeof(start))) return {};
    if (View(start, 4) != "PK\x03\x04" && !IsPrc({start, sizeof(start)})) return {};
    Bytes file(static_cast<size_t>(size));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(file.data()), size)) return {};
    return file;
}

Bytes Flash(const Bytes& prc) {
    const auto outer = Resources(AsView(prc));
    const View part = RomPart(outer);
    Require(!part.empty(), "Choose the Treo 600 GSM ROM updater.");
    const Bytes packed = Join(outer, part);
    const Bytes unpacked = Inflate(Join(Resources(AsView(packed)), "CSDa"));
    const auto inner = Resources(AsView(unpacked));
    for (const auto& resource : inner) Require(resource.type != "RomI" || resource.data.size() == romBlock);
    Bytes flash = Join(inner, "RomI");
    const auto sum = std::find_if(inner.begin(), inner.end(), [](const auto& r) { return r.type == "Cr16"; });
    Require(sum != inner.end() && !flash.empty() &&
                std::strtoul(std::string(sum->data).c_str(), nullptr, 16) == frondPlp::Crc16(flash.data(), flash.size()),
            damaged);
    return flash;
}

}  // namespace

std::string_view RadioModel(std::string_view flash) {
    // Each token is a reversed four letter name, a length and its text.
    for (size_t at = tokens; at + 8 <= flash.size() && at < tokens + 0x200;) {
        const auto name = flash.substr(at, 4);
        size_t length = 0;
        for (int i = 3; i >= 0; --i) length = (length << 8) | uint8_t(flash[at + 4 + i]);
        if (length > 0x100 || length > flash.size() - at - 8) return {};
        if (name == "mnrc") return flash.substr(at + 8, length);
        at += 8 + length;
    }
    return {};
}

bool IsUpdater(const uint8_t* data, size_t size) {
    try {
        const auto found = FindPrc(data, size);
        return IsPrc(AsView(found.prc)) && HasRom(found.prc);
    } catch (const std::exception&) {
        return false;
    }
}

bool IsUpdater(const std::string& inputPath) {
    try {
        const auto file = ReadUpdater(inputPath);
        return IsUpdater(file.data(), file.size());
    } catch (const std::exception&) {
        return false;
    }
}

std::string MakeFlash(const uint8_t* data, size_t size, std::vector<uint8_t>& flash) {
    try {
        const auto found = FindPrc(data, size);
        Require(!found.damaged, damaged);
        Require(!found.prc.empty(), "Choose the Treo 600 GSM ROM updater.");
        auto made = Flash(found.prc);
        Require(made.size() == flashBytes && RadioModel(AsView(made)) == "CROW",
                "This is a CDMA Treo 600 updater. Only the GSM model is supported.");
        flash = std::move(made);
        return {};
    } catch (const std::exception& error) {
        return error.what();
    }
}

std::string ImportUpdater(const std::string& inputPath, const std::string& outputPath) {
    try {
        const auto file = ReadUpdater(inputPath);
        Bytes flash;
        const auto why = MakeFlash(file.data(), file.size(), flash);
        if (!why.empty()) return why;
        if (!frondStorage::writeNewFile(fs::u8path(outputPath), ".treo600-rom-", flash.data(), flash.size()))
            return "Couldn't save the firmware.";
        return {};
    } catch (const std::exception& error) {
        return error.what();
    }
}

std::vector<uint8_t> RomImage(const uint8_t* flash, size_t size) {
    // The chunk table: "head", its size, the count and the unpacked bytes, then a kind, two sizes and an offset a chunk.
    constexpr size_t table = 0x11000, entry = 16, maxRom = 16u << 20;
    const auto word = [&](size_t at) {
        return uint32_t(flash[at]) | uint32_t(flash[at + 1]) << 8 | uint32_t(flash[at + 2]) << 16 | uint32_t(flash[at + 3]) << 24;
    };
    if (size < table + entry || std::memcmp(flash + table, "head", 4)) return {};
    const size_t count = word(table + 8);
    if (count > (size - table) / entry - 1) return {};
    Bytes rom;
    for (size_t i = 1; i <= count; ++i) {
        const size_t at = table + i * entry, stored = word(at + 4), full = word(at + 8), offset = word(at + 12);
        if (offset > size - table || stored > size - table - offset || full > maxRom - rom.size()) return {};
        const auto* data = flash + table + offset;
        const size_t start = rom.size();
        rom.resize(start + full);
        if (!std::memcmp(flash + at, "zlib", 4)) {
            uLongf made = uLongf(full);
            if (uncompress(rom.data() + start, &made, data, uLong(stored)) != Z_OK || made != full) return {};
        } else if (stored == full) std::copy_n(data, full, rom.begin() + start);
        else return {};
    }
    return rom;
}

}  // namespace treo600Firmware
