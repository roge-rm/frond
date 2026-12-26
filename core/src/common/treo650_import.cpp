#include "treo650_import.h"

#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <utility>

#include <fcntl.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif

#include "palm_updater.h"
#include "treo650_firmware.h"

namespace treo650Firmware {
namespace {

namespace fs = std::filesystem;
using namespace palmUpdater;

struct Pieces {
    Bytes ipl, spl, palmLoader, htcLoader, palmOs;
};

Pieces Extract(const fs::path& path, bool anyUpdater, bool* stock) {
    const auto exe = ReadUpdater(path);
    const auto hash = frondSync::Sha256Hex(exe.data(), exe.size());
    const auto variant = identifyUpdater(exe.size(), hash);
    if (stock) *stock = variant != Variant::Unknown;
    if (variant == Variant::Unknown && !anyUpdater)
        throw std::runtime_error("Choose the Treo 650 GSM 1.20 LAP or Sprint 1.12 updater.");

    // The two stock installers have a Microsoft cabinet appended to their executable; another one is searched for.
    const size_t cabinetOffset = variant == Variant::Gsm120 ? 168608 : variant == Variant::Sprint112 ? 168609 : 0;
    auto found = ReadDatabases(AsView(exe), {
        "Treo650-ipl-cvt2.pdb", "Treo650-spl.pdb", "Treo650-palmos-tpl.zip.pdb",
        "Treo650-htc-tpl.zip.pdb", "Treo650-palmos.zip.a.pdb", "Treo650-palmos.zip.b.pdb",
        "Treo650-palmos.zip.c.pdb", "Treo650-palmos.zip.d.pdb"
    }, cabinetOffset);
    Require(variant == Variant::Unknown ? iplLayout(found[0].size()) : identifyIpl(found[0].data(), found[0].size()) == variant);
    return {std::move(found[0]), std::move(found[1]), std::move(found[2]), std::move(found[3]), JoinParts(&found[4], 4)};
}

Bytes BinFs(const Pieces& pieces) {
    constexpr size_t table = (partition + 8) * page;
    Bytes disk((partition + 9) * page);
    Put(disk, table, 0xacecafe0, 4);
    Put(disk, table + 4, 4, 4);
    Put(disk, table + 8, 2, 2);
    const Bytes* archives[] = {&pieces.palmLoader, &pieces.htcLoader, &pieces.palmOs};
    for (size_t i = 0; i < 3; ++i) {
        const size_t start = disk.size();
        const auto& bytes = *archives[i];
        Put(disk, table + 16 + 16 * i, i ? 0xa0000000 : 0xa1740000, 4);
        Put(disk, table + 20 + 16 * i, start / page - partition, 4);
        disk.resize(start + page + DivRoundUp(bytes.size(), page) * page);
        Put(disk, start, bytes.size(), 4);
        Copy(disk, start + page, AsView(bytes));
    }
    Partition(disk, 0x21, disk.size() / page - partition);
    return disk;
}

Bytes BuildFlash(const Pieces& pieces) {
    constexpr size_t spareUnits = 16;
    auto binfs = BinFs(pieces);
    const size_t binfsUnits = DivRoundUp(binfs.size(), UnitSectors(true) * page);
    const size_t nvfsStart = firstVolume + binfsUnits + spareUnits;
    Require(nvfsStart + spareUnits + 260 <= pairsPerFloor);
    const size_t nvfsUnits = pairsPerFloor - nvfsStart - spareUnits;
    return MakeFlash(AsView(pieces.spl), {{binfsUnits, spareUnits, true, true, std::move(binfs)},
                                         {nvfsUnits, spareUnits, true, true, NvfsHeader(nvfsUnits * UnitSectors(true))}},
                     1, 2);
}

bool WriteNew(const fs::path& path, const Bytes& bytes) {
#ifdef _WIN32
    const int fd = _wopen(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0600);
#else
    const int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
#endif
    if (fd < 0) return false;
    std::FILE* file = fdopen(fd, "wb");
    const bool complete = file && std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
    const int closed = file ? std::fclose(file) : close(fd);
    if (complete && closed == 0) return true;
    std::error_code error;
    fs::remove(path, error);
    return false;
}

}

std::string ImportUpdater(const std::string& inputPath, const std::string& iplPath,
                          const std::string& flashPath, bool anyUpdater, bool* stock) {
    try {
        const auto pieces = Extract(fs::u8path(inputPath), anyUpdater, stock);
        const auto flash = BuildFlash(pieces);
        const auto iplFile = fs::u8path(iplPath);
        const auto flashFile = fs::u8path(flashPath);
        if (!WriteNew(iplFile, pieces.ipl)) return "Could not write the boot file.";
        if (WriteNew(flashFile, flash)) return {};
        std::error_code error;
        fs::remove(iplFile, error);
        return "Could not write the flash image.";
    } catch (const InvalidUpdater&) {
        return "Could not read the Treo 650 updater. Choose the stock GSM 1.20 LAP or Sprint 1.12 EXE or ZIP.";
    } catch (const std::exception& error) {
        return error.what();
    }
}

}
