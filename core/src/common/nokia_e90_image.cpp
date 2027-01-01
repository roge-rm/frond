#include "nokia_e90_image.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <utility>

#include "OneNandEcc.h"
#include "sync/Sha256.h"
#include "zip/miniz.h"

namespace nokiaE90Image {
namespace {

struct KnownFile {
    size_t bytes;
    std::string_view hash;
};

// Everything that depends on the firmware version. The flash addresses below are the same in all of them.
struct Release {
    std::string_view version;
    size_t coreBytes;  // Inflated.
    KnownFile core, language, user;
};
constexpr Release releases[] = {
    {"300.34.84", 20230144,
     {58523865, "a66e3820fa1b188fcec98f096147659b37740cf889a00d30e1002d59d05e3cd4"},
     {16652548, "5a41ecf580fdf4e8ec8db1c7a3e469d998b9ac089c3e5ed7a00ed0a714111014"},
     {111503, "a31c0565a426f695a853d563958aeb9f7e3341a1e5d2b607668ce722eac548a4"}},
    {"400.34.93", 20230144,
     {58688023, "08b06a388a712d45d9c80f275a0ff5d7339f0925a1362335b03564460dbe49d6"},
     {16454669, "2126ecfebe3190d85f7d763a4586d4fddec1b7e241cdcbbfe825ba1c6a6daec6"},
     {111503, "ef33532903adb278ba1513e33bc883c50dce97c019ea36791e876cb95b05c127"}},
};

// The record that tells each kind of file, in any version.
constexpr std::string_view corePart = "SOS*CORE", languagePart = "SOS+ROFX", userPart = "SOS-USER";
constexpr std::string_view parts[] = {corePart, languagePart, userPart};

// Named records come once for each kind of phone they're signed for, told apart by the start of a 20 byte ID. The
// OMAP2420 has two kinds and the other processor three. Which one a sold E90 uses isn't known, and only the
// signatures differ.
constexpr std::string_view flashSigner{"\xba\x87\x10\xa7", 4};
constexpr std::string_view loaderSigner{"\xca\xee\xbb\x65", 4};

constexpr size_t sectorBytes = 512, spareBytes = 16, pageSectors = 4, pagesPerBlock = 64, blocks = 2048;
constexpr size_t pageBytes = pageSectors * sectorBytes, rawPageBytes = pageSectors * (sectorBytes + spareBytes);
constexpr size_t blockSectors = pagesPerBlock * pageSectors;
constexpr size_t dataBytes = pageBytes * pagesPerBlock * blocks, rawBytes = rawPageBytes * pagesPerBlock * blocks;

// Where the OS table puts things, in bytes and then in blocks.
constexpr uint32_t coreAddress = 0xa40400, rofsAddress = 0x1e00000;
constexpr uint32_t rofsBlock = 240, rofxBlock = 624, userBlock = 890, userBlocks = 1112;
// The flash driver's own blocks come after the user disk: two of erase logs and four of bad block maps.
constexpr uint32_t eraseLogBlock = userBlock + userBlocks, mapBlock = eraseLogBlock + 2;
constexpr uint32_t userPartition = 8;

uint8_t byteAt(std::string_view data, size_t offset) { return uint8_t(data[offset]); }

uint32_t readBig32(std::string_view data, size_t offset) {
    return uint32_t(byteAt(data, offset)) << 24 | uint32_t(byteAt(data, offset + 1)) << 16 |
           uint32_t(byteAt(data, offset + 2)) << 8 | byteAt(data, offset + 3);
}

bool startsWith(std::string_view data, std::string_view start) { return data.substr(0, start.size()) == start; }

enum class Kind : uint8_t { data = 0x17, named = 0x27, unplaced = 0x28, user = 0x2e };

struct Record {
    Kind kind;
    bool omap;  // For the OMAP2420, and not the phone's other processor.
    std::string_view signer, name;
    uint16_t checksum;
    uint32_t address;
    std::string_view data;
};

// 0xb2, a big-endian header length, the header, then records. A record's own header adds up to 0xff past its first
// byte. Stops with false at a bad record or when visit returns false.
template <class Visit>
bool forRecords(std::string_view file, Visit visit) {
    if (file.size() < 5 || file.size() > maxFlashFileBytes || byteAt(file, 0) != 0xb2) return false;
    uint64_t start = 5 + uint64_t(readBig32(file, 1));
    if (start >= file.size()) return false;
    for (auto rest = file.substr(size_t(start)); !rest.empty();) {
        if (rest.size() < 4 || byteAt(rest, 1) != 1) return false;
        const auto kind = Kind(byteAt(rest, 2));
        const bool named = kind == Kind::named || kind == Kind::unplaced;
        const size_t headerBytes = kind == Kind::data ? 14 : kind == Kind::user ? 25 : kind == Kind::named ? 45 : 67;
        if ((!named && kind != Kind::data && kind != Kind::user) || byteAt(rest, 0) != (named ? 0x5d : 0x54) ||
            byteAt(rest, 3) != headerBytes || rest.size() < headerBytes + 5)
            return false;
        uint8_t sum = 0;
        for (const char value : rest.substr(1, headerBytes + 4)) sum += uint8_t(value);
        if (sum != 0xff) return false;

        const auto header = rest.substr(4, headerBytes);
        const size_t flags = named ? 32 : 0, place = named ? 37 : headerBytes - 8;
        const uint32_t length = readBig32(header, place);
        rest.remove_prefix(headerBytes + 5);
        if (!length || length > rest.size()) return false;
        Record record{kind, header.substr(flags, 3) == std::string_view("\1\1\0", 3), {}, {},
                      uint16_t(byteAt(header, flags + 3) << 8 | byteAt(header, flags + 4)),
                      readBig32(header, place + 4), rest.substr(0, length)};
        if (named) record.signer = header.substr(0, 20);
        if (kind != Kind::data) record.name = header.substr(named ? 20 : 5, 12);
        record.name = record.name.substr(0, record.name.find('\0'));
        if (!visit(record)) return false;
        rest.remove_prefix(length);
    }
    return true;
}

// The checksum is all of the data's big-endian halfwords xored together.
bool intact(const Record& record) {
    uint8_t parity[2]{};
    for (size_t i = 0; i < record.data.size(); ++i) parity[i & 1] ^= byteAt(record.data, i);
    return record.checksum == (parity[0] << 8 | parity[1]);
}

bool matches(std::string_view file, const KnownFile& known) {
    return file.size() == known.bytes &&
           frondSync::Sha256Hex(reinterpret_cast<const uint8_t*>(file.data()), file.size()) == known.hash;
}

enum class Problem { damaged, otherPart, otherVersion };

// Why a file isn't the one wanted.
Problem examine(std::string_view file, std::string_view part) {
    bool found = false;
    const bool whole = forRecords(file, [&](const Record& record) {
        found |= record.omap && record.name == part;
        return intact(record);
    });
    return !whole ? Problem::damaged : found ? Problem::otherVersion : Problem::otherPart;
}

// A file's place among the three, or 3 when it's none of them.
unsigned partOf(std::string_view file) {
    unsigned part = 3;
    const bool whole = forRecords(file, [&](const Record& record) {
        if (record.omap)
            for (unsigned i = 0; i < 3; ++i)
                if (record.name == parts[i]) part = std::min(part, i);
        return true;
    });
    return whole ? part : 3;
}

const Release* findRelease(std::string_view core) {
    const auto* found = std::find_if(std::begin(releases), std::end(releases),
                                     [&](const Release& release) { return matches(core, release.core); });
    return found == std::end(releases) ? nullptr : found;
}

Status coreProblem(std::string_view file) {
    if (file.empty() || byteAt(file, 0) != 0xb2) return Status::unrelated;
    switch (examine(file, corePart)) {
        case Problem::otherVersion: return Status::otherFirmware;
        case Problem::otherPart: return Status::unrelated;
        case Problem::damaged: break;
    }
    return Status::invalidCore;
}

// Inflates the core straight into place from the pieces it's stored in.
class CoreInflater {
public:
    CoreInflater(std::vector<uint8_t>& out, size_t bytes)
        : out(out), state(std::make_unique<tinfl_decompressor>()) {
        out.resize(bytes);
        tinfl_init(state.get());
    }

