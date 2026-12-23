#include "treo700p_import.h"

#include <algorithm>
#include <string_view>

#include "sync/Sha256.h"
#include "treo_updater.h"

namespace treo700pFirmware {
namespace {

using namespace treoUpdater;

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

void Place(Bytes& nor, size_t offset, View data) { std::copy(data.begin(), data.end(), nor.begin() + offset); }

}  // namespace

std::string MakeNor(const uint8_t* bytes, size_t size, Bytes& nor, DeviceType5& type, bool& stock) {
    type = deviceTypeInvalid;
    stock = false;
    try {
        Require(IsArchive(bytes, size));
        Files files;
        Collect(bytes, size, [](View name) {
            return std::any_of(std::begin(models), std::end(models), [&](const Model& candidate) {
                return name.substr(0, candidate.prefix.size()) == candidate.prefix;
            });
        }, files);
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
