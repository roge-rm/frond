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
        constexpr size_t RawBytes() const { return size_t(BlockBytes()) * blocks; }
        constexpr size_t DbkBytes() const { return headerBytes + size_t(DbkRecordBytes()) * blocks; }
        constexpr uint32_t BootBlocks() const { return bootBytes / BlockData(); }
        constexpr uint32_t LogicalBlocks() const { return logicalBytes / BlockData(); }
        constexpr bool LargePage() const { return pageData > 512; }
    };

    constexpr Geometry smallPage{512, 16, 32, 0x6a0000, 1024};
    constexpr Geometry largePage{2048, 64, 64, 0x680000, 1024};
    constexpr Geometry clamshell64{512, 16, 32, 0x6a0000, 4096};
    constexpr Geometry clamshell128{512, 16, 32, 0x6a0000, 8192};
    static_assert(smallPage.RawBytes() == spitzNandRawSize && smallPage.DbkBytes() == spitzNandDbkSize);
    static_assert(largePage.RawBytes() == spitzLargeNandRawSize && largePage.DbkBytes() == spitzLargeNandDbkSize);
    static_assert(clamshell64.RawBytes() == spitzClamshell64RawSize && clamshell64.DbkBytes() == spitzClamshell64DbkSize);
    static_assert(clamshell128.RawBytes() == spitzClamshell128RawSize && clamshell128.DbkBytes() == spitzClamshell128DbkSize);
    static_assert(clamshell128.RawBytes() == largePage.RawBytes());
    static_assert(clamshell128.BootBlocks() * clamshell128.BlockBytes() ==
                  largePage.BootBlocks() * largePage.BlockBytes());

    const Geometry* dbkGeometry(size_t size) {
        for (const auto* geometry : {&smallPage, &largePage, &clamshell64, &clamshell128})
            if (size == geometry->DbkBytes()) return geometry;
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

    bool validDbkRecord(const uint8_t* record, const Geometry& geometry, uint32_t block) {
        const auto* tag = record + 4;
        return read32(record) == block * geometry.BlockData() &&
            (!std::memcmp(tag, "[GL]", 4) || !std::memcmp(tag, "[GP]", 4) || !std::memcmp(tag, "[E] ", 4));
    }

    const uint8_t* dbkRecord(const uint8_t* data, const Geometry& geometry, uint32_t block) {
        const auto* record = data + headerBytes + block * geometry.DbkRecordBytes();
        return validDbkRecord(record, geometry, block) ? record + headerBytes : nullptr;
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

    const Geometry* smallPageModelGeometry(SpitzNandModel model) {
        switch (model) {
            case SpitzNandModel::slC700:
            case SpitzNandModel::slC750:
            case SpitzNandModel::slB500:
            case SpitzNandModel::sl5600:
                return &clamshell64;
            case SpitzNandModel::slC760:
            case SpitzNandModel::slC860:
                return &clamshell128;
            default:
                return nullptr;
        }
    }

    bool modelMatchesGeometry(SpitzNandModel model, const Geometry& geometry) {
        if (model == SpitzNandModel::sl6000) return &geometry == &clamshell64;
        const auto* expected = smallPageModelGeometry(model);
        if (expected) return expected == &geometry;
        return &geometry == &smallPage || &geometry == &largePage;
    }

    bool readPartitions(const BootImage& image, const Geometry& geometry, uint32_t address,
                        SpitzNandInfo& out) {
        std::array<uint8_t, 48> table;
        if (!image.Read(address, table.size(), table.data())) return false;
        const auto* boot = table.data();
        const auto* root = boot + 16;
        const auto* home = root + 16;
        const uint32_t rootEnd = read32(root + 4);
        const uint32_t flashBytes = geometry.blocks * geometry.BlockData();
        const uint32_t homeEnd = read32(home + 4);
        // The C760 and C860 stock table stops at 64 MiB. Linux takes home to the end of the chip.
        const bool validHomeEnd = homeEnd == flashBytes ||
                                  (&geometry == &clamshell128 && homeEnd == 0x4000000 && rootEnd < homeEnd);
        if (std::memcmp(boot + 8, "BOOT", 4) || std::memcmp(root + 8, "FSRO", 4) ||
            std::memcmp(home + 8, "FSRW", 4) || read32(boot) != 0 ||
            read32(boot + 4) != bootBytes || read32(root) != bootBytes ||
            rootEnd <= bootBytes || rootEnd >= flashBytes || rootEnd % geometry.BlockData() ||
            read32(home) != rootEnd || !validHomeEnd)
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
        if (!std::memcmp(name, "SL-C700", 8)) return SpitzNandModel::slC700;
        if (!std::memcmp(name, "SL-C750", 8)) return SpitzNandModel::slC750;
        if (!std::memcmp(name, "SL-C760", 8)) return SpitzNandModel::slC760;
        if (!std::memcmp(name, "SL-C860", 8)) return SpitzNandModel::slC860;
        if (!std::memcmp(name, "SL-B500", 8)) return SpitzNandModel::slB500;
        if (!std::memcmp(name, "SL-5600", 8)) return SpitzNandModel::sl5600;
        return SpitzNandModel::unknown;
    }

    const Geometry* rawGeometry(const uint8_t* raw, size_t size) {
        if (size == spitzNandRawSize) return &smallPage;
        if (size == spitzClamshell64RawSize) return &clamshell64;
        if (size != spitzLargeNandRawSize) return nullptr;

        // Small-page C760/C860 raw NAND and the later large-page NAND have the same size.
        BootImage image(raw, clamshell128, false);
        image.MapBlocks();
        return smallPageModelGeometry(readModel(image)) ? &clamshell128 : &largePage;
    }

    bool readInfo(const BootImage& image, const Geometry& geometry, SpitzNandInfo& info) {
        const auto model = readModel(image);
        if (!modelMatchesGeometry(model, geometry)) return false;
        SpitzNandInfo first, second;
        const bool validFirst = readPartitions(image, geometry, 0x60000, first);
        const bool validSecond = readPartitions(image, geometry, 0x64000, second);
        if ((!validFirst && !validSecond) ||
            (validFirst && validSecond && first.rootBytes != second.rootBytes))
            return false;
        info = validFirst ? first : second;
        info.model = model;
        return true;
    }
}

size_t spitzNandBootPrefixSize(size_t imageSize) {
    for (const auto* geometry : {&smallPage, &largePage, &clamshell64})
        if (imageSize == geometry->RawBytes())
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
    const auto& geometry = dbk ? *dbk : *rawGeometry(data, imageSize);
    BootImage image(data, geometry, dbk != nullptr);
    return image.MapBlocks() && readInfo(image, geometry, info);
}

bool spitzReadNandInfo(const uint8_t* data, size_t size, SpitzNandInfo& info) {
    return spitzReadNandInfoFromPrefix(data, size, size, info);
}

bool spitzPoodleHomeIsBlank(const uint8_t* raw, size_t size, const SpitzNandInfo& info) {
    if (!raw || size != clamshell64.RawBytes() ||
        (info.model != SpitzNandModel::slB500 && info.model != SpitzNandModel::sl5600))
        return false;

    const uint64_t start = uint64_t(info.bootBytes) + info.rootBytes;
    const uint64_t end = start + info.homeBytes;
    if (!info.bootBytes || !info.rootBytes || !info.homeBytes ||
        info.bootBytes % clamshell64.BlockData() || start % clamshell64.BlockData() ||
        end != uint64_t(clamshell64.blocks) * clamshell64.BlockData())
        return false;

    const size_t pageData = clamshell64.pageData, pageSize = clamshell64.PageBytes();
    for (size_t page = start / pageData; page < end / pageData; ++page) {
        const auto* data = raw + page * pageSize;
        if (std::any_of(data, data + pageData, [](uint8_t value) { return value != 0xff; }))
            return false;
    }
    return true;
}

bool spitzValidateNandFile(size_t size, DeviceType5 model, SpitzNandReader read, void* context) {
    const size_t prefixSize = spitzNandBootPrefixSize(size);
    if (!prefixSize || !deviceTypeIsZaurusNand5(model)) return false;
    const auto* dbk = dbkGeometry(size);
    if (model == deviceTypeSpitz) {
        if (size == spitzNandRawSize) return true;
        if (dbk != &smallPage) return false;
        std::array<uint8_t, headerBytes> header;
        if (!read(context, 0, header.data(), header.size()) || !validDbkHeader(header.data(), *dbk))
            return false;
    } else {
        if (deviceTypeIsSpitz5(model) && size != spitzLargeNandRawSize && dbk != &largePage)
            return false;
        std::vector<uint8_t> prefix(prefixSize);
        SpitzNandInfo info;
        if (!read(context, 0, prefix.data(), prefix.size()) ||
            !spitzReadNandInfoFromPrefix(prefix.data(), prefix.size(), size, info) ||
            spitzNandDevice(info.model) != model) return false;
    }
    if (!dbk) return true;
    for (uint32_t block = 0; block < dbk->blocks; ++block) {
        std::array<uint8_t, 8> record;
        if (!read(context, headerBytes + block * dbk->DbkRecordBytes(), record.data(), record.size()) ||
            !validDbkRecord(record.data(), *dbk, block)) return false;
    }
    return true;
}

bool spitzImportDbk(const uint8_t* data, size_t size, std::vector<uint8_t>& raw) {
    const auto* format = dbkGeometry(size);
    if (!data || !format || !validDbkHeader(data, *format)) return false;
    const auto& geometry = *format;
    if (format == &clamshell64 || format == &clamshell128) {
        BootImage boot(data, geometry, true);
        SpitzNandInfo info;
        if (!boot.MapBlocks() || !readInfo(boot, geometry, info)) return false;
    }
    const uint32_t pageBytes = geometry.PageBytes();
    const uint32_t blockBytes = geometry.BlockBytes();

    std::vector<uint8_t> image(geometry.RawBytes());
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
    if (!raw) return false;
    const auto* geometry = rawGeometry(raw, size);
    if (!geometry) return false;
    BootImage image(raw, *geometry, false);
    if (!image.MapBlocks() || !modelMatchesGeometry(readModel(image), *geometry)) return false;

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
    if (!raw) return false;
    const auto* geometry = rawGeometry(raw, size);
    if (!geometry) return false;
    BootImage image(raw, *geometry, false);
    if (!image.MapBlocks() || !modelMatchesGeometry(readModel(image), *geometry)) return false;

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
    if (!raw) return false;
    const auto* geometry = rawGeometry(raw, size);
    if (!geometry) return false;
    BootImage image(raw, *geometry, false);
    return image.MapBlocks() && modelMatchesGeometry(readModel(image), *geometry) && hasMaintenance(image);
}

SpitzMaintenanceCopy spitzCopyMaintenance(std::vector<uint8_t>& raw, const uint8_t* dbk, size_t dbkSize) {
    const auto* geometry = rawGeometry(raw.data(), raw.size());
    if (!geometry) return SpitzMaintenanceCopy::badNand;
    const auto* dbkFormat = dbk ? dbkGeometry(dbkSize) : nullptr;
    if (!dbkFormat) return SpitzMaintenanceCopy::badDbk;
    if (dbkFormat != geometry) return SpitzMaintenanceCopy::otherModel;

    BootImage target(raw.data(), *geometry, false), source(dbk, *geometry, true);
    if (!target.MapBlocks()) return SpitzMaintenanceCopy::badNand;
    if (!source.MapBlocks()) return SpitzMaintenanceCopy::badDbk;
    const auto model = readModel(target);
    if (model == SpitzNandModel::unknown || !modelMatchesGeometry(model, *geometry) || readModel(source) != model) return SpitzMaintenanceCopy::otherModel;
    if (!hasMaintenance(source)) return SpitzMaintenanceCopy::noMaintenance;

    const uint32_t blockData = geometry->BlockData();
    std::vector<uint32_t> logicalBlocks;
    for (uint32_t logical = 0; logical < spitzLoaderSize / blockData; ++logical) logicalBlocks.push_back(logical);
    const uint32_t versionBlock = versionOffset / blockData;
    logicalBlocks.push_back(versionBlock);
    // Corgi's version entries leave one unmapped block between the maintenance kernel and initrd.
    const uint32_t kernelEnd = smallPageModelGeometry(model) ? 0x35c000 : maintenanceInitrdOffset;
    for (uint32_t offset = maintenanceKernelOffset; offset < kernelEnd; offset += blockData)
        logicalBlocks.push_back(offset / blockData);
    for (uint32_t logical = maintenanceInitrdOffset / blockData; logical < geometry->LogicalBlocks(); ++logical)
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