    bool add(std::string_view data) {
        if (status == TINFL_STATUS_DONE) return true;  // Only padding is left.
        size_t used = data.size(), made = out.size() - done;
        status = tinfl_decompress(state.get(), reinterpret_cast<const mz_uint8*>(data.data()), &used, out.data(),
                                  out.data() + done, &made,
                                  TINFL_FLAG_HAS_MORE_INPUT | TINFL_FLAG_USING_NON_WRAPPING_OUTPUT_BUF);
        done += made;
        return status == TINFL_STATUS_DONE || status == TINFL_STATUS_NEEDS_MORE_INPUT;
    }

    bool finished() const { return status == TINFL_STATUS_DONE && done == out.size(); }

private:
    std::vector<uint8_t>& out;
    std::unique_ptr<tinfl_decompressor> state;
    size_t done = 0;
    tinfl_status status = TINFL_STATUS_NEEDS_MORE_INPUT;
};

using Sector = std::array<uint8_t, sectorBytes>;

Sector filled(uint8_t value) {
    Sector sector;
    sector.fill(value);
    return sector;
}

void put32(Sector& sector, size_t offset, std::initializer_list<uint32_t> values) {
    for (const uint32_t value : values)
        for (unsigned i = 0; i < 4; ++i) sector[offset++] = uint8_t(value >> (8 * i));
}

void putText(Sector& sector, size_t offset, std::string_view text) {
    std::copy(text.begin(), text.end(), sector.begin() + offset);
}

class Flash {
public:
    explicit Flash(std::vector<uint8_t>& raw) : raw(raw) { raw.assign(rawBytes, 0xff); }

