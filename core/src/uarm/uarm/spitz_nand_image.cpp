#include "spitz_nand.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace {
    constexpr uint32_t headerBytes = 16;
    constexpr uint32_t bootBytes = 0x700000;
    constexpr uint32_t kernelOffset = 0xe0000;
    constexpr uint32_t maintenanceKernelOffset = 0x220000;
    constexpr uint32_t maintenanceInitrdOffset = 0x360000;
    // The version block: 0x30-byte entries in slots by part ID (1 MAINTE.BIN, 3 the maintenance
    // ZIMAGE.BIN, 4 INITRD.GZ), each starting 55 aa 55 aa.
    constexpr uint32_t versionOffset = 0x48000;
    constexpr uint32_t versionEntryBytes = 0x30;
    constexpr uint32_t maintenanceIds[] = {1, 3, 4};
    constexpr uint16_t noBlock = 0xffff;
    constexpr uint16_t duplicateBlock = noBlock - 1;

    struct Geometry {
        uint32_t pageData;
        uint32_t pageSpare;
        uint32_t pagesPerBlock;
        uint32_t logicalBytes;
        uint32_t blocks;

        constexpr uint32_t PageBytes() const { return pageData + pageSpare; }
        constexpr uint32_t BlockData() const { return pagesPerBlock * pageData; }
        constexpr uint32_t BlockBytes() const { return pagesPerBlock * PageBytes(); }
        constexpr uint32_t DbkRecordBytes() const { return headerBytes + BlockBytes(); }
        constexpr uint32_t BootBlocks() const { return bootBytes / BlockData(); }
        constexpr uint32_t LogicalBlocks() const { return logicalBytes / BlockData(); }
        constexpr bool LargePage() const { return pageData > 512; }
    };

    constexpr Geometry smallPage{512, 16, 32, 0x6a0000, 1024};
    constexpr Geometry largePage{2048, 64, 64, 0x680000, 1024};
    constexpr Geometry tosa{512, 16, 32, 0x6a0000, 4096};
    static_assert(tosa.BlockBytes() * tosa.blocks == spitzTosaRawSize);
    static_assert(tosa.DbkRecordBytes() * tosa.blocks + headerBytes == spitzTosaDbkSize);
    static_assert(smallPage.BlockBytes() * smallPage.blocks == spitzNandRawSize);
    static_assert(largePage.BlockBytes() * largePage.blocks == spitzLargeNandRawSize);

    const Geometry* rawGeometry(size_t size) {
        if (size == spitzNandRawSize) return &smallPage;
        if (size == spitzTosaRawSize) return &tosa;
        if (size == spitzLargeNandRawSize) return &largePage;
        return nullptr;
    }

    const Geometry* dbkGeometry(size_t size) {
        if (size == spitzNandDbkSize) return &smallPage;
        if (size == spitzTosaDbkSize) return &tosa;
        if (size == spitzLargeNandDbkSize) return &largePage;
        return nullptr;
    }

    uint16_t read16(const uint8_t* bytes) {
        return uint16_t(bytes[0]) | uint16_t(bytes[1]) << 8;
    }

    uint32_t read32(const uint8_t* bytes) {
        return uint32_t(read16(bytes)) | uint32_t(read16(bytes + 2)) << 16;
    }

    bool validDbkHeader(const uint8_t* data, const Geometry& geometry) {
        return std::memcmp(data, "[I]JFFS2TOP:", 12) == 0 &&
               read32(data + 12) == geometry.logicalBytes;
    }

    const uint8_t* dbkRecord(const uint8_t* data, const Geometry& geometry, uint32_t block) {
        const auto* record = data + headerBytes + block * geometry.DbkRecordBytes();
        const auto* tag = record + 4;
        if (read32(record) != block * geometry.BlockData() ||
            (std::memcmp(tag, "[GL]", 4) && std::memcmp(tag, "[GP]", 4) &&
             std::memcmp(tag, "[E] ", 4)))
            return nullptr;
        return record + headerBytes;
    }

    class BootImage {
    public:
        BootImage(const uint8_t* data, const Geometry& geometry, bool dbk)
            : data(data), geometry(geometry), dbk(dbk) {}

        bool MapBlocks() {
            if (dbk && !validDbkHeader(data, geometry)) return false;

            physical.fill(noBlock);
            for (uint32_t block = 0; block < geometry.BootBlocks(); ++block) {
                const auto* main = Block(block);
                if (!main) return false;
                const auto* spare = main + (dbk ? geometry.BlockData() : geometry.pageData);
                if (geometry.LargePage()) {
                    const uint32_t nextPage = dbk ? geometry.pageSpare : geometry.PageBytes();
                    if (spare[0] != 0xff || spare[nextPage] != 0xff) continue;
                } else if (read16(spare + 4) != 0xffff) {
                    continue;
                }

                uint16_t tag = read16(spare + 8);
                const uint16_t second = read16(spare + 10);
                const uint16_t third = read16(spare + 12);
                if (tag != second && tag != third) {
                    if (second != third) continue;
                    tag = second;
                }
                const uint32_t logical = (tag >> 1) & 0x3ff;
                if (logical >= geometry.LogicalBlocks() || __builtin_parity(tag)) continue;
                physical[logical] = physical[logical] == noBlock ? block : duplicateBlock;
            }
            return true;
        }

        // The physical block holding a logical one: noBlock when none does, duplicateBlock when
        // more than one claims it.
        uint32_t Physical(uint32_t logical) const { return physical[logical]; }

        bool Read(uint32_t offset, size_t size, uint8_t* out) const {
            if (offset > geometry.logicalBytes || size > geometry.logicalBytes - offset)
                return false;
            const uint32_t stride = dbk ? geometry.pageData : geometry.PageBytes();
            while (size) {
                const uint32_t block = physical[offset / geometry.BlockData()];
                if (block >= geometry.BootBlocks()) return false;
                const uint32_t page = offset / geometry.pageData % geometry.pagesPerBlock;
                const uint32_t column = offset % geometry.pageData;
                const size_t count = std::min<size_t>(size, geometry.pageData - column);
                std::memcpy(out, Block(block) + stride * page + column, count);
                offset += count;
                out += count;
                size -= count;
            }
            return true;
        }

    private:
        const uint8_t* Block(uint32_t block) const {
            return dbk ? dbkRecord(data, geometry, block) : data + block * geometry.BlockBytes();
        }

        const uint8_t* data;
        const Geometry& geometry;
        bool dbk;
        std::array<uint16_t, smallPage.LogicalBlocks()> physical;
    };

    bool readPartitions(const BootImage& image, const Geometry& geometry, uint32_t address,
                        SpitzNandInfo& out) {
        std::array<uint8_t, 48> table;
        if (!image.Read(address, table.size(), table.data())) return false;
        const auto* boot = table.data();
        const auto* root = boot + 16;
        const auto* home = root + 16;
        const uint32_t rootEnd = read32(root + 4);
        const uint32_t flashBytes = geometry.blocks * geometry.BlockData();
        if (std::memcmp(boot + 8, "BOOT", 4) || std::memcmp(root + 8, "FSRO", 4) ||
            std::memcmp(home + 8, "FSRW", 4) || read32(boot) != 0 ||
            read32(boot + 4) != bootBytes || read32(root) != bootBytes ||
            rootEnd <= bootBytes || rootEnd >= flashBytes || rootEnd % geometry.BlockData() ||
            read32(home) != rootEnd || read32(home + 4) != flashBytes)
            return false;
        out = {SpitzNandModel::unknown, bootBytes, rootEnd - bootBytes, flashBytes - rootEnd};
        return true;
    }

    SpitzNandModel readModel(const BootImage& image) {
        std::array<uint8_t, 0x39> paramInfo;
        if (!image.Read(0x68000, paramInfo.size(), paramInfo.data()) ||
            std::memcmp(paramInfo.data(), "SHARP SL-series ", 16))
            return SpitzNandModel::unknown;
        const auto* name = paramInfo.data() + 0x30;
        if (!std::memcmp(name, "SL-C1000", 9)) return SpitzNandModel::slC1000;
        if (!std::memcmp(name, "SL-C3000", 9)) return SpitzNandModel::slC3000;
        if (!std::memcmp(name, "SL-C3100", 9)) return SpitzNandModel::slC3100;
        if (!std::memcmp(name, "SL-C3200", 9)) return SpitzNandModel::slC3200;
        if (!std::memcmp(name, "SL-6000", 8)) return SpitzNandModel::sl6000;
        return SpitzNandModel::unknown;
    }
}

