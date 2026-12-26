#include "palm_updater.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>

#define ZLIB_CONST
#include <zlib.h>

#include "ZipfileWalker.h"

namespace palmUpdater {
namespace {
constexpr size_t maxDatabase = 4u << 20;
constexpr size_t window = 32768;
}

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

namespace {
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
}

Bytes ReadUpdater(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Could not open the updater.");
    const auto size = input.tellg();
    Require(size > 0 && size <= std::streamoff(maxUpdater));
    Bytes bytes(static_cast<size_t>(size));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), size))
        throw std::runtime_error("Could not read the updater.");
    return UpdaterExecutable(bytes.data(), bytes.size());
}

Bytes UpdaterExecutable(const uint8_t* data, size_t size) {
    Require(data && size && size <= maxUpdater);
    Bytes bytes(data, data + size);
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

namespace {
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
}

std::vector<Bytes> ReadDatabases(View exe, const std::vector<View>& names, size_t cabinetOffset) {
    const auto cab = ReadCabinet(exe.substr(cabinetOffset ? cabinetOffset : FindCabinet(exe)));
    const auto header = cab.Read(cab.header);
    const auto volume = cab.Read(cab.volume);
    Require(header.substr(0, 4) == "ISc(" && volume.substr(0, 4) == "ISc(");
    const size_t descriptor = Little(header, 12, 4);
    const size_t table = descriptor + Little(header, descriptor + 12, 4);
    const size_t files = table + Little(header, descriptor + 0x2c, 4);
    const size_t count = Little(header, descriptor + 0x28, 4);
    std::vector<Bytes> found(names.size());
    for (size_t i = 0; i < count; ++i) {
        const auto entry = Slice(header, files + i * 0x57, 0x57);
        const auto nameOffset = Little(entry, 0x3a, 4);
        if (!nameOffset) continue;
        const auto match = std::find(names.begin(), names.end(), Name(header, table + nameOffset));
        if (match == names.end()) continue;
        auto& bytes = found[match - names.begin()];
        Require(bytes.empty());
        bytes = ReadDatabase(volume, entry);
    }
    Require(std::none_of(found.begin(), found.end(), [](const Bytes& bytes) { return bytes.empty(); }));
    return found;
}

Bytes JoinParts(const Bytes* parts, size_t count) {
    Require(count && count < 100);
    const auto first = AsView(parts[0]);
    const std::string mark = std::string("HACKSPLIT:") + char('0' + count / 10) + char('0' + count % 10) + ':';
    Require(Slice(first, 0, 13) == mark && Slice(first, 21, 1).front() == 0);
    size_t declared = 0;
    for (const char digit : Slice(first, 13, 8)) {
        Require(digit >= '0' && digit <= '9');
        declared = declared * 10 + digit - '0';
    }
    Require(declared <= maxUpdater && first.size() >= 32);
    Bytes result;
    result.reserve(declared);
    result.assign(parts[0].begin() + 32, parts[0].end());
    for (size_t i = 1; i < count; ++i) result.insert(result.end(), parts[i].begin(), parts[i].end());
    Require(result.size() == declared);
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

namespace {
constexpr size_t splPair = 5, headerPair = 13;
// Later floors keep only the factory bitmap and their media header.
constexpr size_t laterHeaderPair = 5;

size_t SectorRow(size_t pair, size_t sector, bool reliable) {
    return pair * pairRows + (sector & 1) * (pairRows / 2) + (reliable ? sector & ~size_t(1) : sector / 2);
}

void WriteRow(Bytes& image, size_t at, View data, View spare) {
    Copy(image, at * row, data);
    Copy(image, at * row + page, spare);
}

// Reliable mode keeps the same data in both rows of a pair.
void WriteReliable(Bytes& image, size_t first, View data, View spare) {
    WriteRow(image, first, data, spare);
    WriteRow(image, first + 1, data, spare);
}

void WriteVolume(Bytes& image, size_t start, const FlashVolume& volume) {
    const Bytes zero(page);
    const size_t perUnit = UnitSectors(volume.reliable);
    const size_t used = DivRoundUp(volume.disk.size(), page);
    const size_t sectors = volume.mapFree ? volume.units * perUnit : used;
    Require(used <= volume.units * perUnit);
    Bytes spare(8), part(page);
    for (size_t sector = 0; sector < sectors; ++sector) {
        const size_t unit = sector / perUnit, offset = sector % perUnit;
        Put(spare, 0, 0xb800 + offset, 2);
        Put(spare, 2, offset ? 0xc000 + offset - 1 : unit, 2);
        Put(spare, 4, offset ? 0xffffffff : 0xff70ffff, 4);
        View data = AsView(zero);
        if (sector < used) {
            data = AsView(volume.disk).substr(sector * page, page);
            if (data.size() < page) {
                Copy(part, 0, data);
                data = AsView(part);
            }
        }
        const size_t at = SectorRow(PairAfter(start, unit), offset, volume.reliable);
        if (volume.reliable) WriteReliable(image, at, data, AsView(spare));
        else WriteRow(image, at, data, AsView(spare));
    }
}
}

size_t UnitSectors(bool reliable) { return reliable ? pairRows / 2 : pairRows; }

size_t PairsFrom(size_t first, size_t floors) {
    const size_t floor = first / pairsPerFloor;
    return pairsPerFloor - first % pairsPerFloor +
           (floors - floor - 1) * (pairsPerFloor - laterHeaderPair - 1);
}

size_t PairAfter(size_t first, size_t count) {
    for (;;) {
        const size_t left = pairsPerFloor - first % pairsPerFloor;
        if (count < left) return first + count;
        count -= left;
        first += left + laterHeaderPair + 1;
    }
}

Bytes MakeFlash(View spl, const std::vector<FlashVolume>& volumes, size_t floors, size_t transferUnits) {
    Require(spl.size() == 256 * 2 * page && volumes.size() <= 4 && floors >= 1 && floors <= 4);
    Bytes image(floors * rows * row, 0xff);
    for (size_t i = 0; i < 256; ++i) {
        const auto first = spl.substr(2 * page * i, page);
        Require(first == spl.substr(2 * page * i + page, page));
        const size_t index = i % 32;
        WriteReliable(image, (splPair + i / 32) * pairRows + 2 * index, first, index ? View{} : View("BIPO"));
    }

    const std::string erased(page, char(0xff));
    std::vector<Bytes> headers(floors, Bytes(page));
    for (size_t floor = 0; floor < floors; ++floor) {
        auto& header = headers[floor];
        Copy(header, 0, "CNAND");
        Put(header, 0x10, volumes.size(), 4);
        Put(header, 0x20, 100, 4);
        Put(header, 0x24, transferUnits, 4);
        Put(header, 0x28, floor, 4);
        Copy(header, 0x2c, "6100CORE6100");
    }
    size_t start = firstVolume, entry = 0x3c;
    for (const auto& volume : volumes) {
        const size_t physical = volume.units + volume.spareUnits;
        Require(volume.units && physical <= PairsFrom(start, floors));
        const size_t last = PairAfter(start, physical - 1);
        size_t before = 0;
        for (size_t floor = 0; floor < floors; ++floor) {
            const size_t begin = std::max(start, floor ? floor * pairsPerFloor + laterHeaderPair + 1 : 0);
            const size_t end = std::min(last + 1, (floor + 1) * pairsPerFloor);
            const size_t here = end > begin ? end - begin : 0;
            // The driver adds up the counts of all floors. The spare units are spread over them.
            const size_t logical = (before + here) * volume.units / physical - before * volume.units / physical;
            before += here;
            const bool first = floor == start / pairsPerFloor, final = floor == last / pairsPerFloor;
            const uint32_t fields[] = {uint32_t(here), uint32_t(logical), 0, 0, uint32_t(here - logical),
                                       uint32_t(first ? start : 0), uint32_t(final ? last : 0),
                                       uint32_t(first ? start : 0), volume.reliable ? 0x0c200000u : 0x0c000000u, 0xff};
            for (size_t i = 0; i < std::size(fields); ++i) Put(headers[floor], entry + 4 * i, fields[i], 4);
        }
        WriteVolume(image, start, volume);
        entry += 0x38;
        if (PairsFrom(start, floors) > physical) start = PairAfter(start, physical);
        else start = floors * pairsPerFloor;
    }
    for (size_t floor = 0; floor < floors; ++floor) {
        const size_t base = floor * pairsPerFloor;
        for (const size_t sector : {0, 4})
            WriteReliable(image, SectorRow(base + (floor ? laterHeaderPair : headerPair), sector, true),
                          AsView(headers[floor]), View("\0\0\0\0\0\0\0\0", 8));
        // The factory bitmap declares that every block on this floor is healthy.
        for (const size_t at : {4, 0x44})
            WriteReliable(image, base * pairRows + at, erased, View("\xff\xff\xff\xff\xff\xff\xff\0", 8));
    }
    return image;
}

}
