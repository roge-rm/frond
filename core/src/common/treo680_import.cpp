#include "treo680_import.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <tuple>

#include "sync/Sha256.h"
#include "treo_updater.h"
#include "zip/zip.h"
#include "../uarm/uarm/mmiodev_MdocH3.h"

namespace treo680Firmware {
namespace {

using namespace treoUpdater;

constexpr View cvtIpl = "a800f8d23a45a9c867ff6a3484653111a2b3558992c35dc31acbd1624f6e44e3";
// The ROM archives of the updaters that were tried.
constexpr View knownRoms[] = {"4a3ce0b69dcb027338b9f1b06fae1c894f8653e2dc3aa9a5773294c35ef17808",
                             "873c24dead7337cb614b2392d5f8530f86cfe655f3821ab75b7f7ed024f955f1"};

// The DALs of the Centro ROMs that were tried, Sprint's and Verizon's.
constexpr View knownCentroDals[] = {"12f8f1fd17c0f44bb38c03994b0678228253785d824386a4e32087b580e4e66c",
                                    "b831141a842a54407b6a6e45a35e89dd90df5fc9ce4119b7d288f91cdb285c2b"};

// The board's tag in the boot block, and in the loader that compares it with its own.
constexpr size_t boardTagAt = 0x58;
constexpr View treoTag{"LOW \0\0\0\x0c", 8}, centroTag{"GAND\0\0\0\7", 8};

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

// The table of the loaders in a BinFS partition.
constexpr size_t loaderTable = (partition + 8) * sectorBytes;
void PutLoaderTable(Bytes& disk, uint16_t loaders) {
    Put(disk, loaderTable, 0xacecafe0, 4);
    Put(disk, loaderTable + 4, 4, 4);
    Put(disk, loaderTable + 8, loaders, 2);
}

// The loaders and the OS in the BinFS partition the SPL reads.
Bytes RomDisk(const Bytes& palmLoader, const Bytes& htcLoader, const Bytes& os) {
    Bytes disk((partition + 9) * sectorBytes);
    PutLoaderTable(disk, 2);
    const Bytes* archives[] = {&palmLoader, &htcLoader, &os};
    for (size_t i = 0; i < std::size(archives); ++i) {
        const size_t start = disk.size();
        const auto& bytes = *archives[i];
        Put(disk, loaderTable + 16 + 16 * i, i ? 0xa0000000 : 0xa1740000, 4);
        Put(disk, loaderTable + 20 + 16 * i, start / sectorBytes - partition, 4);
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

// The Centro's mDOC H3, kept in the second half of the G4 image: its attributes, the ROM
// tokens in the first partition and an empty user partition.
void WriteCentroDisk(Bytes& flash) {
    const size_t first = 256 * blockPages * pageRows, user = first + MdocH3::userSector;
    Bytes disk(sectorBytes), partitionInfo(sectorBytes);
    Copy(disk, 0x56, "Migration1");
    Put(partitionInfo, 0x42, 32, 2);
    Put(partitionInfo, 0x44, 64, 2);
    WriteSector(flash, first + MdocH3::diskAttributes, AsView(disk), {});
    WriteSector(flash, first + MdocH3::partitionAttributes + 1, AsView(partitionInfo), {});
    // The eight sectors of the token store are at the start of the partition, where the loaders' disk has them, with
    // an empty table after them. Each token is an ID, a length and the data, to the next word, and 0xffffffff ends them.
    Bytes tokens((partition + 9) * sectorBytes, 0xff);
    std::fill_n(tokens.begin(), sectorBytes, 0);
    PartitionTable(tokens, 0x21, MdocH3::firstPartitionSectors - partition);
    const std::array<uint8_t, 8> challenge{'F', 'r', 'o', 'n', 'd', 'P', 'a', 'k'};
    const auto answer = BatteryAnswer(challenge);
    size_t token = partition * sectorBytes;
    const auto addToken = [&](uint32_t id, const auto& data) {
        Put(tokens, token, id, 4);
        Put(tokens, token + 4, data.size(), 4);
        std::copy(data.begin(), data.end(), tokens.begin() + token + 8);
        token += 8 + (data.size() + 3) / 4 * 4;
    };
    PutLoaderTable(tokens, 0);
    addToken(0x42636861, challenge);  // 'Bcha'
    addToken(0x42727370, answer);     // 'Brsp'
    for (size_t i = 0; i * sectorBytes < tokens.size(); ++i)
        WriteSector(flash, first + MdocH3::firstSector + i, AsView(tokens).substr(i * sectorBytes, sectorBytes), {});
    auto volume = UserDisk(first - MdocH3::userSector);
    volume.resize(0x140 * sectorBytes);  // both FATs and the root directory
    for (size_t i = 0; i * sectorBytes < volume.size(); ++i)
        WriteSector(flash, user + i, AsView(volume).substr(i * sectorBytes, sectorBytes), {});
}

// A database of a ROM split into files.
struct Database {
    std::string file;
    Bytes contents;
};
// The name, type and creator.
using Key = std::tuple<std::string, std::string, std::string>;

Key KeyOf(View contents) {
    const auto name = Slice(contents, 0, 32);
    return {std::string(name.substr(0, name.find('\0'))), std::string(Slice(contents, 60, 4)),
            std::string(Slice(contents, 64, 4))};
}

std::map<std::string, Bytes> Unzip(View archive, size_t maxBytes) {
    std::map<std::string, Bytes> files;
    size_t total = 0;
    ZipfileWalker zip(archive.size(), const_cast<char*>(archive.data()));
    Require(zip.GetState() != ZipfileWalker::stateError);
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        std::string name = zip.GetCurrentEntryName();
        name.erase(0, name.find_last_of('/') + 1);
        const size_t size = zip.GetCurrentEntrySize();
        if (name.empty() || !size) continue;
        total += size;
        Require(total <= maxBytes && files.size() < 2048);
        const auto* contents = zip.GetCurrentEntryContent();
        Require(contents != nullptr);
        files[name].assign(contents, contents + size);
    }
    return files;
}

// A deflated ZIP, without the time so the same files always make the same archive.
Bytes Zip(const std::vector<std::pair<std::string, View>>& files) {
    zip_t* zip = zip_stream_open(nullptr, 0, 6, 'w');
    Require(zip != nullptr);
    bool ok = true;
    for (const auto& [name, contents] : files)
        ok = ok && zip_entry_open(zip, name.c_str()) == 0 && zip_entry_write(zip, contents.data(), contents.size()) == 0 &&
             zip_entry_close(zip) == 0;
    void* made = nullptr;
    const auto size = ok ? zip_stream_copy(zip, &made, nullptr) : 0;
    Bytes archive;
    if (made && size > 22) archive.assign(static_cast<uint8_t*>(made), static_cast<uint8_t*>(made) + size);
    std::free(made);
    zip_close(zip);
    Require(!archive.empty());
    const auto little = [&](size_t at, size_t width) {
        uint32_t value = 0;
        for (const char byte : Slice(AsView(archive), at, width)) value = value >> 8 | uint32_t(uint8_t(byte)) << 24;
        return value >> (32 - 8 * width);
    };
    const size_t end = archive.size() - 22;
    Require(little(end, 4) == 0x06054b50 && little(end + 10, 2) == files.size());
    size_t entry = little(end + 16, 4);
    for (size_t i = 0; i < files.size(); ++i) {
        Require(little(entry, 4) == 0x02014b50);
        Put(archive, entry + 12, 0, 4);
        const size_t local = little(entry + 42, 4);
        Require(little(local, 4) == 0x04034b50);
        Put(archive, local + 10, 0, 4);
        entry += 46 + little(entry + 28, 2) + little(entry + 30, 2) + little(entry + 32, 2);
    }
    return archive;
}

// The databases of a Centro ROM by key. Empty when the file isn't one.
std::map<Key, Database> CentroDatabases(const uint8_t* bytes, size_t size) {
    std::map<Key, Database> found;
    if (!bytes || size < 1u << 20 || size > 64u << 20 || std::memcmp(bytes, "PK\3\4", 4) != 0) return found;
    for (auto& [name, contents] : Unzip({reinterpret_cast<const char*>(bytes), size}, 64u << 20)) {
        if (contents.size() < 78) continue;
        auto key = KeyOf(AsView(contents));
        found[std::move(key)] = {name, std::move(contents)};
    }
    // Its DAL looks for the board's tag.
    const auto dal = found.find({"DAL", "rsrc", "pdal"});
    if (dal == found.end() || AsView(dal->second.contents).find("DNAG") == View::npos) found.clear();
    return found;
}

// A Centro ROM in the layout of the 680's own ROM archive: a boot.conf that names the databases in load order, and
// the databases. treo is the 680's archive, for its order and settings. The loader takes the language from the file
// name.
Bytes CentroArchive(const std::map<Key, Database>& centro, const Bytes& treo) {
    const auto theirs = Unzip(AsView(treo), 128u << 20);
    const auto file = theirs.find("boot.conf");
    Require(file != theirs.end());
    const std::string conf(AsView(file->second));
    std::string head = conf.substr(0, conf.find("romDB="));

    std::vector<std::pair<std::string, View>> files{{"boot.conf", {}}};
    std::map<Key, std::string> names;
    const auto add = [&](const Key& key, const Database& database) {
        const auto& title = std::get<0>(key);
        std::string name = std::to_string(files.size() - 1);
        name = "c" + std::string(3 - std::min<size_t>(3, name.size()), '0') + name;
        const auto lower = [](char c) { return c >= 'a' && c <= 'z'; };
        const auto upper = [](char c) { return c >= 'A' && c <= 'Z'; };
        if (const size_t n = title.size(); n >= 5 && title[n - 5] == '_' && lower(title[n - 4]) && lower(title[n - 3]) &&
                                           upper(title[n - 2]) && upper(title[n - 1]))
            name += title.substr(n - 5);
        const auto& from = database.file;
        name += from.size() > 4 && from.compare(from.size() - 4, 4, ".pdb") == 0 ? ".pdb" : ".prc";
        names[key] = name;
        files.emplace_back(name, AsView(database.contents));
        return name;
    };
    const auto matching = [&](const std::string& name) {
        const auto their = theirs.find(name);
        return their == theirs.end() || their->second.size() < 78 ? centro.end() : centro.find(KeyOf(AsView(their->second)));
    };
    // The first three have settings of their own. One the Centro doesn't have is left out.
    for (const char* setting : {"romHalDB", "romBootDB", "romSplashDB"}) {
        const std::string start = std::string(setting) + "=\"";
        const size_t at = head.find(start), end = at == std::string::npos ? at : head.find('"', at + start.size());
        Require(end != std::string::npos);
        const auto ours = matching(head.substr(at + start.size(), end - at - start.size()));
        head.replace(at, end + 1 - at, ours == centro.end() ? "" : start + add(ours->first, ours->second) + '"');
    }
    std::string list;
    for (size_t at = conf.find("romDB="); at != std::string::npos; at = conf.find("\nromDB=", at)) {
        if (conf[at] == '\n') ++at;
        const size_t start = at + 6, end = std::min(conf.find_first_of("\r\n", start), conf.size());
        const auto ours = matching(conf.substr(start, end - start));
        if (ours != centro.end() && !names.count(ours->first)) list += "romDB=" + add(ours->first, ours->second) + '\n';
        at = start;
    }
    for (const auto& [key, database] : centro)
        if (!names.count(key)) list += "romDB=" + add(key, database) + '\n';
    const auto ours = head + list + "\n[extra]\n\n[skip]\n\n[skipBT]\n\n[skipIR]\n\n[skipFakeIR]\n\n[additional]\n";
    files.front().second = ours;
    return Zip(files);
}

// Builds either machine's boot block and flash. centro is empty for the 680.
std::string Build(const uint8_t* bytes, size_t size, const std::map<Key, Database>& centro, Bytes& ipl, Bytes& flash,
                  bool& stock, bool& notOne) {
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
        const auto rom = frondSync::Sha256Hex(os.data(), os.size());
        auto loader = spl;
        if (!centro.empty()) {
            os = CentroArchive(centro, os);
            Copy(ipl, boardTagAt, centroTag);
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
        if (centro.empty()) WriteVolume(flash, userVolume, UserDisk(userVolume.Sectors()));
        else WriteCentroDisk(flash);

        stock = (centro.empty() ? IsIpl : IsCentroIpl)(ipl.data(), ipl.size()) && std::find(std::begin(knownRoms), std::end(knownRoms), rom) != std::end(knownRoms);
        return {};
    } catch (const InvalidUpdater&) {
        return "could not read the updater, choose Palm's Treo 680 updater ZIP or EXE";
    }
}

}  // namespace

bool IsVerizonCentro(const std::function<bool(size_t, uint8_t*)>& readRow) {
    // The third BinFS entry points to the ROM archive. CentroArchive puts the DAL after boot.conf.
    std::array<uint8_t, rowBytes> row{};
    const auto sector = [&](size_t index) {
        const auto perUnit = romVolume.SectorsPerUnit();
        return index < romVolume.Sectors() && readRow(romVolume.Row(index / perUnit, index % perUnit), row.data());
    };
    const auto little = [](const uint8_t* p) {
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    };
    if (!sector(loaderTable / sectorBytes) || little(row.data()) != 0xacecafe0) return false;
    const size_t offset = little(row.data() + 52);
    if (offset >= romVolume.Sectors() - partition - 1) return false;
    const size_t archive = partition + offset + 1;
    if (!sector(archive) || little(row.data()) != 0x04034b50 ||
        little(row.data() + 26) != 9 || std::memcmp(row.data() + 30, "boot.conf", 9)) return false;
    const size_t compressed = little(row.data() + 18);
    if (compressed > (romVolume.Sectors() - archive) * sectorBytes - 39) return false;
    const size_t dal = compressed + 39;
    const size_t first = archive + dal / sectorBytes, within = dal % sectorBytes;
    if (!sector(first)) return false;
    std::array<uint8_t, 26> header{};
    const auto n = std::min(header.size(), sectorBytes - within);
    std::copy_n(row.data() + within, n, header.data());
    if (n < header.size()) {
        if (!sector(first + 1)) return false;
        std::copy_n(row.data(), header.size() - n, header.data() + n);
    }
    // The Verizon DAL's ZIP CRC and uncompressed length identify it even in older saves.
    return little(header.data()) == 0x04034b50 && little(header.data() + 14) == 0xaa2f00fe &&
           little(header.data() + 22) == 989555;
}

bool IsIpl(const uint8_t* bytes, size_t size) {
    return bytes && size == iplBytes && frondSync::Sha256Hex(bytes, size) == cvtIpl;
}

bool IsCentroIpl(const uint8_t* bytes, size_t size) {
    if (!bytes || size != iplBytes || std::memcmp(bytes + boardTagAt, centroTag.data(), centroTag.size()) != 0) return false;
    Bytes copy(bytes, bytes + size);
    Copy(copy, boardTagAt, treoTag);
    return IsIpl(copy.data(), size);
}

bool IsFlash(const uint8_t* bytes, size_t size) {
    return bytes && size == flashBytes &&
           std::memcmp(bytes + headerBlock * blockPages * pageRows * rowBytes, "CNAND", 6) == 0 &&
           std::memcmp(bytes + splBlock * blockPages * pageRows * rowBytes + spareAt, "BIPO", 4) == 0;
}

std::string MakeFlash(const uint8_t* bytes, size_t size, Bytes& ipl, Bytes& flash, bool& stock, bool& notOne) {
    return Build(bytes, size, {}, ipl, flash, stock, notOne);
}

std::string MakeCentroFlash(const uint8_t* rom, size_t romSize, const uint8_t* updater, size_t updaterSize, Bytes& ipl,
                            Bytes& flash, bool& stock) {
    stock = false;
    std::map<Key, Database> databases;
    try {
        databases = CentroDatabases(rom, romSize);
    } catch (const InvalidUpdater&) {
    }
    if (databases.empty()) return "could not read the ROM, choose the ZIP of a Centro ROM split into PRC and PDB files";
    if (!updater) return "also needs Palm's Treo 680 updater ZIP or EXE, for its loaders";
    bool notOne = false;
    if (!Build(updater, updaterSize, databases, ipl, flash, stock, notOne).empty())
        return "could not read the Treo 680 updater, choose Palm's ZIP or EXE";
    const auto& dal = databases.at({"DAL", "rsrc", "pdal"}).contents;
    stock = stock && std::find(std::begin(knownCentroDals), std::end(knownCentroDals),
                               frondSync::Sha256Hex(dal.data(), dal.size())) != std::end(knownCentroDals);
    return {};
}

}  // namespace treo680Firmware