    // Copies a flash file's data to its address and leaves the spare bytes erased.
    bool place(uint32_t address, std::string_view data) {
        if (address > dataBytes || data.size() > dataBytes - address) return false;
        for (size_t at = address; !data.empty();) {
            const size_t offset = at % pageBytes, bytes = std::min(data.size(), pageBytes - offset);
            std::memcpy(&raw[at / pageBytes * rawPageBytes + offset], data.data(), bytes);
            data.remove_prefix(bytes);
            at += bytes;
        }
        return true;
    }

    // Writes one sector and returns its 16 spare bytes. A second write can only clear more bits, as in the chip.
    uint8_t* write(uint32_t block, size_t sector, const uint8_t* data) {
        auto* page = &raw[(block * pagesPerBlock + sector / pageSectors) * rawPageBytes];
        auto* dest = page + sector % pageSectors * sectorBytes;
        for (size_t i = 0; i < sectorBytes; ++i) dest[i] &= data[i];
        return page + pageBytes + sector % pageSectors * spareBytes;
    }

    // The same with the chip's parity.
    uint8_t* program(uint32_t block, size_t sector, const uint8_t* data) {
        auto* spare = write(block, sector, data);
        uint8_t ecc[3];
        oneNandEcc(data, ecc);
        for (unsigned i = 0; i < 3; ++i) spare[8 + i] &= ecc[i];
        return spare;
    }

private:
    std::vector<uint8_t>& raw;
};

// Samsung's XSR keeps the partition table and the bad block maps in blocks of its own. They aren't in the flash files,
// so this is what a phone with no bad blocks has. Every sector is there twice.
void writeBlockMaps(Flash& flash) {
    constexpr uint8_t committed = 0xfe;
    for (const uint32_t locked : {1, 0}) {
        const uint32_t block = locked ? mapBlock : mapBlock + 1;
        auto header = filled(0xff), table = header, map = header;
        putText(header, 0, locked ? "LOCKPCHD" : "ULOCKPCH");
        put32(header, 8, {1 | (block + 2) << 16, 0, 0});  // The age and the block to use next.
        put32(map, 0, {0x1fcfe});                         // An empty map, and the age again.
        for (size_t copy = 0; copy < 2; ++copy) flash.write(block, copy, header.data())[5] = committed;
        for (size_t sector = 0; sector < pageSectors; ++sector)
            flash.write(block, pageSectors + sector, map.data())[5] = committed;
        if (!locked) continue;
        // The partitions' numbers, attributes, first blocks and block counts.
        putText(table, 0, "XSRPART5");
        put32(table, 8, {0, 4, 0, 0, 0, rofsBlock, 4, 0, rofsBlock, rofxBlock - rofsBlock, 6, 0, rofxBlock,
                         userBlock - rofxBlock, userPartition, 0, userBlock, userBlocks});
        for (size_t copy = 2; copy < 4; ++copy) flash.write(block, copy, table.data())[5] = committed;
    }

    // An erase log with nothing in it, and its complement.
    auto log = filled(0xff), inverse = log;
    putText(log, 0, std::string_view("ERLSIG\0\1", 8));
    for (size_t i = 0; i < 8; ++i) inverse[i] = uint8_t(~log[i]);
    flash.program(eraseLogBlock, 0, log.data())[5] = 0;
    flash.program(eraseLogBlock, 1, inverse.data())[5] = 0;
}

// The user disk goes through XSR's STL, which keeps sectors in any block and finds them by their spare bytes. This
// is how the phone's own driver leaves a new disk after the seed is written to it: all blocks formatted, the seed in
// order in the sixth from the end, and the five after that erased for the next writes.
bool writeUserDisk(Flash& flash, std::string_view file) {
    constexpr uint32_t magic = 0x32525358;  // XSR2
    constexpr uint32_t inUse = 0xa5a5a5a5, seedBlock = userBlock + userBlocks - 6;
    // What this number counts isn't known. The driver writes it for both versions' seeds.
    constexpr uint32_t seedNumber = 89;

    auto formatted = filled(0);
    put32(formatted, 0, {100 | 1 << 16, 10, 1, magic});
    put32(formatted, 44, {~0u});
    put32(formatted, 60, {1, userPartition, ~userPartition});
    for (uint32_t block = userBlock; block < seedBlock; ++block) {
        auto* spare = flash.write(block, 0, formatted.data());
        for (const size_t at : {2, 3, 4, 6, 14}) spare[at] = 0;
    }

    auto spareBlock = filled(0xff);
    put32(spareBlock, 24, {inUse, ~0u, 1, ~0u, ~0u, ~1u, ~0u, ~0u, ~inUse, ~0u, userPartition, ~userPartition});
    for (uint32_t block = seedBlock; block < eraseLogBlock; ++block) flash.program(block, 0, spareBlock.data());

    // The seed's block was one of those until the driver filled in the rest of its header.
    auto seedHeader = spareBlock;
    put32(seedHeader, 0, {100 | 1 << 16, 10, 1, magic, 0, 0});
    put32(seedHeader, 28, {seedNumber});
    put32(seedHeader, 48, {~magic, ~seedNumber});
    auto* spare = flash.program(seedBlock, 0, seedHeader.data());
    spare[2] = 1;
    spare[3] = spare[4] = spare[14] = 0;

    // A block's first page is its header. The sectors after it have their number, its complement and the block's
    // flags in the spare bytes.
    size_t count = 0;
    const bool whole = forRecords(file, [&](const Record& record) {
        if (record.kind != Kind::user) return true;
        if (record.address != count * sectorBytes || record.data.size() % sectorBytes) return false;
        for (auto data = record.data; !data.empty(); data.remove_prefix(sectorBytes), ++count) {
            if (count >= blockSectors - pageSectors - 1) return false;
            auto* spare = flash.program(seedBlock, pageSectors + count,
                                        reinterpret_cast<const uint8_t*>(data.data()));
            spare[2] = uint8_t(count);
            spare[3] = uint8_t(~count);
            spare[4] = 0x08;
            spare[5] = 0xf0;
        }
        return true;
    });
    // The sector after the last one is marked when the disk is closed.
    const auto empty = filled(0xff);
    flash.write(seedBlock, pageSectors + count, empty.data())[5] = 0;
    return whole && count;
}

bool readCore(std::string_view file, size_t coreBytes, Firmware& result, Flash& flash) {
    CoreInflater inflater(result.core, coreBytes);
    const auto keep = [](std::vector<uint8_t>& out, std::string_view data) { out.assign(data.begin(), data.end()); };
    return forRecords(file, [&](const Record& record) {
               if (!record.omap) {
                   if (!startsWith(record.signer, loaderSigner)) return true;
                   if (record.name == "PAPUBKEYS") keep(result.certificates, record.data);
                   if (record.name == "PASUBTOC") keep(result.protectedApps, record.data);
                   return true;
               }
               if (record.kind == Kind::data && record.address >= coreAddress && record.address < rofsAddress &&
                   !inflater.add(record.data))
                   return false;
               return record.kind == Kind::unplaced ||
                      (record.kind == Kind::named && !startsWith(record.signer, flashSigner)) ||
                      flash.place(record.address, record.data);
           }) &&
           inflater.finished() && !result.certificates.empty() && !result.protectedApps.empty();
}

bool readLanguage(std::string_view file, Flash& flash) {
    return forRecords(file, [&](const Record& record) {
        return (record.kind == Kind::named && !startsWith(record.signer, flashSigner)) ||
               flash.place(record.address, record.data);
    });
}

}  // namespace

bool LooksLikeCore(std::string_view input) { return partOf(input) == 0; }
bool LooksLikePart(std::string_view input) { return partOf(input) < 3; }

std::array<unsigned, 3> Order(std::string_view first, std::string_view second, std::string_view third) {
    const std::string_view files[] = {first, second, third};
    std::array<unsigned, 3> order{3, 3, 3};
    bool placed[3]{};
    for (unsigned i = 0; i < 3; ++i)
        if (const auto part = partOf(files[i]); part < 3 && order[part] == 3) {
            order[part] = i;
            placed[i] = true;
        }
    // What's left takes the free places, its own one first.
    for (unsigned i = 0; i < 3; ++i)
        if (!placed[i] && order[i] == 3) {
            order[i] = i;
            placed[i] = true;
        }
    for (unsigned i = 0; i < 3; ++i)
        if (!placed[i]) *std::find(order.begin(), order.end(), 3u) = i;
    return order;
}

Status DetectCore(std::string_view input) {
    return findRelease(input) ? Status::accepted : coreProblem(input);
}

Status Import(std::string_view first, std::string_view second, std::string_view third, Firmware& firmware) {
    const std::string_view files[] = {first, second, third};
    const auto order = Order(first, second, third);
    auto core = files[order[0]], language = files[order[1]], user = files[order[2]];
    // A file that belongs elsewhere, like a second language pack, leaves its place empty.
    const auto misplaced = [](std::string_view file, unsigned place) {
        const auto part = partOf(file);
        return part < 3 && part != place;
    };
    if (misplaced(core, 0)) core = {};
    if (misplaced(language, 1)) language = {};
    if (misplaced(user, 2)) user = {};
    for (const auto file : {core, language, user})
        if (!file.empty() && byteAt(file, 0) != 0xb2) return Status::unrelated;
    if (core.empty()) return Status::missingCore;
    const auto* release = findRelease(core);
    if (!release) return coreProblem(core);
    if (language.empty()) return Status::missingLanguage;
    if (!matches(language, release->language))
        return examine(language, languagePart) == Problem::otherVersion ? Status::otherLanguage
                                                                        : Status::invalidLanguage;
    if (user.empty()) return Status::missingUser;
    if (!matches(user, release->user))
        return examine(user, userPart) == Problem::otherVersion ? Status::otherUser : Status::invalidUser;

    // Nothing big is allocated before all three files are known.
    Firmware result;
    Flash flash(result.oneNand);
    if (!readCore(core, release->coreBytes, result, flash)) return Status::invalidCore;
    if (!readLanguage(language, flash)) return Status::invalidLanguage;
    if (!writeUserDisk(flash, user)) return Status::invalidUser;
    writeBlockMaps(flash);
    result.version = release->version;
    firmware = std::move(result);
    return Status::accepted;
}

const char* Error(Status status) {
    switch (status) {
        case Status::unrelated: return "One of these files isn't Nokia E90 firmware.";
        case Status::missingCore: return "The Nokia E90 also needs its core file (.c00).";
        case Status::invalidCore: return "The Nokia E90 core file (.c00) is damaged or incomplete.";
        case Status::otherFirmware: return "Only firmware 300.34.84 and 400.34.93 are supported for the Nokia E90.";
        case Status::missingLanguage: return "The Nokia E90 also needs its language pack (.v15, .v16 or similar).";
        case Status::invalidLanguage: return "The Nokia E90 language pack is damaged or incomplete.";
        case Status::otherLanguage: return "The Nokia E90 language pack is for a different firmware version or region than the core file.";
        case Status::missingUser: return "The Nokia E90 also needs its user disk (.01U).";
        case Status::invalidUser: return "The Nokia E90 user disk is damaged or incomplete.";
        case Status::otherUser: return "The Nokia E90 user disk is for a different firmware version than the core file.";
        case Status::accepted: return "";
    }
    return "";
}

}  // namespace nokiaE90Image
