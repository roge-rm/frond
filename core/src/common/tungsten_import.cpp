#include "tungsten_import.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string_view>
#include <tuple>
#include <vector>

#include "ZipfileWalker.h"
#include "plp/PlpLink.h"
#include "storage/Io.h"
#include "sync/Sha256.h"

#include <fcntl.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace tungstenFirmware {
namespace {

using Bytes = std::vector<uint8_t>;
using View = std::string_view;
namespace fs = std::filesystem;

constexpr size_t flashSize = 8u << 20;
constexpr size_t bigCard = 0x20000;
constexpr uint32_t romBase = 0x40000000;
constexpr uint32_t company = 0x50616c6d;  // Palm
constexpr uint32_t boot = 0x626f6f74, amdd = 0x616d6464, amdi = 0x616d6469, absb = 0x61627362;

struct Release {
    size_t zipSize;
    View zipHash;
    View dalHash;
    uint32_t hal;
    uint32_t version;
    View versionName;
    size_t databases;
};

constexpr Release releases[] = {
    {1948034, "926a352ad3cbed043e5cb4d9f9a6b1793dc0aeeae9414f52d3aed4210b3a5659",
     "e61117eb8230e2f155a9cee14ea0b24e29c3cadede3dd37ff25b0334a63666eb",
     0x61466731, 0x05003000, "5.0", 157},
    {3256829, "ba24c91f0b72c6f867feb4b94ef790f7a4645f0ac41031631046c77b13b7732c",
     "ba0f8ceb13d4be275b8cec395f827b8664903bc85dacbf4bebd008a58dd69493",
     0x61466732, 0x05213000, "5.2.1", 206},
};
constexpr size_t earlyZipSize = 1544312;
constexpr View earlyZip = "1d777ab3c4c2fac3f6901f83ccb63a5595c80341974973fe30c5c59334abeea2";

void Require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

View AsView(const Bytes& bytes) {
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

uint32_t Big(View input, size_t offset, size_t width) {
    Require(offset <= input.size() && width <= input.size() - offset, "Truncated Palm database.");
    uint32_t value = 0;
    for (const char byte : input.substr(offset, width)) value = (value << 8) | uint8_t(byte);
    return value;
}

void Put(Bytes& output, size_t at, uint32_t value, size_t width = 4) {
    for (size_t i = 0; i < width; ++i) {
        output[at + i] = uint8_t(value);
        value >>= 8;
    }
}

struct Entry {
    uint32_t typeOrAttributes;
    uint16_t id;
    View data;
};

struct Database {
    explicit Database(View file) : header(file.substr(0, 78)) {
        Require(file.size() >= 78 && file[0] &&
                    file.substr(0, 32).find('\0') != View::npos && Big(file, 72, 4) == 0,
                "Invalid Palm database header.");
        const size_t count = Big(file, 76, 2);
        resource = (Big(file, 32, 2) & 1) != 0;
        const size_t entrySize = resource ? 10 : 8;
        const size_t position = 78 + count * entrySize;
        Require(position <= file.size(), "Truncated Palm database list.");

        const auto take = [&](size_t offset, size_t end) {
            Require(offset >= position && offset <= end && end <= file.size(),
                    "Invalid Palm database block offset.");
            return file.substr(offset, end - offset);
        };
        const auto entryOffset = [&](size_t i) -> size_t {
            if (i == count) return file.size();
            return Big(file, 78 + i * entrySize + (resource ? 6 : 0), 4);
        };
        const size_t app = Big(file, 52, 4);
        const size_t sort = Big(file, 56, 4);
        const size_t first = app ? app : sort ? sort : entryOffset(0);
        Require(first == position || (first == position + 2 && Big(file, position, 2) == 0),
                "Invalid Palm database list padding.");
        if (app) appInfo = take(app, sort ? sort : entryOffset(0));
        if (sort) sortInfo = take(sort, entryOffset(0));

        entries.reserve(count);
        for (size_t i = 0; i < count; ++i) {
            const size_t at = 78 + i * entrySize;
            const size_t offset = entryOffset(i);
            const uint32_t typeOrAttributes = Big(file, at + (resource ? 0 : 4), 4);
            const uint16_t id = resource ? Big(file, at + 4, 2) : 0;
            entries.push_back({typeOrAttributes, id, take(offset, entryOffset(i + 1))});
        }
    }

    View Name() const { return header.substr(0, header.find('\0')); }

    View Resource(uint32_t type, uint16_t id) const {
        if (!resource) return {};
        for (const auto& entry : entries)
            if (entry.typeOrAttributes == type && entry.id == id) return entry.data;
        return {};
    }

    View header;
    bool resource;
    View appInfo, sortInfo;
    std::vector<Entry> entries;
};

using Databases = std::map<View, Database>;

struct Card {
    Card(Bytes& image, size_t base, size_t limit, size_t count)
        : image(image), base(base), limit(limit) {
        std::fill_n(image.begin() + base, 0x228, 0);
        // The heap list follows the card and store headers and the terminated RAM block list.
        Put(image, base + 0x204, 0xffffffff);
        Put(image, base + 0x208, 1);
        Put(image, base + 0x20c, Address(base + 0x214));
        Put(image, base + 0x214, 0x2001, 2);  // Read-only v4 heap
        Put(image, base + 0x216, 0xffff, 2);
        Put(image, base + 0x222, 0xffff, 2);
        cursor = base + 0x228;
        directory = Allocate(8 + 4 * count, 1);
        Put(image, directory + 4, count, 2);
    }

    uint32_t Address(size_t offset) const { return romBase + offset; }

    size_t Allocate(size_t size, unsigned owner) {
        const size_t at = cursor + 8;
        const size_t used = size + 8;
        const size_t padding = (32 - ((at + used) % 32)) % 32;
        // The stock ROM aligns payloads to 32 bytes. A chunk can encode up to 15 pad bytes.
        const size_t freeSpace = padding > 15 ? padding & ~size_t(3) : 0;
        const size_t adjustment = padding - freeSpace;
        const size_t chunkSize = used + adjustment;
        Require(cursor + chunkSize + freeSpace <= limit - 4, "The ROM store does not fit in flash.");
        std::fill_n(image.begin() + cursor, chunkSize + freeSpace, 0);
        Put(image, cursor, chunkSize | (adjustment << 24));
        Put(image, cursor + 4, 0xf0000000 | (owner << 24));
        cursor += chunkSize;
        if (freeSpace) {
            Put(image, cursor, 0x80000000 | freeSpace);
            if (lastFree) Put(image, lastFree + 4, (cursor - lastFree) / 2);
            else Put(image, base + 0x21c, (cursor - (base + 0x214)) / 2);
            lastFree = cursor;
            cursor += freeSpace;
        }
        return at;
    }

    uint32_t AddBlock(View data) {
        const size_t at = Allocate(data.size(), 2);
        std::copy(data.begin(), data.end(), image.begin() + at);
        return Address(at);
    }

    void AddDatabase(const Database& db, bool small) {
        const size_t stride = db.resource ? 12 : 8;
        const size_t at = Allocate(80 + stride * db.entries.size(), 1);
        std::copy_n(db.header.begin(), 32, image.begin() + at);
        if (small) {
            std::fill_n(image.begin() + at, 32, 0);
            std::memcpy(image.data() + at, "SmallDAL", 8);
        }
        Put(image, at + 32, Big(db.header, 32, 2), 2);
        Put(image, at + 34, Big(db.header, 34, 2), 2);
        for (const size_t field : {36, 40, 44, 48, 60, 64, 68})
            Put(image, at + field, Big(db.header, field, 4));
        if (small) {
            Put(image, at + 60, 0x73726f6d);  // srom
            Put(image, at + 64, 0x70737973);  // psys
        }
        headers.emplace_back(small ? 0x73726f6d : Big(db.header, 60, 4),
                             small ? 0x70737973 : Big(db.header, 64, 4),
                             Big(db.header, 34, 2), Address(at));
        if (!db.appInfo.empty()) Put(image, at + 52, AddBlock(db.appInfo));
        if (!db.sortInfo.empty()) Put(image, at + 56, AddBlock(db.sortInfo));
        Put(image, at + 76, db.entries.size(), 2);
        Put(image, at + 78, 0xd2ce, 2);

        size_t field = at + 80;
        for (const Entry& entry : db.entries) {
            const auto ptr = AddBlock(entry.data);
            if (db.resource) {
                Put(image, field, entry.typeOrAttributes);
                Put(image, field + 4, entry.id, 2);
                Put(image, field + 8, ptr);
                AddStoreLink(db.Name(), entry, ptr);
            } else {
                Put(image, field, ptr);
                for (size_t i = 0; i < 4; ++i)
                    image[field + 4 + i] = uint8_t(entry.typeOrAttributes >> (24 - i * 8));
            }
            field += stride;
        }
    }

    void AddStoreLink(View name, const Entry& entry, uint32_t ptr) {
        if (name == "DAL" && entry.id == 19000) {
            if (entry.typeOrAttributes == boot) reset = ptr;
            if (entry.typeOrAttributes == amdd) Put(image, base + 0x78, ptr - Address(base));
            if (entry.typeOrAttributes == amdi) Put(image, base + 0xac, ptr - Address(base));
        }
        if (name == "Boot" && entry.typeOrAttributes == boot) {
            if (entry.id == 10001) Put(image, base + 0x134, ptr);
            if (entry.id == 10002) Put(image, base + 0x138, ptr);
            if (entry.id == 10003) Put(image, base + 0x1f8, ptr);
        }
        if ((name == "Palm OS Data" || name == "Palm OS Data_enUS") && entry.typeOrAttributes == absb) {
            if (entry.id == 19000) Put(image, base + 0x158, ptr);
            if (entry.id == 19001) Put(image, base + 0x15c, ptr);
            if (entry.id == 19002) Put(image, base + 0x16c, ptr);
        }
    }

    void Finish(const Release& release, uint32_t date) {
        Require(reset, "The ROM is missing its DAL boot resource.");
        // Data Manager looks up ROM databases by binary search.
        std::sort(headers.begin(), headers.end());
        for (size_t i = 0; i < headers.size(); ++i)
            Put(image, directory + 8 + 4 * i, std::get<3>(headers[i]));
        // A reset branches past the card headers to the unmodified ARM boot resource.
        Put(image, base, 0xea000000 | ((reset - Address(base) - 8) / 4));
        Put(image, base + 0x08, 0xfeedbeef);
        Put(image, base + 0x0c, 6, 2);
        Put(image, base + 0x0e, 0x2080, 2);
        std::memcpy(image.data() + base + 0x10, "PalmCard", 8);
        std::memcpy(image.data() + base + 0x30, "PalmSource, Inc.", 16);
        Put(image, base + 0x50, 0x00010001);
        Put(image, base + 0x54, date);
        Put(image, base + 0x58, Address(base + 0x200));
        Put(image, base + 0x68, Address(bigCard));
        Put(image, base + 0x6c, limit - base);
        Put(image, base + 0x80, company);
        Put(image, base + 0x84, release.hal);
        Put(image, base + 0x88, release.version);
        std::copy(release.versionName.begin(), release.versionName.end(), image.begin() + base + 0x8c);

        Put(image, base + 0x100, 0xfeedface);
        Put(image, base + 0x104, 2, 2);
        std::memcpy(image.data() + base + 0x108, "ROM Store", 9);
        Put(image, base + 0x130, Address(base + 0x208));
        Put(image, base + 0x13c, Address(directory));
        Put(image, base + 0x160, 0x00170000);
        Put(image, cursor, 0);
        Put(image, base + 0x218, cursor + 4 - (base + 0x214));

        const auto* data = image.data() + base;
        const uint16_t crc = frondPlp::Crc16(data, 0x7c);
        Put(image, base + 0x7c, frondPlp::Crc16(data + 0x7e, limit - base - 0x7e, crc), 2);
    }

    Bytes& image;
    size_t base, limit, cursor, directory;
    std::vector<std::tuple<uint32_t, uint32_t, uint16_t, uint32_t>> headers;
    size_t lastFree = 0;
    uint32_t reset = 0;
};

Bytes ReadArchive(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    Require(bool(stream), "Could not open the Tungsten split ROM ZIP.");
    const auto size = stream.tellg();
    Require(size > 0 && size <= std::streamoff(flashSize), "Invalid Tungsten split ROM ZIP size.");
    Bytes bytes(static_cast<size_t>(size));
    stream.seekg(0);
    Require(bool(stream.read(reinterpret_cast<char*>(bytes.data()), size)), "Could not read the split ROM ZIP.");
    return bytes;
}

Bytes BuildRom(Bytes& archive, bool allowUnsupported) {
    const auto hash = frondSync::Sha256Hex(archive.data(), archive.size());
    Require(hash != earlyZip, "The early Tungsten T ROM is unsupported.");
    const auto stock = std::find_if(std::begin(releases), std::end(releases),
                                    [&](const Release& release) { return release.zipHash == hash; });
    Require(stock != std::end(releases) || allowUnsupported, "Choose a stock Tungsten T or T2 split ROM ZIP.");

    ZipfileWalker zip(archive.size(), archive.data());
    Require(zip.GetState() == ZipfileWalker::stateOpen && zip.GetTotalEntries() <= 512,
            "Invalid Tungsten split ROM ZIP.");
    // Keep the member data alive while the database entries refer to it.
    std::vector<Bytes> members;
    Databases databases;
    size_t total = 0;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        const View name(zip.GetCurrentEntryName());
        Require(name.size() >= 4 && (name.substr(name.size() - 4) == ".prc" ||
                                    name.substr(name.size() - 4) == ".pdb"), "Unexpected file in split ROM ZIP.");
        const size_t size = zip.GetCurrentEntrySize();
        Require(size >= 78 && size <= flashSize - total, "Invalid split ROM database size.");
        const uint8_t* data = zip.GetCurrentEntryContent();
        Require(data, "Could not unpack a split ROM database.");
        total += size;
        members.emplace_back(data, data + size);
        Database db(AsView(members.back()));
        const View dbName = db.Name();
        Require(databases.emplace(dbName, std::move(db)).second, "Duplicate database in split ROM ZIP.");
    }

    const auto dal = databases.find("DAL");
    const auto bootDb = databases.find("Boot");
    Require(dal != databases.end() && bootDb != databases.end(), "The split ROM is missing DAL or Boot.");
    const Database& dalDb = dal->second;
    const View dalBoot = dalDb.Resource(boot, 19000);
    Require(!dalBoot.empty() && !dalDb.Resource(amdd, 19000).empty() && !dalDb.Resource(amdi, 19000).empty() &&
                !bootDb->second.Resource(boot, 10001).empty() && !bootDb->second.Resource(boot, 10002).empty() &&
                !bootDb->second.Resource(boot, 10003).empty(),
            "The split ROM is missing its boot resources.");
    const auto dalHash = frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(dalBoot.data()), dalBoot.size());
    const auto release = std::find_if(std::begin(releases), std::end(releases),
                                      [&](const Release& item) { return item.dalHash == dalHash; });
    Require(release != std::end(releases) && (stock == std::end(releases) || stock == release),
            "Unsupported Tungsten DAL boot resource.");
    Require(stock == std::end(releases) || databases.size() == release->databases,
            "Incomplete stock Tungsten split ROM ZIP.");

