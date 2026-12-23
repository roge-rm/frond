#include "clie_hhe_import.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <iterator>
#include <map>
#include <numeric>
#include <string_view>
#include <tuple>
#include <utility>

#include "ZipfileWalker.h"
#include "sync/PalmDb.h"
#include "sync/Sha256.h"

namespace clieHheFirmware {
namespace {

constexpr size_t maxDatabaseSize = 4u << 20;
constexpr size_t maxDatabaseBytes = 32u << 20;
constexpr size_t maxEntries = 1024;
constexpr size_t maxDatabaseRecords = 1024;

struct KnownArchive {
    std::string_view hash;
    Model model;
    bool supported;
};

constexpr std::array<KnownArchive, 10> knownArchives{{
    {"dffb5e17b24c83f60ee3fa5454528980df80c9bc1a737c31dc423d164a4fa4d8", Model::ux40, true},
    {"8e7df3dc3ad4d231e551d05f9f91443ae4a15ef4f3c1168b8b9505428f555d35", Model::ux50, true},
    {"f876dcdcb78af9493ea09152c219979e23a8feabd9c1549df8547c05e26565e5", Model::th55, true},
    {"451e4f5daf0e1b5c9fd11679559635042c62dc13e1067fba169d4e3ede463f0b", Model::th55, true},
    {"d7d194eb017ce9256835cd73944133b29c52f41e193f65483ddaf3a10fde3694", Model::th55, false},
    {"1ade234760e8e56e338f4056e53cdfd08587f986881e411355cdc4aa58e161b0", Model::vz90, true},
    {"351773d65dd19575666643c0fc24854099ebff4fdd47380c2c4df31018c77276", Model::tj25, true},
    {"3693b32157edcb7bfcbbd702db435c6599d9642347fa417c09a4647a54f8242d", Model::tj35, true},
    {"497fa6d57b5edea13fc2b153127ef18a165edd017b936536a11ba7b9bf93507a", Model::tj27, true},
    {"630dbfa254356fa896856b6e7c9851e56792139d1fca750c0cbb5e29ca3e7315", Model::tj37, true},
}};

struct ModelId {
    Model model;
    std::string_view product;
    std::string_view dalId;
};

constexpr std::array<ModelId, 8> models{{
    {Model::ux40, "PEG-UX40", "onma"},
    {Model::ux50, "PEG-UX50", "rmrp"},
    {Model::th55, "PEG-TH55", "mota"},
    {Model::vz90, "PEG-VZ90", "ycna"},
    {Model::tj25, "PEG-TJ25", "ahog"},
    {Model::tj27, "PEG-TJ27", "aiel"},
    {Model::tj35, "PEG-TJ35", "ukog"},
    {Model::tj37, "PEG-TJ37", "ekul"},
}};

// Where each TJ DAL looks for the card, sets the access of its first pages and registers its module code. The code
// offset is kept in a pool word, relative to codePc.
struct TjDal {
    Model model;
    size_t cardReference, bootPageAccess, dispatch, codeOffset;
    uint32_t codePc;
};

constexpr std::array<TjDal, 4> tjDals{{
    {Model::tj25, 0x147b4, 0x13cc0, 0x151c0, 0x15390, 0x15174},
    {Model::tj27, 0x147d8, 0x13c24, 0x151e4, 0x153b4, 0x15198},
    {Model::tj35, 0x1481c, 0x13cc4, 0x15228, 0x153f8, 0x151dc},
    {Model::tj37, 0x14870, 0x13cbc, 0x1527c, 0x1544c, 0x15230},
}};

const TjDal* FindTjDal(Model model) {
    const auto match = std::find_if(tjDals.begin(), tjDals.end(), [&](const auto& dal) { return dal.model == model; });
    return match == tjDals.end() ? nullptr : &*match;
}

const frondSync::PalmRecord* FindResource(const frondSync::PalmDb& database, uint32_t type,
                                         uint16_t id) {
    if (!database.Resource()) return nullptr;
    const auto& records = database.records;
    const auto match = std::find_if(records.begin(), records.end(), [&](const auto& record) {
        return record.type == type && record.id == id;
    });
    return match == records.end() ? nullptr : &*match;
}

const ModelId* IdentifyProduct(const frondSync::PalmDb& database) {
    const auto* field = FindResource(database, frondSync::FourCc("sfsi"), 1000);
    constexpr size_t productOffset = 16;
    if (!field || field->data.size() <= productOffset) return nullptr;
    const std::string_view value(reinterpret_cast<const char*>(field->data.data()),
                                 field->data.size());
    const auto end = value.find('\0', productOffset);
    if (end == std::string_view::npos) return nullptr;
    const auto product = value.substr(productOffset, end - productOffset);
    for (const auto& model : models)
        if (model.product == product) return &model;
    return nullptr;
}

bool MatchesDal(const std::vector<uint8_t>& boot, const ModelId& model) {
    const std::string_view bytes(reinterpret_cast<const char*>(boot.data()), boot.size());
    if (bytes.size() < 32 || bytes.substr(0x14, 12) != "crsrladpcdma") return false;
    // ARM literals store the Sony company code, an intervening word and the device code.
    for (size_t offset = 0; offset + 12 <= bytes.size(); offset += 4)
        if (bytes.substr(offset, 4) == "ynos" && bytes.substr(offset + 8, 4) == model.dalId)
            return true;
    return false;
}

bool Fail(std::string& error, const char* message) {
    error = message;
    return false;
}

bool ReadArchive(const uint8_t* data, size_t size, SplitRomInfo& info, std::string& error,
                 bool allowUnsupported, std::vector<std::vector<uint8_t>>* files) {
    info = {};
    error.clear();
    if (!data || size < 4 || size > maxArchiveSize || std::memcmp(data, "PK\x03\x04", 4))
        return Fail(error, "Expected a Sony CLIÉ split ROM ZIP archive.");

    ZipfileWalker zip(size, const_cast<uint8_t*>(data));
    if (zip.GetState() == ZipfileWalker::stateError || zip.GetTotalEntries() > maxEntries)
        return Fail(error, "Invalid Sony CLIÉ split ROM ZIP archive.");

    const auto hash = frondSync::Sha256Hex(data, size);
    const auto known = std::find_if(knownArchives.begin(), knownArchives.end(), [&](const auto& archive) {
        return archive.hash == hash;
    });
    const bool supported = known != knownArchives.end() && known->supported;
    if (!supported && !allowUnsupported)
        return Fail(error, "Unsupported Sony CLIÉ split ROM archive SHA-256.");

    SplitRomInfo result;
    result.supported = supported;
    size_t databaseBytes = 0;
    const ModelId* product = nullptr;
    for (; zip.GetState() == ZipfileWalker::stateOpen; zip.Next()) {
        const std::string_view name(zip.GetCurrentEntryName());
        if (name.size() < 4) continue;
        const auto extension = name.substr(name.size() - 4);
        if (extension != ".prc" && extension != ".pdb") continue;

        const size_t length = zip.GetCurrentEntrySize();
        if (length > maxDatabaseSize || length > maxDatabaseBytes - databaseBytes)
            return Fail(error, "Sony CLIÉ split ROM database data is too large.");
        databaseBytes += length;
        ++result.databaseCount;

        const auto* contents = zip.GetCurrentEntryContent();
        frondSync::PalmDb database;
        if (!contents || length < 78 ||
            (size_t(contents[76]) << 8 | contents[77]) > maxDatabaseRecords ||
            !frondSync::PalmDb::Read(contents, length, database, error))
            return Fail(error, "Invalid Palm database in Sony CLIÉ split ROM.");
        if (files) files->emplace_back(contents, contents + length);

        if (database.name == "BtTransportIfx") result.bluetooth = true;
        if (database.name == "DAL") {
            const auto* boot = FindResource(database, frondSync::FourCc("boot"), 19000);
            if (!boot || boot->data.size() < 16 || !result.dalBoot.empty())
                return Fail(error, "Invalid DAL boot resource in Sony CLIÉ split ROM.");
            result.dalBoot = boot->data;
        }
        if (database.name == "SonySysInfo" || database.name == "SonySysInfoEFG" ||
            database.name == "SonySysInfoJP") {
            if (product) return Fail(error, "Multiple SonySysInfo databases in Sony CLIÉ split ROM.");
            product = IdentifyProduct(database);
            if (!product) return Fail(error, "Unknown SonySysInfo product in Sony CLIÉ split ROM.");
        }
    }

    if (!product || result.dalBoot.empty())
        return Fail(error, "Sony CLIÉ split ROM requires DAL and SonySysInfo databases.");
    if (!MatchesDal(result.dalBoot, *product))
        return Fail(error, "The DAL device code does not match the SonySysInfo product.");

    if (known != knownArchives.end() && known->model != product->model)
        return Fail(error, "The Sony CLIÉ split ROM model does not match the archive SHA-256.");

    result.model = product->model;
    info = std::move(result);
    return true;
}

}  // namespace

namespace {

using Bytes = std::vector<uint8_t>;

constexpr uint32_t romAddress = 0x20000000;
constexpr size_t cardAlignment = 0x8000;
constexpr size_t uxTokenBytes = 0x100;
constexpr size_t storeOffset = 0x100;
constexpr size_t heapListOffset = 0x208;
constexpr size_t firstHeapOffset = 0x214;
constexpr size_t heapHeaderSize = 0x14;
constexpr size_t dbHeaderSize = 78;
constexpr uint32_t bootType = 0x626f6f74;
constexpr uint32_t amddType = 0x616d6464;
constexpr uint32_t amdiType = 0x616d6469;

size_t Align4(size_t size) { return (size + 3) & ~size_t(3); }

uint16_t Read16(const uint8_t* bytes) {
    return (uint16_t(bytes[0]) << 8) | bytes[1];
}

uint32_t Read32(const uint8_t* bytes) {
    return (uint32_t(Read16(bytes)) << 16) | Read16(bytes + 2);
}

void Write16(Bytes& bytes, size_t offset, uint16_t value) {
    bytes[offset] = uint8_t(value);
    bytes[offset + 1] = uint8_t(value >> 8);
}

void Write32(Bytes& bytes, size_t offset, uint32_t value) {
    Write16(bytes, offset, uint16_t(value));
    Write16(bytes, offset + 2, uint16_t(value >> 16));
}

uint32_t LocalId(size_t offset) { return romAddress + uint32_t(offset); }

size_t WindowSize(Model model) {
    switch (model) {
        case Model::ux40:
        case Model::ux50:
        case Model::tj25:
        case Model::tj27:
        case Model::tj35:
        case Model::tj37: return 16u << 20;
        case Model::th55: return 32u << 20;
        case Model::vz90: return 23u << 20;
    }
    return 0;
}

struct RomStore {
    Bytes& image;
    size_t card;
    size_t limit;
    uint32_t init1{};
    uint32_t init2{};
    uint32_t init3{};
    uint32_t dalCode{};
    uint32_t dalData{};
    uint32_t dalInfo{};
    std::array<uint32_t, 3> splash{};
    uint32_t paceCode{}, dspCode{};

