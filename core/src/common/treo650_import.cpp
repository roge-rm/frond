#include "treo650_import.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

#include <fcntl.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#endif
#define ZLIB_CONST
#include <zlib.h>

#include "treo650_firmware.h"
#include "ZipfileWalker.h"

namespace treo650Firmware {
namespace {

using Bytes = std::vector<uint8_t>;
using View = std::string_view;
namespace fs = std::filesystem;
constexpr size_t maxUpdater = 32u << 20;
constexpr size_t maxDatabase = 4u << 20;
constexpr size_t window = 32768;
constexpr size_t page = 512, row = 528, rows = 131072, pairRows = 128;
constexpr size_t partition = 1, splPair = 5, headerPair = 13, firstVolume = 16;
constexpr size_t sectorsPerPair = 64, sparePairs = 16;
constexpr size_t unitBytes = sectorsPerPair * page;

struct InvalidUpdater {};

void Require(bool condition) {
    if (!condition) throw InvalidUpdater{};
}

View AsView(const Bytes& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

View Slice(View input, size_t offset, size_t size) {
    Require(offset <= input.size() && size <= input.size() - offset);
    return input.substr(offset, size);
}

uint32_t Little(View input, size_t offset, size_t width) {
    auto value = Slice(input, offset, width);
    uint32_t result = 0;
    for (size_t i = width; i != 0; --i) result = (result << 8) | uint8_t(value[i - 1]);
    return result;
}

uint32_t Big(View input, size_t offset, size_t width) {
    uint32_t result = 0;
    for (const char byte : Slice(input, offset, width)) result = (result << 8) | uint8_t(byte);
    return result;
}

uint32_t SmallCabField(View input, size_t offset) {
    Require(Little(input, offset + 4, 4) == 0);
    return Little(input, offset, 4);
}

View Name(View input, size_t offset) {
    Require(offset < input.size());
    const auto end = input.find('\0', offset);
    Require(end != View::npos);
    return input.substr(offset, end - offset);
}

size_t Inflate(View input, uint8_t* output, size_t capacity, View dictionary = {}) {
    z_stream stream{};
    Require(inflateInit2(&stream, -MAX_WBITS) == Z_OK);
    stream.next_in = reinterpret_cast<const Bytef*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output;
    stream.avail_out = static_cast<uInt>(capacity);
    const bool haveDictionary = dictionary.empty() ||
        inflateSetDictionary(&stream, reinterpret_cast<const Bytef*>(dictionary.data()),
                             static_cast<uInt>(dictionary.size())) == Z_OK;
    const bool complete = haveDictionary && inflate(&stream, Z_FINISH) == Z_STREAM_END &&
        stream.avail_in == 0;
    const size_t expanded = stream.total_out;
    inflateEnd(&stream);
    Require(complete);
    return expanded;
}

Bytes ReadUpdater(const fs::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Could not open the updater.");
    const auto size = input.tellg();
    Require(size > 0 && size <= std::streamoff(maxUpdater));
    Bytes bytes(static_cast<size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("Could not read the updater.");
    if (AsView(bytes).substr(0, 2) == "MZ") return bytes;
    Require(AsView(bytes).substr(0, 4) == "PK\x03\x04");
    ZipfileWalker zip(bytes.size(), bytes.data());
    Require(zip.GetTotalEntries() <= 256);
    Bytes exe;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        const View name = zip.GetCurrentEntryName();
        if (name.size() < 4) continue;
        std::string extension(name.substr(name.size() - 4));
        for (char& c : extension) {
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        }
        if (extension != ".exe") continue;
        const auto length = zip.GetCurrentEntrySize();
        Require(exe.empty() && length >= 2 && length <= maxUpdater);
        const auto* contents = zip.GetCurrentEntryContent();
        Require(contents != nullptr);
        exe.assign(contents, contents + length);
    }
    Require(AsView(exe).substr(0, 2) == "MZ");
    return exe;
}

struct Member {
    size_t offset = 0;
    size_t size = 0;
};

struct Cabinet {
    Bytes folder;
    Member header, volume;

    View Read(Member member) const { return Slice(AsView(folder), member.offset, member.size); }
};

Cabinet ReadCabinet(View cab) {
    Require(Slice(cab, 0, 4) == "MSCF" && Little(cab, 8, 4) == cab.size() &&
            Little(cab, 26, 2) == 1 && Little(cab, 30, 2) == 0 &&
            Little(cab, 42, 2) == 1);
    const size_t fileCount = Little(cab, 28, 2);
    const size_t blockCount = Little(cab, 40, 2);
    Require(blockCount <= maxUpdater / window);
    size_t position = Little(cab, 16, 4);
    Cabinet result;
    for (size_t i = 0; i < fileCount; ++i) {
        const Member member{Little(cab, position + 4, 4), Little(cab, position, 4)};
        Require(Little(cab, position + 8, 2) == 0);
        const auto name = Name(cab, position + 16);
        if (name == "\\Disk1\\data1.hdr") result.header = member;
        if (name == "\\Disk1\\data2.cab") result.volume = member;
        position += 17 + name.size();
    }
    Require(result.header.size && result.volume.size);

    position = Little(cab, 36, 4);
    result.folder.reserve(blockCount * window);
    for (size_t i = 0; i < blockCount; ++i) {
        const size_t compressed = Little(cab, position + 4, 2);
        const size_t expanded = Little(cab, position + 6, 2);
        const auto block = Slice(cab, position + 8, compressed);
        Require(expanded && expanded <= window && block.substr(0, 2) == "CK");
        const auto end = result.folder.size();
        result.folder.resize(end + expanded);
        const size_t history = std::min(end, window);
        // MSZIP uses the previous 32 KiB of the folder as its Deflate dictionary.
        const auto dictionary = AsView(result.folder).substr(end - history, history);
        Require(Inflate(block.substr(2), result.folder.data() + end, expanded, dictionary) == expanded);
        position += 8 + compressed;
    }
    return result;
}

struct Pieces {
    Bytes ipl, spl, palmLoader, htcLoader, palmOs;
};

Bytes ReadDatabase(View volume, View descriptor) {
    // These InstallShield 6 records are compressed, unsplit and in data2.cab.
    Require(Little(descriptor, 0, 2) == 4 && Little(descriptor, 0x55, 2) == 2);
    const size_t size = SmallCabField(descriptor, 2);
    Require(size >= 78 && size <= maxDatabase);
    View packed = Slice(volume, SmallCabField(descriptor, 18), SmallCabField(descriptor, 10));
    Bytes database(size);
    size_t written = 0;
    while (!packed.empty()) {
        const size_t length = Little(packed, 0, 2);
        written += Inflate(Slice(packed, 2, length), database.data() + written, size - written);
        packed.remove_prefix(2 + length);
    }
    Require(written == size);
    const auto pdb = AsView(database);
    const size_t count = Big(pdb, 76, 2);
    Require(Slice(pdb, 60, 8) == "datahROM" && count && 78 + 8 * count <= pdb.size());
    Bytes result;
    result.reserve(pdb.size());
    size_t start = Big(pdb, 78, 4);
    Require(start >= 78 + 8 * count);
    for (size_t i = 0; i < count; ++i) {
        const size_t end = i + 1 == count ? pdb.size() : Big(pdb, 78 + 8 * (i + 1), 4);
        Require(end >= start && end - start >= 8);
        const auto record = Slice(pdb, start, end - start);
        Require(record.substr(0, 4) == "DBLK" && Big(record, 4, 4) == record.size() - 8);
        result.insert(result.end(), record.begin() + 8, record.end());
        start = end;
    }
    return result;
}

// Where the cabinet appended to an installer starts: the first "MSCF" whose declared size runs to the end.
size_t FindCabinet(View exe) {
    for (size_t at = exe.find("MSCF"); at != View::npos; at = exe.find("MSCF", at + 1))
        if (exe.size() - at >= 12 && Little(exe, at + 8, 4) == exe.size() - at) return at;
    throw InvalidUpdater{};
}

Pieces Extract(const fs::path& path, bool anyUpdater, bool* stock) {
    const auto exe = ReadUpdater(path);
    const auto hash = frondSync::Sha256Hex(exe.data(), exe.size());
    const auto variant = identifyUpdater(exe.size(), hash);
    if (stock) *stock = variant != Variant::Unknown;
    if (variant == Variant::Unknown && !anyUpdater)
        throw std::runtime_error("Choose the Treo 650 GSM 1.20 LAP or Sprint 1.12 updater.");

    // The two stock installers have a Microsoft cabinet appended to their executable; another one is searched for.
    const size_t cabinetOffset = variant == Variant::Gsm120 ? 168608 : variant == Variant::Sprint112 ? 168609
                                                                                                    : FindCabinet(AsView(exe));
    const auto cab = ReadCabinet(AsView(exe).substr(cabinetOffset));
    const auto header = cab.Read(cab.header);
    const auto volume = cab.Read(cab.volume);
    Require(header.substr(0, 4) == "ISc(" && volume.substr(0, 4) == "ISc(");
    const size_t descriptor = Little(header, 12, 4);
    const size_t table = descriptor + Little(header, descriptor + 12, 4);
    const size_t files = table + Little(header, descriptor + 0x2c, 4);
    const size_t count = Little(header, descriptor + 0x28, 4);
    std::array<Bytes, 8> found;
    const std::array<View, 8> filenames{
        "Treo650-ipl-cvt2.pdb", "Treo650-spl.pdb", "Treo650-palmos-tpl.zip.pdb",
        "Treo650-htc-tpl.zip.pdb", "Treo650-palmos.zip.a.pdb", "Treo650-palmos.zip.b.pdb",
        "Treo650-palmos.zip.c.pdb", "Treo650-palmos.zip.d.pdb"
    };
    for (size_t i = 0; i < count; ++i) {
        const auto entry = Slice(header, files + i * 0x57, 0x57);
        const auto nameOffset = Little(entry, 0x3a, 4);
        if (!nameOffset) continue;
        const auto name = Name(header, table + nameOffset);
        const auto match = std::find(filenames.begin(), filenames.end(), name);
        if (match != filenames.end()) {
            auto& bytes = found[match - filenames.begin()];
            Require(bytes.empty());
            bytes = ReadDatabase(volume, entry);
        }
    }
    Require(std::none_of(found.begin(), found.end(), [](const Bytes& bytes) { return bytes.empty(); }));
    Require(variant == Variant::Unknown ? iplLayout(found[0].size()) : identifyIpl(found[0].data(), found[0].size()) == variant);
    Pieces result{std::move(found[0]), std::move(found[1]), std::move(found[2]), std::move(found[3]), {}};
    const auto first = AsView(found[4]);
    Require(Slice(first, 0, 13) == "HACKSPLIT:04:" && Slice(first, 21, 1).front() == 0);
    size_t declared = 0;
    for (const char digit : Slice(first, 13, 8)) {
        Require(digit >= '0' && digit <= '9');
        declared = declared * 10 + digit - '0';
    }
    Require(declared <= maxUpdater);
    const auto beginning = first.substr(32);
    result.palmOs.reserve(declared);
    result.palmOs.assign(beginning.begin(), beginning.end());
    for (size_t i = 5; i < found.size(); ++i)
        result.palmOs.insert(result.palmOs.end(), found[i].begin(), found[i].end());
    Require(result.palmOs.size() == declared);
    return result;
}

void Put(Bytes& bytes, size_t at, uint32_t value, size_t width) {
    for (size_t i = 0; i < width; ++i) bytes[at + i] = uint8_t(value >> (i * 8));
}

void Copy(Bytes& bytes, size_t at, View payload) {
    std::copy(payload.begin(), payload.end(), bytes.begin() + at);
}

size_t DivRoundUp(size_t value, size_t divisor) { return (value + divisor - 1) / divisor; }

void Partition(Bytes& disk, uint8_t type, size_t sectors) {
    disk[450] = type;
    Put(disk, 454, partition, 4);
    Put(disk, 458, sectors, 4);
    Put(disk, 510, 0xaa55, 2);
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

Bytes NvfsHeader(size_t sectors) {
    const size_t partitionSectors = sectors - partition;
    constexpr size_t clusterSectors = 4;
    const size_t fatSectors = DivRoundUp(partitionSectors / clusterSectors, 256);
    const size_t boot = partition * page;
    Bytes disk(boot + (2 + fatSectors) * page);
    Partition(disk, 0x06, partitionSectors);
    Copy(disk, boot, "\xeb\x3c\x90MSDOS5.0");
    Put(disk, boot + 11, page, 2);
    disk[boot + 13] = clusterSectors;
    Put(disk, boot + 14, 1, 2);
    disk[boot + 16] = 2;
    Put(disk, boot + 17, 512, 2);
    Put(disk, boot + 19, partitionSectors, 2);
    disk[boot + 21] = 0xf8;
    Put(disk, boot + 22, fatSectors, 2);
    Put(disk, boot + 24, 32, 2);
    Put(disk, boot + 26, 64, 2);
    Put(disk, boot + 28, partition, 4);
    disk[boot + 36] = 0x80;
    disk[boot + 38] = 0x29;
    Put(disk, boot + 39, 1, 4);
    Copy(disk, boot + 43, "BUILTIN    FAT16   ");
    Put(disk, boot + 510, 0xaa55, 2);
    for (const auto start : {boot + page, boot + (1 + fatSectors) * page})
        Put(disk, start, 0xfffffff8, 4);
    return disk;
}

size_t ReliableRow(size_t pair, size_t sector) {
    return pair * pairRows + (sector & 1) * (pairRows / 2) + (sector & ~size_t(1));
}

void WriteReliable(Bytes& image, size_t first, View data, View spare = {}) {
    for (const size_t at : {first * row, (first + 1) * row}) {
        Copy(image, at, data);
        Copy(image, at + page, spare);
    }
}

void WriteVolume(Bytes& image, size_t start, size_t units, const Bytes& disk) {
    std::array<char, page> zero{};
    Bytes spare(8);
    for (size_t sector = 0; sector < units * sectorsPerPair; ++sector) {
        const size_t unit = sector / sectorsPerPair, offset = sector % sectorsPerPair;
        Put(spare, 0, 0xb800 + offset, 2);
        Put(spare, 2, offset ? 0xc000 + offset - 1 : unit, 2);
        Put(spare, 4, offset ? 0xffffffff : 0xff70ffff, 4);
        const View data = sector * page < disk.size() ?
            AsView(disk).substr(sector * page, page) : View(zero.data(), zero.size());
        WriteReliable(image, ReliableRow(start + unit, offset), data, AsView(spare));
    }
}

Bytes BuildFlash(const Pieces& pieces) {
    Require(pieces.spl.size() == 256 * 2 * page);
    Bytes image(rows * row, 0xff);
    for (size_t i = 0; i < 256; ++i) {
        const auto first = AsView(pieces.spl).substr(2 * page * i, page);
        Require(first == AsView(pieces.spl).substr(2 * page * i + page, page));
        const size_t index = i % 32;
        WriteReliable(image, (splPair + i / 32) * pairRows + 2 * index, first,
                      index ? View{} : View("BIPO"));
    }
    const auto binfs = BinFs(pieces);
    const size_t binfsUnits = DivRoundUp(binfs.size(), unitBytes);
    const size_t nvfsStart = firstVolume + binfsUnits + sparePairs;
    Require(nvfsStart + sparePairs + 260 <= rows / pairRows);
    const size_t nvfsUnits = rows / pairRows - nvfsStart - sparePairs;
    Bytes header(page);
    Copy(header, 0, "CNAND");
    Put(header, 0x10, 2, 4);
    Put(header, 0x20, 100, 4);
    Put(header, 0x24, 2, 4);
    Copy(header, 0x2c, "6100CORE6100");
    size_t entry = 0x3c;
    for (const auto& volume : {std::make_pair(firstVolume, binfsUnits), std::make_pair(nvfsStart, nvfsUnits)}) {
        const size_t start = volume.first, units = volume.second;
        const uint32_t fields[] = {uint32_t(units + sparePairs), uint32_t(units), 0, 0,
                                   sparePairs, uint32_t(start), uint32_t(start + units + sparePairs - 1),
                                   uint32_t(start), 0x0c200000, 0xff};
        for (size_t i = 0; i < std::size(fields); ++i) Put(header, entry + 4 * i, fields[i], 4);
        entry += 0x38;
    }
    for (const size_t sector : {0, 4})
        WriteReliable(image, ReliableRow(headerPair, sector), AsView(header), View("\0\0\0\0\0\0\0\0", 8));
    // The factory bitmap declares that every block on this floor is healthy.
    const std::string erased(page, char(0xff));
    for (const size_t at : {4, 0x44})
        WriteReliable(image, at, erased, View("\xff\xff\xff\xff\xff\xff\xff\0", 8));

    WriteVolume(image, firstVolume, binfsUnits, binfs);
    WriteVolume(image, nvfsStart, nvfsUnits, NvfsHeader(nvfsUnits * sectorsPerPair));
    return image;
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
