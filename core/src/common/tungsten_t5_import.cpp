#include "tungsten_t5_import.h"

#include <cstring>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "ZipfileWalker.h"
#include "palm_updater.h"
#include "sync/Sha256.h"

namespace tungstenT5Firmware {
namespace {
using namespace palmUpdater;

static_assert(flashBytes == floors * rows * row);
constexpr size_t zipBytes = 15552040, exeBytes = 15654985;

struct Pieces {
    Bytes ipl, spl, os;
};

// The OS file is the whole BinFS partition. Its second slot holds the OS as a ZIP with its boot.conf.
bool IsT5Os(const Bytes& os) {
    constexpr size_t table = 8 * page;
    const auto view = AsView(os);
    if (Little(view, table, 4) != 0xacecafe0) return false;
    const size_t start = size_t(Little(view, table + 36, 4)) * page;
    const size_t size = Little(view, start, 4);
    const auto archive = Slice(view, start + page, size);
    Bytes copy(archive.begin(), archive.end());
    ZipfileWalker zip(copy.size(), copy.data());
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        if (View(zip.GetCurrentEntryName()) != "boot.conf") continue;
        const auto length = zip.GetCurrentEntrySize();
        const auto* contents = zip.GetCurrentEntryContent();
        return contents && View(reinterpret_cast<const char*>(contents), length).find("halID=aTT5\r") != View::npos;
    }
    return false;
}

Pieces Extract(const uint8_t* bytes, size_t size) {
    const auto exe = UpdaterExecutable(bytes, size);
    auto found = ReadDatabases(AsView(exe), {
        "Tungsten-T5-ipl.pdb", "Tungsten-T5-spl.pdb", "Tungsten-T5-os.a.pdb", "Tungsten-T5-os.b.pdb",
        "Tungsten-T5-os.c.pdb", "Tungsten-T5-os.d.pdb", "Tungsten-T5-os.e.pdb", "Tungsten-T5-os.f.pdb",
        "Tungsten-T5-os.g.pdb"
    });
    Pieces pieces{std::move(found[0]), std::move(found[1]), JoinParts(&found[2], 7)};
    Require(pieces.ipl.size() == iplBytes && IsT5Os(pieces.os));
    return pieces;
}
}

bool IsStockUpdater(const uint8_t* bytes, size_t size) {
    if (!bytes || !UpdaterSize(size)) return false;
    const auto sha = frondSync::Sha256Hex(bytes, size);
    return sha == (size == zipBytes ? "9dfbf8a8f99e2ffc61d1f30d89bdf5e061c449de3279531b6228f0e842d0e5a6"
                                    : "e7e90b5babbbd91558d57c3dde1ba05cf7290773b28258cd9eb2b5745f5c7bbb");
}

bool UpdaterSize(size_t size) { return size == zipBytes || size == exeBytes; }

bool IsUpdater(const uint8_t* bytes, size_t size) {
    try {
        Extract(bytes, size);
        return true;
    } catch (const InvalidUpdater&) {
        return false;
    }
}

std::string MakeMachine(const uint8_t* bytes, size_t size, Bytes& ipl, Bytes& flash) {
    try {
        auto pieces = Extract(bytes, size);
        // The updater gives the first two disks these sizes and the internal drive the rest.
        constexpr size_t programDisk = 0xf00000, storeDisk = 0x4000000, spare = 16;
        Bytes disk(page + pieces.os.size());
        Partition(disk, 0x21, programDisk / page - partition);
        Copy(disk, page, AsView(pieces.os));
        const size_t programUnits = programDisk / (UnitSectors(true) * page);
        const size_t storeUnits = storeDisk / (UnitSectors(false) * page);
        Require(disk.size() <= programDisk);
        const size_t storeStart = PairAfter(firstVolume, programUnits + spare);
        const size_t driveStart = PairAfter(storeStart, storeUnits + spare);
        flash = MakeFlash(AsView(pieces.spl), {{programUnits, spare, true, false, std::move(disk)},
                                              {storeUnits, spare, false, false, {}},
                                              {PairsFrom(driveStart, floors) - spare, spare, false, false, {}}},
                          floors, 2);
        ipl = std::move(pieces.ipl);
        return {};
    } catch (const InvalidUpdater&) {
        return "Could not read the Tungsten T5 updater. Choose the stock 1.1 EXE or ZIP.";
    } catch (const std::exception& error) {
        return error.what();
    }
}

bool IsBootImage(const uint8_t* bytes, size_t size) {
    if (!bytes || size != flashBytes || std::memcmp(bytes + 5 * pairRows * row + page, "BIPO", 4) != 0) return false;
    for (size_t floor = 0; floor < floors; ++floor) {
        const auto* header = bytes + (floor * pairsPerFloor + (floor ? 5 : 13)) * pairRows * row;
        if (std::memcmp(header, "CNAND", 6) != 0) return false;
    }
    return true;
}

}