    size_t AppendChunk(size_t length, unsigned owner) {
        constexpr size_t headerSize = 8;
        const size_t aligned = Align4(length);
        const size_t size = headerSize + aligned;
        // Keep room for the heap's zero-sized terminator.
        if (size > limit - image.size() - 4) return 0;
        const auto offset = image.size();
        image.resize(offset + size, 0);
        Write32(image, offset, uint32_t(size | ((aligned - length) << 24)));
        Write32(image, offset + 4, 0xf0000000 | (owner << 24));
        return offset + headerSize;
    }

    bool AddDatabase(const Bytes& file, size_t directoryEntry, std::string& error) {
        const auto* header = file.data();
        const size_t records = Read16(header + 76);
        const bool resources = (Read16(header + 32) & 1) != 0;
        const size_t fileStride = resources ? 10 : 8;
        const size_t romStride = resources ? 12 : 8;
        const size_t metadataEnd = dbHeaderSize + records * fileStride;
        const bool boot = std::memcmp(header, "Boot", 5) == 0 &&
                          Read32(header + 64) == 0x70737973;  // psys

        const bool dal = std::memcmp(header, "DAL", 4) == 0 &&
                         Read32(header + 64) == 0x7064616c;  // pdal
        const bool osData = std::memcmp(header, "Palm OS Data", 13) == 0;
        const bool osDataOverlay = std::memcmp(header, "Palm OS Data_enUS", 18) == 0 ||
                                   std::memcmp(header, "Palm OS Data_jpJP", 18) == 0;

        const auto db = AppendChunk(80 + records * romStride, 1);
        if (!db) return false;
        Write32(image, directoryEntry, LocalId(db));
        std::memcpy(image.data() + db, header, 32);
        Write16(image, db + 32, Read16(header + 32));
        Write16(image, db + 34, Read16(header + 34));
        for (size_t field : {36, 40, 44, 48, 60, 64, 68})
            Write32(image, db + field, Read32(header + field));
        Write16(image, db + 76, uint16_t(records));

        // Local IDs point to the same chunk when a split database shares an offset.
        const auto fileOffset = [&](size_t entry) {
            return Read32(header + dbHeaderSize + entry * fileStride + (resources ? 6 : 0));
        };
        const uint32_t appInfo = Read32(header + 52);
        const uint32_t sortInfo = Read32(header + 56);
        std::map<uint32_t, uint32_t> chunks;
        if (appInfo) chunks.emplace(appInfo, 0);
        if (sortInfo) chunks.emplace(sortInfo, 0);
        for (size_t entry = 0; entry < records; ++entry)
            if (const auto offset = fileOffset(entry)) chunks.emplace(offset, 0);
        if (Read32(header + 72) != 0 ||
            (chunks.empty() ? file.size() != metadataEnd :
             chunks.begin()->first < metadataEnd || chunks.rbegin()->first > file.size()))
            return Fail(error, "Invalid database offsets in Sony CLIÉ split ROM.");

        for (auto entry = chunks.begin(); entry != chunks.end(); ++entry) {
            const auto next = std::next(entry);
            const size_t end = next == chunks.end() ? file.size() : next->first;
            const size_t length = end - entry->first;
            const size_t data = AppendChunk(length, 2);
            if (!data) return false;
            std::memcpy(image.data() + data, header + entry->first, length);
            entry->second = LocalId(data);
        }
        const auto lid = [&](uint32_t offset) { return offset ? chunks.at(offset) : 0; };
        Write32(image, db + 52, lid(appInfo));
        Write32(image, db + 56, lid(sortInfo));
        for (size_t entry = 0; entry < records; ++entry) {
            const size_t offset = db + 80 + entry * romStride;
            const auto* metadata = header + dbHeaderSize + entry * fileStride;
            const auto data = lid(fileOffset(entry));
            if (resources) {
                const auto type = Read32(metadata);
                const auto id = Read16(metadata + 4);
                Write32(image, offset, type);
                Write16(image, offset + 4, id);
                Write32(image, offset + 8, data);
                if (boot && type == bootType) {
                    if (id == 10001) init1 = data;
                    if (id == 10002) init2 = data;
                    if (id == 10003) init3 = data;
                }
                if (dal && id == 19000) {
                    if (type == bootType) dalCode = data;
                    if (type == amddType) dalData = data;
                    if (type == amdiType) dalInfo = data;
                }
                if (type == 0x616d6463 && id == 0) {  // amdc
                    if (std::strncmp(reinterpret_cast<const char*>(header), "PACE", 5) == 0) paceCode = data;
                    if (std::strncmp(reinterpret_cast<const char*>(header), "DspLibrary", 11) == 0) dspCode = data;
                }
                if (type == 0x61627362) {  // absb
                    if (osData && id == 19000) splash[0] = data;
                    if (osDataOverlay && (id == 19001 || id == 19002)) splash[id - 19000] = data;
                }
            } else {
                Write32(image, offset, data);
                std::memcpy(image.data() + offset + 4, metadata + 4, 4);
            }
        }
        return true;
    }

