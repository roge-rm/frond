#include "lifedrive_import.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string_view>
#include <utility>

#include "ZipfileWalker.h"
#include "palm_updater.h"
#include "sync/Sha256.h"

namespace lifeDriveFirmware {
namespace {
using namespace palmUpdater;

constexpr size_t zipBytes = 22355465, exeBytes = 22456694;
constexpr size_t iplBytes = 2048, splBytes = 65536, tplBytes = 196608;
constexpr size_t splStart = 0x10000, recoveryStart = 0x20000, tplStart = 0x30000;

struct Volume {
    uint8_t type;
    uint32_t start, sectors;
};
// The program store, the ROM and the user's drive. The gaps are the usual first track.
constexpr Volume volumes[] = {{0x06, 63, 134016}, {0x00, 134079, 45184}, {0x0b, 179263, 7818112}};
constexpr const Volume& romVolume = volumes[1];
static_assert(volumes[2].start + uint64_t(volumes[2].sectors) == driveSectors);

struct Pieces {
    Bytes ipl, spl, recovery, tpl, os;
};

bool IsLifeDriveOs(Bytes os) {
    ZipfileWalker zip(os.size(), os.data());
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        if (View(zip.GetCurrentEntryName()) != "boot.conf") continue;
        const auto length = zip.GetCurrentEntrySize();
        const auto* contents = zip.GetCurrentEntryContent();
        return contents && View(reinterpret_cast<const char*>(contents), length).find("halID=\"aTuX\"") != View::npos;
    }
    return false;
}

Pieces Extract(const uint8_t* bytes, size_t size) {
    const auto exe = UpdaterExecutable(bytes, size);
    // The updater has two IPLs for two board revisions. This one is for the later board.
    auto found = ReadDatabases(AsView(exe), {
        "brahma-ipl-dvt2.pdb", "brahma-spl.pdb", "brahma-recoveryspl.pdb", "brahma-palmos-tpl.pdb",
        "brahma-palmos.zip.a.pdb", "brahma-palmos.zip.b.pdb", "brahma-palmos.zip.c.pdb", "brahma-palmos.zip.d.pdb",
        "brahma-palmos.zip.e.pdb", "brahma-palmos.zip.f.pdb", "brahma-palmos.zip.g.pdb", "brahma-palmos.zip.h.pdb",
        "brahma-palmos.zip.i.pdb", "brahma-palmos.zip.j.pdb"
    });
    Pieces pieces{std::move(found[0]), std::move(found[1]), std::move(found[2]), std::move(found[3]),
                  JoinParts(&found[4], 10)};
    Require(pieces.ipl.size() == iplBytes && pieces.spl.size() == splBytes && pieces.tpl.size() == tplBytes &&
            !pieces.recovery.empty() && pieces.recovery.size() <= tplStart - recoveryStart && IsLifeDriveOs(pieces.os));
    return pieces;
}

// The boot loader reads the cylinder, head and sector fields, on 255 heads of 63 sectors.
void PutChs(Bytes& sector, size_t at, uint32_t lba) {
    constexpr uint32_t heads = 255, track = 63;
    const uint32_t cylinder = lba / (heads * track);
    sector[at] = uint8_t(lba / track % heads);
    sector[at + 1] = uint8_t((lba % track + 1) | (cylinder >> 8 << 6));
    sector[at + 2] = uint8_t(cylinder);
}

Bytes PartitionTable() {
    Bytes sector(page);
    for (size_t i = 0; i < std::size(volumes); ++i) {
        const auto& volume = volumes[i];
        const size_t entry = 446 + i * 16;
        PutChs(sector, entry + 1, volume.start);
        sector[entry + 4] = volume.type;
        PutChs(sector, entry + 5, volume.start + volume.sectors - 1);
        Put(sector, entry + 8, volume.start, 4);
        Put(sector, entry + 12, volume.sectors, 4);
    }
    Put(sector, 510, 0xaa55, 2);
    return sector;
}

// One slot that starts a sector into the partition: the ZIP's length, then the ZIP.
Bytes RomPartition(const Bytes& os) {
    Bytes bytes(2 * page + os.size());
    Require(bytes.size() <= size_t(romVolume.sectors) * page);
    const uint32_t header[] = {0xacecafe0, 4, 0x10000, 0, 0, romVolume.start + 1, 0xb000, 0};
    for (size_t i = 0; i < std::size(header); ++i) Put(bytes, i * 4, header[i], 4);
    Put(bytes, page, uint32_t(os.size()), 4);
    Copy(bytes, 2 * page, AsView(os));
    return bytes;
}
}

bool IsStockUpdater(const uint8_t* bytes, size_t size) {
    if (!bytes || !UpdaterSize(size)) return false;
    const auto sha = frondSync::Sha256Hex(bytes, size);
    return sha == (size == zipBytes ? "c59244055e276758e0c18b09ee1a50f08a109ceb7c532027850171589c941e12"
                                    : "d09a578eac183c77fe98e93c47cc1540b1b153b0ffc36b23836fdf1237781ef9");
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

std::string MakeMachine(const uint8_t* bytes, size_t size, Bytes& nor, std::vector<DrivePiece>& drive) {
    try {
        const auto pieces = Extract(bytes, size);
        // 0x4000 to 0x6000 is the token store, blank on a new machine.
        nor.assign(norBytes, 0xff);
        Copy(nor, 0, AsView(pieces.ipl));
        Copy(nor, splStart, AsView(pieces.spl));
        Copy(nor, recoveryStart, AsView(pieces.recovery));
        Copy(nor, tplStart, AsView(pieces.tpl));
        drive.clear();
        drive.push_back({0, PartitionTable()});
        drive.push_back({uint64_t(romVolume.start) * page, RomPartition(pieces.os)});
        return {};
    } catch (const InvalidUpdater&) {
        return "Could not read the LifeDrive updater. Choose the stock 2.0 EXE or ZIP.";
    } catch (const std::exception& error) {
        return error.what();
    }
}

bool IsNor(const uint8_t* bytes, size_t size) {
    if (!bytes || size != norBytes) return false;
    // The first instruction of the IPL, SPL and TPL.
    const View view(reinterpret_cast<const char*>(bytes), size);
    return Little(view, 0, 4) == 0xe59ff018 && Little(view, splStart, 4) == 0xea00000a &&
           Little(view, tplStart, 4) == 0xe59fd008;
}

bool IsPartitionTable(const uint8_t* sector, size_t size) {
    if (!sector || size < page) return false;
    const auto table = PartitionTable();
    return std::memcmp(sector + 446, table.data() + 446, 3 * 16) == 0 && sector[510] == 0x55 && sector[511] == 0xaa;
}

}