size_t spitzNandBootPrefixSize(size_t imageSize) {
    if (const auto* geometry = rawGeometry(imageSize))
        return geometry->BootBlocks() * geometry->BlockBytes();
    if (const auto* geometry = dbkGeometry(imageSize))
        return headerBytes + geometry->BootBlocks() * geometry->DbkRecordBytes();
    return 0;
}

bool spitzReadNandInfoFromPrefix(const uint8_t* data, size_t prefixSize, size_t imageSize,
                               SpitzNandInfo& info) {
    const size_t required = spitzNandBootPrefixSize(imageSize);
    if (!data || !required || prefixSize < required) return false;
    const auto* dbk = dbkGeometry(imageSize);
    const auto& geometry = dbk ? *dbk : *rawGeometry(imageSize);
    BootImage image(data, geometry, dbk != nullptr);
    if (!image.MapBlocks()) return false;

    SpitzNandInfo first, second;
    const bool validFirst = readPartitions(image, geometry, 0x60000, first);
    const bool validSecond = readPartitions(image, geometry, 0x64000, second);
    if ((!validFirst && !validSecond) ||
        (validFirst && validSecond && first.rootBytes != second.rootBytes))
        return false;
    const auto model = readModel(image);
    if ((model == SpitzNandModel::sl6000) != (&geometry == &tosa)) return false;
    info = validFirst ? first : second;
    info.model = model;
    return true;
}