    bool HasBootResources() const { return init1 && init2 && init3 && dalData && dalInfo; }

    void Finish(const ModelId& model, size_t directory, uint32_t osVersion) {
        image.resize(image.size() + 4, 0);
        const size_t store = card + storeOffset;
        const size_t heapList = card + heapListOffset;
        const size_t heap = card + firstHeapOffset;
        // Palm OS 5 ARM card, store and v4 heap headers use little endian and 4-byte fields.
        Write32(image, card, 0xea000000 | ((0u - uint32_t(card + 8)) / 4 & 0x00ffffff));
        Write32(image, card + 8, 0xfeedbeef);
        Write16(image, card + 12, 6);
        Write16(image, card + 14, 0x2080);
        std::memcpy(image.data() + card + 16, "PalmCard", 8);
        std::memcpy(image.data() + card + 48, "Sony Corp.", 10);
        Write16(image, card + 0x50, 1);
        const bool tokenInRam = model.model != Model::th55 && !IsTj(model.model);
        const bool vz90 = model.model == Model::vz90;
        Write16(image, card + 0x52, 1);
        if (tokenInRam) {
            // The DAL copies the DiskOnChip token into this part of the loaded ROM.
            const size_t token = card - uxTokenBytes;
            std::fill_n(image.begin() + token, uxTokenBytes, 0xff);
            Write32(image, card + 0x64, LocalId(token));
        }
        Write32(image, card + 0x58, LocalId(card + 0x200));
        Write32(image, card + 0x68, LocalId(card));
        Write32(image, card + 0x6c, uint32_t(image.size() - card));
        Write32(image, card + 0x78, dalData - LocalId(card));
        Write32(image, card + 0x80, 0x736f6e79);  // sony
        std::memcpy(image.data() + card + 0x84, model.dalId.data(), model.dalId.size());
        Write32(image, card + 0x88, osVersion);
        std::memcpy(image.data() + card + 0x8c, model.product.data(), model.product.size());
        Write32(image, card + 0xac, dalInfo - LocalId(card));
        Write32(image, store, 0xfeedface);
        Write16(image, store + 4, 2);
        std::memcpy(image.data() + store + 8, "ROM Store", 9);
        Write32(image, store + 0x30, LocalId(heapList));
        Write32(image, store + 0x34, init1);
        Write32(image, store + 0x38, init2);
        Write32(image, store + 0x3c, LocalId(directory));
        {
            Write32(image, store + 0x58, splash[0]);
            Write32(image, store + 0x5c, splash[1]);
            // VZ90 boots the Japanese overlays. The other split sets default to English.
            Write16(image, store + 0x60, vz90 ? 6 : 0);
            Write16(image, store + 0x62, vz90 ? 13 : 23);
            Write32(image, store + 0x6c, splash[2]);
        }
        Write32(image, card + 0x1f8, init3);
        Write32(image, card + 0x204, 0xffffffff);
        Write16(image, heapList, 1);
        Write32(image, heapList + 4, LocalId(heap));
        Write16(image, heap, 0x2001);
        Write16(image, heap + 2, 0xffff);
        Write32(image, heap + 4, uint32_t(image.size() - heap));
        Write16(image, heap + 14, 0xffff);
    }
};

}  // namespace

bool Inspect(const uint8_t* data, size_t size, SplitRomInfo& info, std::string& error,
             bool allowUnsupported) {
    return ReadArchive(data, size, info, error, allowUnsupported, nullptr);
}

bool Build(const uint8_t* data, size_t size, RomImage& image, std::string& error,
           bool allowUnsupported) {
    image = {};
    RomImage result;
    std::vector<Bytes> files;
    if (!ReadArchive(data, size, result.info, error, allowUnsupported, &files)) return false;

    const size_t bootSize = result.info.dalBoot.size();
    const bool vz90 = result.info.model == Model::vz90;
    // The VZ90 DAL card offset uses the same 64 KiB immediate as the other HHE models.
    const size_t alignment = vz90 || FindTjDal(result.info.model) ? 0x10000 : cardAlignment;
    const size_t card = (bootSize + alignment - 1) & ~(alignment - 1);
    const size_t limit = WindowSize(result.info.model);
    const auto tooLarge = [&] {
        error = "Sony CLIÉ ROM store does not fit the " + std::to_string(limit >> 20) + " MiB ROM window.";
        return false;
    };
    const size_t firstChunk = card + firstHeapOffset + heapHeaderSize;
    if (firstChunk + 4 > limit) return tooLarge();

    result.bytes = result.info.dalBoot;
    const bool ux40 = result.info.model == Model::ux40;
    const bool ux = ux40 || result.info.model == Model::ux50;
    const bool th55 = result.info.model == Model::th55;
    const TjDal* tj = FindTjDal(result.info.model);
    if (tj) {
        // C start already looks for the card here: add r4, r0, #0x30000.
        constexpr std::array<uint8_t, 4> original{0xc0, 0x4b, 0x80, 0xe2};
        if (card != 0x30000 || bootSize < tj->cardReference + original.size() ||
            std::memcmp(result.bytes.data() + tj->cardReference, original.data(), original.size()) != 0)
            return Fail(error, "Unsupported CLIÉ DAL card lookup.");
    } else {
        const size_t dalShift = ux40 ? 0x2c : 0;
        // C start locates the card and publishes the range occupied by the DAL.
        // In a split image the card follows the full DAL, past the original 0x20000 gap.
        struct CardReference {
            size_t offset;
            std::array<uint8_t, 4> original;
            uint32_t instruction;
        };
        const CardReference references[] = {
            {vz90 ? 0x4294u : th55 ? 0x41d8u : 0x3fe0u, {0x80, 0x4b, 0x80, 0xe2}, 0xe2804800},  // add r4, r0, #card
            {vz90 ? 0x8820u : th55 ? 0x83b4u : 0x924c + dalShift, {0x80, 0x1b, 0x45, 0xe2}, 0xe2451800},  // sub r1, r5, #card
            {vz90 ? 0x8828u : th55 ? 0x83bcu : 0x9254 + dalShift, {0x80, 0x1b, 0xa0, 0xe3}, 0xe3a01800},  // mov r1, #card
        };
        if (card % 0x10000 || card > 0xff0000 || ((ux || vz90) && card - bootSize < uxTokenBytes))
            return Fail(error, "Unsupported CLIÉ DAL card offset.");
        for (const auto& reference : references) {
            if (bootSize < reference.offset + reference.original.size() ||
                std::memcmp(result.bytes.data() + reference.offset, reference.original.data(),
                            reference.original.size()) != 0)
                return Fail(error, "Unsupported CLIÉ DAL card lookup.");
            // The low byte is rotated right by 16 bits in the ARM immediate.
            Write32(result.bytes, reference.offset, reference.instruction | uint32_t(card >> 16));
        }
    }

    // The reconstructed DAL runs user-mode routines in the first 64 KiB of ROM.
    // Give those pages the same read-only access as the next 64 KiB (AP=0, R=1).
    const size_t bootPageAccess = tj ? tj->bootPageAccess : vz90 ? 0x8178 : th55 ? 0x7d84 : ux40 ? 0x8bf8 : 0x8bcc;
    constexpr std::array<uint8_t, 4> originalAccess{0x01, 0x30, 0xa0, 0xe3};
    if (std::memcmp(result.bytes.data() + bootPageAccess, originalAccess.data(), originalAccess.size()) != 0)
        return Fail(error, "Unsupported CLIÉ DAL boot page access.");
    Write32(result.bytes, bootPageAccess, 0xe3a03000);
    result.bytes.resize(firstChunk, 0);
    result.cardOffset = card;
    RomStore store{result.bytes, card, limit};
    const size_t directory = store.AppendChunk(8 + files.size() * 4, 1);
    if (!directory) return tooLarge();
    Write16(result.bytes, directory + 4, uint16_t(files.size()));
    // Palm OS binary-searches the database directory by type, creator and version.
    std::vector<size_t> order(files.size());
    std::iota(order.begin(), order.end(), size_t{0});
    const auto databaseKey = [&](size_t index) {
        const auto* header = files[index].data();
        return std::tuple{Read32(header + 60), Read32(header + 64), Read16(header + 34)};
    };
    std::stable_sort(order.begin(), order.end(),
                     [&](size_t left, size_t right) { return databaseKey(left) < databaseKey(right); });
    std::vector<size_t> directorySlot(files.size());
    for (size_t slot = 0; slot < order.size(); ++slot) directorySlot[order[slot]] = slot;
    for (size_t i = 0; i < files.size(); ++i) {
        if (!store.AddDatabase(files[i], directory + 8 + directorySlot[i] * 4, error)) {
            if (!error.empty()) return false;
            return tooLarge();
        }
    }

    if (!store.HasBootResources())
        return Fail(error, "Required boot resources are missing from the Sony CLIÉ split ROM.");

    {
        // Native library lookup compares the registered code pointer to the boot resource.
        // Keep the dispatch table on the running DAL at the ROM base.
        const size_t dispatchBase = tj ? tj->dispatch : vz90 ? 0x20c8 : th55 ? 0x2008 : 0x2038;
        const size_t moduleCodeOffset = tj ? tj->codeOffset : vz90 ? 0x21dc : th55 ? 0x21cc : 0x21fc;
        const uint32_t moduleCodePc = tj ? tj->codePc : vz90 ? 0x207c : th55 ? 0x1fbc : 0x1fec;
        constexpr std::array<uint8_t, 4> originalDispatch{0x20, 0x00, 0x9d, 0xe5};
        // The DAL's own offset, from codePc back to its start.
        const uint32_t codeStart = tj ? 0u - tj->codePc : vz90 ? 0xffffdf84 : th55 ? 0xffffe044 : 0xffffe014;
        const std::array<uint8_t, 4> originalCodeOffset{uint8_t(codeStart), uint8_t(codeStart >> 8),
                                                        uint8_t(codeStart >> 16), uint8_t(codeStart >> 24)};
        if (!store.dalCode ||
            std::memcmp(result.bytes.data() + dispatchBase, originalDispatch.data(), originalDispatch.size()) != 0 ||
            std::memcmp(result.bytes.data() + moduleCodeOffset, originalCodeOffset.data(), originalCodeOffset.size()) != 0)
            return Fail(error, "Unsupported CLIÉ DAL module registration.");
        if (th55 || vz90 || tj) {
            // The current card is 64 KiB-aligned in the ROM alias. Mask off its offset.
            Write32(result.bytes, dispatchBase, 0xe20404ff);  // and r0, r4, #0xff000000
        } else {
            Write32(result.bytes, dispatchBase, 0xe24f0d81);  // sub r0, pc, #0x2040
        }
        Write32(result.bytes, moduleCodeOffset, store.dalCode - LocalId(moduleCodePc));
    }

    const auto model = std::find_if(models.begin(), models.end(), [&](const auto& candidate) {
        return result.info.model == candidate.model;
    });
    const auto osVersion = limit == (16u << 20) ? 0x05203000 : 0x05213000;
    store.Finish(*model, directory, osVersion);
    // The TJ27's ROM copies a few bytes past the end of its last resource, where the flash is erased.
    if (tj) result.bytes.resize((result.bytes.size() + 0x1ffff) & ~size_t{0xffff}, 0xff);
    if (th55 || vz90) {
        if (!store.paceCode || !store.dspCode)
            return Fail(error, "Required CLIÉ native libraries are missing.");
        result.paceDispatch = store.paceCode + (vz90 ? 0x2dd6c : 0x2dc9c);
        result.dspLibraryStart = store.dspCode;
        result.dspLibraryEnd = store.dspCode + (vz90 ? 0x5c04 : 0x5b68);
    }
    image = std::move(result);
    return true;
}

}  // namespace clieHheFirmware
