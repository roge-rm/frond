#ifndef FROND_TREO_UPDATER_H
#define FROND_TREO_UPDATER_H

#include <algorithm>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "ZipfileWalker.h"

// Reads the ROM pieces of the Treo updaters that keep them as loose databases in a ZIP.
namespace treoUpdater {

using Bytes = std::vector<uint8_t>;
using View = std::string_view;

struct InvalidUpdater {};

inline void Require(bool condition) {
    if (!condition) throw InvalidUpdater{};
}

inline View AsView(const Bytes& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

inline View Slice(View input, size_t offset, size_t size) {
    Require(offset <= input.size() && size <= input.size() - offset);
    return input.substr(offset, size);
}

inline uint32_t Big(View input, size_t offset, size_t width) {
    uint32_t value = 0;
    for (const char byte : Slice(input, offset, width)) value = (value << 8) | uint8_t(byte);
    return value;
}

// The data of a ROM database's records, each one "DBLK" and its length.
inline Bytes Records(View pdb) {
    const size_t count = Big(pdb, 76, 2);
    Require(Slice(pdb, 60, 8) == "datahROM" && count && 78 + 8 * count <= pdb.size());
    Bytes result;
    result.reserve(pdb.size());
    for (size_t i = 0; i < count; ++i) {
        const size_t start = Big(pdb, 78 + 8 * i, 4);
        const size_t end = i + 1 == count ? pdb.size() : Big(pdb, 78 + 8 * (i + 1), 4);
        Require(start >= 78 + 8 * count && end >= start && end - start >= 8);
        const auto record = Slice(pdb, start, end - start);
        Require(record.substr(0, 4) == "DBLK" && Big(record, 4, 4) == record.size() - 8);
        result.insert(result.end(), record.begin() + 8, record.end());
    }
    return result;
}

using Files = std::map<std::string, Bytes>;

// Collects the ROM databases by file name. The desktop updater's ZIP holds an executable that is a ZIP too.
inline void Collect(const uint8_t* bytes, size_t size, const std::function<bool(View)>& wanted, Files& files,
                    bool nested = false) {
    ZipfileWalker zip(size, const_cast<uint8_t*>(bytes));
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        std::string name = zip.GetCurrentEntryName();
        name.erase(0, name.find_last_of('/') + 1);
        const auto ends = [&](View tail) {
            return name.size() >= tail.size() && name.compare(name.size() - tail.size(), tail.size(), tail) == 0;
        };
        const size_t length = zip.GetCurrentEntrySize();
        if (!nested && ends(".exe") && length < 64u << 20) {
            const auto* contents = zip.GetCurrentEntryContent();
            Require(contents != nullptr);
            Collect(contents, length, wanted, files, true);
            continue;
        }
        if (!wanted(name) || !ends(".pdb") || ends(".md5.pdb")) continue;
        Require(length <= 4u << 20 && files.size() < 64);
        const auto* contents = zip.GetCurrentEntryContent();
        Require(contents != nullptr);
        files[name].assign(contents, contents + length);
    }
}

// Joins the ROM archive's parts, a onwards. The first one starts with "HACKSPLIT:NN:" and the total size.
inline Bytes RomArchive(const Files& files, const std::string& stem) {
    Bytes result;
    size_t declared = 0;
    for (char part = 'a'; part <= 'z'; ++part) {
        const auto file = files.find(stem + part + ".pdb");
        if (file == files.end()) break;
        const auto bytes = Records(AsView(file->second));
        auto data = AsView(bytes);
        if (part == 'a') {
            Require(data.size() >= 32 && Slice(data, 0, 10) == "HACKSPLIT:" && Slice(data, 12, 1) == ":");
            for (size_t at = 13; at < 32 && data[at]; ++at) {
                Require(data[at] >= '0' && data[at] <= '9' && declared < 1u << 26);
                declared = declared * 10 + size_t(data[at] - '0');
            }
            data = Slice(data, 32, data.size() - 32);
        }
        result.insert(result.end(), data.begin(), data.end());
    }
    Require(declared && result.size() == declared);
    return result;
}

}  // namespace treoUpdater

#endif