bool spitzReadNandInfo(const uint8_t* data, size_t size, SpitzNandInfo& info) {
    return spitzReadNandInfoFromPrefix(data, size, size, info);
}

bool spitzImportDbk(const uint8_t* data, size_t size, std::vector<uint8_t>& raw) {
    const auto* format = dbkGeometry(size);
    if (!data || !format || !validDbkHeader(data, *format)) return false;
    const auto& geometry = *format;
    const uint32_t pageBytes = geometry.PageBytes();
    const uint32_t blockBytes = geometry.BlockBytes();

    SpitzNandInfo info;
    if (format == &tosa && !spitzReadNandInfo(data, size, info)) return false;

    std::vector<uint8_t> image(geometry.blocks * blockBytes);
    for (uint32_t block = 0; block < geometry.blocks; ++block) {
        // Error records keep their spare bytes. The tag alone is no proof of a bad-block marker.
        const auto* main = dbkRecord(data, geometry, block);
        if (!main) return false;
        const auto* spare = main + geometry.BlockData();
        auto* dest = image.data() + block * blockBytes;
        for (uint32_t page = 0; page < geometry.pagesPerBlock; ++page) {
            std::memcpy(dest + page * pageBytes, main + page * geometry.pageData, geometry.pageData);
            std::memcpy(dest + page * pageBytes + geometry.pageData, spare + page * geometry.pageSpare,
                        geometry.pageSpare);
        }
    }

    raw.swap(image);
    return true;
}

bool spitzExtractKernel(const uint8_t* raw, size_t size, std::vector<uint8_t>& kernel) {
    const auto* geometry = rawGeometry(size);
    if (!raw || !geometry) return false;
    BootImage image(raw, *geometry, false);
    if (!image.MapBlocks()) return false;

    if (geometry == &tosa && readModel(image) != SpitzNandModel::sl6000) return false;

    std::array<uint8_t, 0x30> header;
    if (!image.Read(kernelOffset, header.size(), header.data())) return false;
    const uint32_t start = read32(header.data() + 0x28);
    const uint32_t end = read32(header.data() + 0x2c);
    if (read32(header.data() + 0x24) != 0x016f2818 || end <= start ||
        end - start < header.size() || end - start > 0x13c000)
        return false;

    std::vector<uint8_t> extracted(end - start);
    if (!image.Read(kernelOffset, extracted.size(), extracted.data())) return false;
    kernel.swap(extracted);
    return true;
}

