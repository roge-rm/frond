#include "treo680_import.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>

#include "sync/Sha256.h"
#include "treo_updater.h"
#include "../uarm/uarm/mmiodev_MdocH3.h"

namespace treo680Firmware {
namespace {

using namespace treoUpdater;

constexpr View cvtIpl = "a800f8d23a45a9c867ff6a3484653111a2b3558992c35dc31acbd1624f6e44e3";
// The ROM archives of the updaters that were tried.
constexpr View knownRoms[] = {"4a3ce0b69dcb027338b9f1b06fae1c894f8653e2dc3aa9a5773294c35ef17808",
                             "873c24dead7337cb614b2392d5f8530f86cfe655f3821ab75b7f7ed024f955f1"};

constexpr size_t sectorBytes = 512, spareAt = sectorBytes;
constexpr size_t splBytes = 512 * sectorBytes;
constexpr size_t splBlock = 5, headerBlock = 13, firstVolume = 16, spareUnits = 16;
constexpr size_t partition = 1;

// A TrueFFS volume of whole blocks. The reliable kind leaves out every other page.
struct Volume {
    size_t start, blocks;
    bool reliable;

    size_t Units() const { return blocks - spareUnits; }
    size_t SectorsPerUnit() const { return pageRows * blockPages / (reliable ? 2 : 1); }
    size_t Sectors() const { return Units() * SectorsPerUnit(); }
    size_t Row(size_t unit, size_t sector) const {
        const size_t page = sector / pageRows * (reliable ? 2 : 1);
        return ((start + unit) * blockPages + page) * pageRows + sector % pageRows;
    }
};
// The ROM archive's volume and the user store.
constexpr Volume romVolume{firstVolume, 240, true};
constexpr Volume userVolume{firstVolume + 240, blocks - firstVolume - 240, false};

void Put(Bytes& bytes, size_t at, uint32_t value, size_t width) {
    for (size_t i = 0; i < width; ++i) bytes[at + i] = uint8_t(value >> (i * 8));
}

void Copy(Bytes& bytes, size_t at, View data) { std::copy(data.begin(), data.end(), bytes.begin() + at); }

size_t DivRoundUp(size_t value, size_t divisor) { return (value + divisor - 1) / divisor; }

// The driver's 8 spare bytes. The last one sits after the chip's error codes, and also where a read of the first 8
// bytes finds it.
void WriteSector(Bytes& flash, size_t row, View data, View spare) {
    Copy(flash, row * rowBytes, data);
    Copy(flash, row * rowBytes + spareAt, spare);
    if (spare.size() == 8) flash[row * rowBytes + spareAt + 15] = uint8_t(spare[7]);
}

void PartitionTable(Bytes& disk, uint8_t type, size_t sectors) {
    disk[450] = type;
    Put(disk, 454, partition, 4);
    Put(disk, 458, sectors, 4);
    Put(disk, 510, 0xaa55, 2);
}

// The loaders and the OS in the BinFS partition the SPL reads.
Bytes RomDisk(const Bytes& palmLoader, const Bytes& htcLoader, const Bytes& os) {
    constexpr size_t table = (partition + 8) * sectorBytes;
    Bytes disk((partition + 9) * sectorBytes);
    Put(disk, table, 0xacecafe0, 4);
    Put(disk, table + 4, 4, 4);
    Put(disk, table + 8, 2, 2);
    const Bytes* archives[] = {&palmLoader, &htcLoader, &os};
    for (size_t i = 0; i < std::size(archives); ++i) {
        const size_t start = disk.size();
        const auto& bytes = *archives[i];
        Put(disk, table + 16 + 16 * i, i ? 0xa0000000 : 0xa1740000, 4);
        Put(disk, table + 20 + 16 * i, start / sectorBytes - partition, 4);
        disk.resize(start + sectorBytes + DivRoundUp(bytes.size(), sectorBytes) * sectorBytes);
        Put(disk, start, bytes.size(), 4);
        Copy(disk, start + sectorBytes, AsView(bytes));
    }
    PartitionTable(disk, 0x21, disk.size() / sectorBytes - partition);
    return disk;
}

// An empty FAT16 partition for the user store.
Bytes UserDisk(size_t sectors) {
    constexpr size_t boot = partition * sectorBytes, clusterSectors = 4;
    const size_t partitionSectors = sectors - partition;
    const size_t fatSectors = DivRoundUp(partitionSectors / clusterSectors, 256);
    Bytes disk(boot + (2 + fatSectors) * sectorBytes);
    PartitionTable(disk, 0x06, partitionSectors);
    Copy(disk, boot, "\xeb\x3c\x90MSDOS5.0");
    Put(disk, boot + 11, sectorBytes, 2);
    disk[boot + 13] = clusterSectors;
    Put(disk, boot + 14, 1, 2);
    disk[boot + 16] = 2;
    Put(disk, boot + 17, 512, 2);
    disk[boot + 21] = 0xf8;
    Put(disk, boot + 22, fatSectors, 2);
    Put(disk, boot + 24, 32, 2);
    Put(disk, boot + 26, 64, 2);
    Put(disk, boot + 28, partition, 4);
    // More than 65535 sectors, so the count goes in the long field.
    Put(disk, boot + 32, partitionSectors, 4);
    disk[boot + 36] = 0x80;
    disk[boot + 38] = 0x29;
    Put(disk, boot + 39, 1, 4);
    Copy(disk, boot + 43, "BUILTIN    FAT16   ");
    Put(disk, boot + 510, 0xaa55, 2);
    for (const auto start : {boot + sectorBytes, boot + (1 + fatSectors) * sectorBytes}) Put(disk, start, 0xfffffff8, 4);
    return disk;
}

void WriteVolume(Bytes& flash, const Volume& volume, const Bytes& disk) {
    const std::array<char, sectorBytes> zero{};
    const size_t perUnit = volume.SectorsPerUnit();
    Require(disk.size() % sectorBytes == 0 && disk.size() / sectorBytes <= volume.Sectors());
    Bytes spare(8);
    for (size_t sector = 0; sector < volume.Sectors(); ++sector) {
        const size_t unit = sector / perUnit, offset = sector % perUnit;
        Put(spare, 0, 0xb800 + offset, 2);
        Put(spare, 2, offset ? 0xc000 + offset - 1 : unit, 2);
        Put(spare, 4, offset ? 0xffffffff : volume.reliable ? 0xff70ffff : 0x0070ffff, 4);
        const View data = sector * sectorBytes < disk.size() ? AsView(disk).substr(sector * sectorBytes, sectorBytes)
                                                             : View(zero.data(), zero.size());
        WriteSector(flash, volume.Row(unit, offset), data, AsView(spare));
    }
}

// TrueFFS's list of the volumes on the chip.
Bytes MediaHeader() {
    Bytes header(sectorBytes);
    Copy(header, 0, "CNAND");
    Put(header, 0x10, 2, 4);
    Copy(header, 0x1c, "6320");
    Put(header, 0x20, 100, 4);
    Put(header, 0x24, 1, 4);
    Copy(header, 0x2c, "6100CORE0000");
    size_t entry = 0x3c;
    for (const auto& volume : {romVolume, userVolume}) {
        const uint32_t fields[] = {uint32_t(volume.blocks), uint32_t(volume.Units()), 0, 0, spareUnits,
                                   uint32_t(volume.start), uint32_t(volume.start + volume.blocks - 1),
                                   uint32_t(volume.start), volume.reliable ? 0x0c200000u : 0x0c000000u, 0xff,
                                   // The units in reliable mode, and the shift that halves their size.
                                   volume.reliable ? uint32_t(volume.Units()) : 0, volume.reliable};
        for (size_t i = 0; i < std::size(fields); ++i) Put(header, entry + 4 * i, fields[i], 4);
        entry += 0x38;
    }
    return header;
}

// The Centro's mDOC H3, kept in the second half of the G4 image: its attributes and an empty user partition.
void WriteCentroDisk(Bytes& flash) {
    const size_t first = 256 * blockPages * pageRows, user = first + MdocH3::userSector;
    Bytes disk(sectorBytes), partitionInfo(sectorBytes);
    Copy(disk, 0x56, "Migration1");
    Put(partitionInfo, 0x42, 32, 2);
    Put(partitionInfo, 0x44, 64, 2);
    WriteSector(flash, first + MdocH3::diskAttributes, AsView(disk), {});
    WriteSector(flash, first + MdocH3::partitionAttributes + 1, AsView(partitionInfo), {});
    auto volume = UserDisk(first - MdocH3::userSector);
    volume.resize(0x140 * sectorBytes);  // both FATs and the root directory
    for (size_t i = 0; i * sectorBytes < volume.size(); ++i)
        WriteSector(flash, user + i, AsView(volume).substr(i * sectorBytes, sectorBytes), {});
}

}  // namespace

bool IsIpl(const uint8_t* bytes, size_t size) {
    if (!bytes || size != iplBytes) return false;
    Bytes copy(bytes, bytes + size);
    // The Centro bring-up changes the board's tag.
    if (AsView(copy).substr(0x58, 4) == "GAND") Copy(copy, 0x58, View("LOW \0\0\0\x0c", 8));
    return frondSync::Sha256Hex(copy.data(), size) == cvtIpl;
}

bool IsFlash(const uint8_t* bytes, size_t size) {
    return bytes && size == flashBytes &&
           std::memcmp(bytes + headerBlock * blockPages * pageRows * rowBytes, "CNAND", 6) == 0 &&
           std::memcmp(bytes + splBlock * blockPages * pageRows * rowBytes + spareAt, "BIPO", 4) == 0;
}

std::string MakeFlash(const uint8_t* bytes, size_t size, Bytes& ipl, Bytes& flash, bool& stock, bool& notOne) {
    stock = false;
    notOne = true;
    try {
        Require(bytes && size > 10u << 20 && size < 64u << 20 &&
                (std::memcmp(bytes, "PK\3\4", 4) == 0 || std::memcmp(bytes, "MZ", 2) == 0));
        Files files;
        Collect(bytes, size, [](View name) {
            return name == "low-ipl-cvt.pdb" || name == "low-spl.pdb" || name == "low-htc-tpl.zip.pdb" ||
                   name.substr(0, 10) == "low-palmos";
        }, files);
        Require(files.count("low-spl.pdb") != 0);
        notOne = false;
        const auto piece = [&](const char* name) {
            const auto file = files.find(name);
            Require(file != files.end());
            return Records(AsView(file->second));
        };
        ipl = piece("low-ipl-cvt.pdb");
        Require(ipl.size() == iplBytes);
        const auto spl = piece("low-spl.pdb");
        Require(spl.size() == splBytes);
        auto os = RomArchive(files, "low-palmos.zip.");
        // Centro bring-up: CENTRO_OS names its low-palmos.zip, which the 680's loader then starts. The loader reads
        // the board's tag from the IPL and compares it with its own.
        const char* centro = getenv("CENTRO_OS");
        auto loader = spl;
        if (centro) {
            std::ifstream file(centro, std::ios::binary);
            os.assign(std::istreambuf_iterator<char>(file), {});
            Require(!os.empty());
            Copy(ipl, 0x58, View("GAND\0\0\0\7", 8));
            for (size_t at = 0; (at = AsView(loader).find(" WOL", at)) != View::npos; at += 4) Copy(loader, at, "DNAG");
        }

        flash.assign(flashBytes, 0xff);
        // The factory's record on the first page. The driver takes 0xff in the third byte as the full size chip.
        WriteSector(flash, 0, View("\0\0\xff\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 32), {});
        // The SPL has each 512 bytes twice, as it goes on the flash, in every other page.
        for (size_t sector = 0; sector < splBytes / sectorBytes; ++sector) {
            const size_t row = splBlock * blockPages * pageRows + sector / pageRows * 2 * pageRows + sector % pageRows;
            WriteSector(flash, row, AsView(loader).substr(sector * sectorBytes, sectorBytes), "BIPO");
        }
        const auto header = MediaHeader();
        for (const size_t row : {size_t(0), 2 * pageRows})
            WriteSector(flash, headerBlock * blockPages * pageRows + row, AsView(header), View("\0\0\0\0\0\0\0\0", 8));
        WriteVolume(flash, romVolume, RomDisk(piece("low-palmos-tpl.zip.pdb"), piece("low-htc-tpl.zip.pdb"), os));
        if (centro) {
            WriteCentroDisk(flash);
        } else {
            WriteVolume(flash, userVolume, UserDisk(userVolume.Sectors()));
        }

        const auto rom = frondSync::Sha256Hex(os.data(), os.size());
        stock = IsIpl(ipl.data(), ipl.size()) && std::find(std::begin(knownRoms), std::end(knownRoms), rom) != std::end(knownRoms);
        return {};
    } catch (const InvalidUpdater&) {
        return "could not read the updater, choose Palm's Treo 680 updater ZIP or EXE";
    }
}

}  // namespace treo680Firmware
