#include "treo700p_import.h"

#include <algorithm>
#include <map>
#include <string_view>

#include "ZipfileWalker.h"
#include "sync/Sha256.h"

namespace treo700pFirmware {
namespace {

using Bytes = std::vector<uint8_t>;
using View = std::string_view;

struct Model {
    DeviceType5 type;
    View prefix, ipl;
    size_t norBytes;
    View sha256;  // of the finished NOR image
};
constexpr Model models[] = {
    {deviceTypePalmTreo700p, "ventura-", "ipl-dvt", ventura, "63eedc68459f4904871a2368856844ab2134fa44b6d26eba89de4472c8ec1c41"},
    {deviceTypePalmTreo755p, "torino-", "ipl-pvt", torino, "2532d3966e12015781301a44e1142de5bf451ad55a02e5db1807fcdd3c4b3d81"},
};

struct InvalidUpdater {};

void Require(bool condition) {
    if (!condition) throw InvalidUpdater{};
}

View AsView(const Bytes& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

View Slice(View input, size_t offset, size_t size) {
    Require(offset <= input.size() && size <= input.size() - offset);
    return input.substr(offset, size);
}

uint32_t Big(View input, size_t offset, size_t width) {
    uint32_t value = 0;
    for (const char byte : Slice(input, offset, width)) value = (value << 8) | uint8_t(byte);
    return value;
}

// The data of a ROM database's records, each one "DBLK" and its length.
Bytes Records(View pdb) {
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
void Collect(const uint8_t* bytes, size_t size, Files& files, bool nested = false) {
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
            Collect(contents, length, files, true);
            continue;
        }
        const bool wanted = std::any_of(std::begin(models), std::end(models),
            [&](const Model& model) { return View(name).substr(0, model.prefix.size()) == model.prefix; });
        if (!wanted || !ends(".pdb") || ends(".md5.pdb")) continue;
        Require(length <= 4u << 20 && files.size() < 64);
        const auto* contents = zip.GetCurrentEntryContent();
        Require(contents != nullptr);
        files[name].assign(contents, contents + length);
    }
}

// Joins the ROM archive's parts, a onwards. The first one starts with "HACKSPLIT:NN:" and the total size.
Bytes RomArchive(const Files& files, const std::string& stem) {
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

void Place(Bytes& nor, size_t offset, View data) { std::copy(data.begin(), data.end(), nor.begin() + offset); }

}  // namespace

std::string MakeNor(const uint8_t* bytes, size_t size, Bytes& nor, DeviceType5& type, bool& stock) {
    type = deviceTypeInvalid;
    stock = false;
    try {
        Require(IsArchive(bytes, size));
        Files files;
        Collect(bytes, size, files);
        const auto model = std::find_if(std::begin(models), std::end(models), [&](const Model& candidate) {
            return files.count(std::string(candidate.prefix) + "spl.pdb") != 0;
        });
        Require(model != std::end(models));
        type = model->type;
        const std::string prefix(model->prefix);
        const auto piece = [&](View name, size_t length) {
            const auto file = files.find(prefix + std::string(name) + ".pdb");
            Require(file != files.end());
            auto data = Records(AsView(file->second));
            Require(data.size() == length);
            return data;
        };
        auto archive = RomArchive(files, prefix + "rom.zip.");
        const size_t romBytes = model->norBytes - romOffset;
        ZipfileWalker rom(archive.size(), archive.data());
        Require(rom.GetState() == ZipfileWalker::stateOpen && rom.GetTotalEntries() == 1 &&
                rom.GetCurrentEntrySize() == romBytes);
        const auto* contents = rom.GetCurrentEntryContent();
        Require(contents != nullptr);

        nor.assign(model->norBytes, 0xff);
        Place(nor, 0, AsView(piece(model->ipl, iplBytes)));
        Place(nor, splOffset, AsView(piece("spl", splBytes)));
        Place(nor, loaderOffset, AsView(piece("bl", splBytes)));
        std::copy(contents, contents + romBytes, nor.begin() + romOffset);
        Require(IdentifyNor(nor.data(), nor.size()) == model->type);
        stock = frondSync::Sha256Hex(nor.data(), nor.size()) == model->sha256;
        return {};
    } catch (const InvalidUpdater&) {
        return "could not read the updater, choose Palm's Treo 700p or 755p updater ZIP or EXE";
    }
}

}  // namespace treo700pFirmware