bool spitzReadLoader(const uint8_t* raw, size_t size, std::vector<uint8_t>& loader) {
    const auto* geometry = rawGeometry(size);
    if (!raw || !geometry) return false;
    BootImage image(raw, *geometry, false);
    if (!image.MapBlocks()) return false;

    std::vector<uint8_t> area(spitzLoaderSize);
    if (!image.Read(0, area.size(), area.data()) || area[3] != 0xea) return false;
    loader.swap(area);
    return true;
}

namespace {
    void eccStep(const uint8_t* data, uint8_t* out) {
        if (std::all_of(data, data + 256, [](uint8_t byte) { return byte == 0xff; })) {
            out[0] = out[1] = out[2] = 0xff;
            return;
        }
        uint16_t lines = 0;
        uint8_t columns = 0;
        for (unsigned position = 0; position < 256; ++position) {
            columns ^= data[position];
            if (__builtin_parity(data[position]))
                for (unsigned bit = 0; bit < 8; ++bit) lines ^= 1u << (2 * bit + ((position >> bit) & 1));
        }
        constexpr uint8_t masks[] = {0x55, 0xaa, 0x33, 0xcc, 0x0f, 0xf0};
        uint8_t parity = 0;
        for (unsigned bit = 0; bit < 6; ++bit) parity |= __builtin_parity(columns & masks[bit]) << bit;
        out[0] = (lines >> 8) ^ 0xff;
        out[1] = (lines & 0xff) ^ 0xff;
        out[2] = (parity << 2) ^ 0xff;
    }

    // Writes one logical block the way Sharp's FTL does: two ECC triples for each 512 bytes of a
    // page (large pages spread them over each 16-byte quarter of the spare) and the logical tag in
    // spare bytes 8-13 of the first page.
    void writeBlock(uint8_t* raw, const Geometry& geometry, uint32_t physical, uint32_t logical,
                    const uint8_t* data) {
        constexpr uint8_t largeOffsets[] = {5, 1, 2, 3, 6, 7}, smallOffsets[] = {0, 1, 2, 3, 6, 7};
        const auto* offsets = geometry.LargePage() ? largeOffsets : smallOffsets;
        auto* block = raw + size_t(physical) * geometry.BlockBytes();
        for (uint32_t page = 0; page < geometry.pagesPerBlock; ++page) {
            const auto* main = data + page * geometry.pageData;
            auto* out = block + page * geometry.PageBytes();
            auto* spare = out + geometry.pageData;
            std::memcpy(out, main, geometry.pageData);
            std::memset(spare, 0xff, geometry.pageSpare);
            for (uint32_t quarter = 0; quarter < geometry.pageData / 512; ++quarter) {
                uint8_t codes[6];
                eccStep(main + quarter * 512, codes);
                eccStep(main + quarter * 512 + 256, codes + 3);
                for (unsigned i = 0; i < 6; ++i) spare[quarter * 16 + offsets[i]] = codes[i];
            }
            if (page == 0) {
                const uint16_t base = 0x1000 | (logical << 1);
                const uint16_t tag = base | __builtin_parity(base);
                for (unsigned i = 8; i < 14; i += 2) {
                    spare[i] = uint8_t(tag);
                    spare[i + 1] = uint8_t(tag >> 8);
                }
            }
        }
    }

    bool hasMaintenance(const BootImage& image) {
        std::array<uint8_t, 4> loader, kernel, initrd;
        return image.Read(0, loader.size(), loader.data()) && loader[3] == 0xea &&
               image.Read(maintenanceKernelOffset + 0x24, kernel.size(), kernel.data()) &&
               read32(kernel.data()) == 0x016f2818 &&
               image.Read(maintenanceInitrdOffset, initrd.size(), initrd.data()) && initrd[0] == 0x1f &&
               initrd[1] == 0x8b;
    }
}

bool spitzHasUpdateMode(const uint8_t* raw, size_t size) {
    const auto* geometry = rawGeometry(size);
    if (!raw || !geometry) return false;
    BootImage image(raw, *geometry, false);
    return image.MapBlocks() && hasMaintenance(image);
}