    const uint32_t date = Big(dalDb.header, 36, 4);
    Bytes image(flashSize, 0xff);
    Card small(image, 0, bigCard, 1);
    small.AddDatabase(dalDb, true);
    small.Finish(*release, date);
    Card big(image, bigCard, image.size(), databases.size());
    big.AddDatabase(bootDb->second, false);
    for (const auto& [name, db] : databases)
        if (name != "Boot") big.AddDatabase(db, false);
    big.Finish(*release, date);
    return image;
}

bool WriteNew(const fs::path& output, const Bytes& image) {
    const auto folder = frondStorage::folderOf(output);
    fs::path temporary;
    if (!frondStorage::createTemp(folder, ".tungsten-rom-", temporary)) return false;
    bool complete;
    {
        frondStorage::Fd file(::open(temporary.c_str(), O_WRONLY | O_CLOEXEC));
        complete = file.fd >= 0 && frondStorage::writeAllAt(file.fd, image.data(), image.size(), 0) &&
                   fsync(file.fd) == 0;
    }
    std::error_code error;
    if (complete) fs::create_hard_link(temporary, output, error);
#if defined(__linux__) && defined(SYS_renameat2)
    // Android apps may not make hard links: a refused link falls back to a rename that won't replace a file.
    if (complete && (error == std::errc::operation_not_permitted || error == std::errc::permission_denied))
        error = syscall(SYS_renameat2, AT_FDCWD, temporary.c_str(), AT_FDCWD, output.c_str(), 1u /* RENAME_NOREPLACE */) == 0
                    ? std::error_code() : std::error_code(errno, std::generic_category());
#endif
    frondStorage::removePath(temporary);
    if (complete && !error) frondStorage::syncDir(folder);
    return complete && !error;
}

}  // namespace

SplitRom IdentifySplitRom(const std::string& inputPath) {
    try {
        const auto input = fs::u8path(inputPath);
        std::error_code ec;
        const auto size = fs::file_size(input, ec);
        if (ec || (size != releases[0].zipSize && size != releases[1].zipSize && size != earlyZipSize))
            return SplitRom::unknown;
        const auto bytes = ReadArchive(input);
        const auto hash = frondSync::Sha256Hex(bytes.data(), bytes.size());
        if (hash == releases[0].zipHash) return SplitRom::tungstenT;
        if (hash == releases[1].zipHash) return SplitRom::tungstenT2;
        if (hash == earlyZip) return SplitRom::earlyT;
    } catch (const std::exception&) {
    }
    return SplitRom::unknown;
}

std::string ImportSplitRom(const std::string& inputPath, const std::string& outputPath, bool allowUnsupported) {
    try {
        auto archive = ReadArchive(fs::u8path(inputPath));
        const auto image = BuildRom(archive, allowUnsupported);
        if (!WriteNew(fs::u8path(outputPath), image)) return "Could not create the Tungsten NOR image.";
        return {};
    } catch (const std::exception& error) {
        return error.what();
    }
}

}  // namespace tungstenFirmware