SpitzMaintenanceCopy spitzCopyMaintenance(std::vector<uint8_t>& raw, const uint8_t* dbk, size_t dbkSize) {
    const auto* geometry = rawGeometry(raw.size());
    if (!geometry) return SpitzMaintenanceCopy::badNand;
    const auto* dbkFormat = dbk ? dbkGeometry(dbkSize) : nullptr;
    if (!dbkFormat) return SpitzMaintenanceCopy::badDbk;
    if (dbkFormat != geometry) return SpitzMaintenanceCopy::otherModel;

    BootImage target(raw.data(), *geometry, false), source(dbk, *geometry, true);
    if (!target.MapBlocks()) return SpitzMaintenanceCopy::badNand;
    if (!source.MapBlocks()) return SpitzMaintenanceCopy::badDbk;
    const auto model = readModel(target);
    if (model == SpitzNandModel::unknown || readModel(source) != model) return SpitzMaintenanceCopy::otherModel;
    if (!hasMaintenance(source)) return SpitzMaintenanceCopy::noMaintenance;

    const uint32_t blockData = geometry->BlockData();
    std::vector<uint32_t> logicalBlocks;
    for (uint32_t logical = 0; logical < spitzLoaderSize / blockData; ++logical) logicalBlocks.push_back(logical);
    const uint32_t versionBlock = versionOffset / blockData;
    logicalBlocks.push_back(versionBlock);
    for (uint32_t logical = maintenanceKernelOffset / blockData; logical < geometry->LogicalBlocks(); ++logical)
        logicalBlocks.push_back(logical);

    // Blocks without a logical tag that are fully erased take the logical blocks the NAND lacks.
    std::vector<bool> used(geometry->BootBlocks());
    for (uint32_t logical = 0; logical < geometry->LogicalBlocks(); ++logical) {
        const auto physical = target.Physical(logical);
        if (physical == duplicateBlock) return SpitzMaintenanceCopy::badNand;
        if (physical < used.size()) used[physical] = true;
    }
    const auto erased = [&](uint32_t physical) {
        const auto* block = raw.data() + size_t(physical) * geometry->BlockBytes();
        return std::all_of(block, block + geometry->BlockBytes(), [](uint8_t byte) { return byte == 0xff; });
    };

    std::vector<std::pair<uint32_t, std::vector<uint8_t>>> blocksOut;
    for (const auto logical : logicalBlocks) {
        std::vector<uint8_t> data(blockData, 0xff);
        const uint32_t start = logical * blockData;
        if (logical == versionBlock) {
            const auto mapped = target.Physical(logical);
            if (mapped < geometry->BootBlocks() && !target.Read(start, data.size(), data.data())) return SpitzMaintenanceCopy::badNand;
            for (const auto id : maintenanceIds) {
                const uint32_t entry = versionOffset + (id - 1) * versionEntryBytes;
                std::array<uint8_t, versionEntryBytes> bytes;
                if (!source.Read(entry, bytes.size(), bytes.data())) return SpitzMaintenanceCopy::badDbk;
                if (read32(bytes.data()) != 0xaa55aa55 || read32(bytes.data() + 16) != id) continue;
                std::memcpy(data.data() + (entry - start), bytes.data(), bytes.size());
            }
        } else if (!source.Read(start, data.size(), data.data())) {
            return SpitzMaintenanceCopy::badDbk;
        }
        blocksOut.emplace_back(logical, std::move(data));
    }

    std::vector<std::pair<uint32_t, uint32_t>> placement;
    uint32_t nextFree = 0;
    for (const auto& [logical, data] : blocksOut) {
        auto physical = target.Physical(logical);
        if (physical >= geometry->BootBlocks()) {
            while (nextFree < used.size() && (used[nextFree] || !erased(nextFree))) ++nextFree;
            if (nextFree == used.size()) return SpitzMaintenanceCopy::noSpace;
            physical = nextFree;
            used[physical] = true;
        }
        placement.emplace_back(logical, physical);
    }
    for (size_t i = 0; i < blocksOut.size(); ++i)
        writeBlock(raw.data(), *geometry, placement[i].second, placement[i].first, blocksOut[i].second.data());
    return SpitzMaintenanceCopy::copied;
}
