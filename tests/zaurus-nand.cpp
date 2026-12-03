#include "spitz_font_rom.h"
#include "device_profile5.h"
#include "spitz_nand.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <vector>

#include "mem.h"
#include "memory_buffer.h"
#include "nand.h"
#include "soc_PXA.h"

namespace {
constexpr uint32_t base = 0x0c000000;
constexpr uint32_t bootSize = 7 * 1024 * 1024;
constexpr uint32_t kernelOffset = 0xe0000;
constexpr size_t dbkHeaderSize = 16;

void store32(uint8_t* out, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) out[i] = value >> (i * 8);
}

struct Backup {
    Backup(bool large)
        : pageBytes(large ? 2048 : 512), spareBytes(pageBytes / 32),
          pagesPerBlock(large ? 64 : 32), blockBytes(pagesPerBlock * pageBytes),
          recordBytes(dbkHeaderSize + pagesPerBlock * (pageBytes + spareBytes)),
          bytes(large ? spitzLargeNandDbkSize : spitzNandDbkSize, 0xff) {
        std::memcpy(bytes.data(), "[I]JFFS2TOP:", 12);
        store32(bytes.data() + 12, large ? 0x680000 : 0x6a0000);
        for (unsigned block = 0; block < 1024; ++block) {
            store32(Record(block), block * blockBytes);
            std::memcpy(Record(block) + 4, "[GP]", 4);
        }
    }

    uint8_t* Record(unsigned physical) {
        return bytes.data() + dbkHeaderSize + physical * recordBytes;
    }

    uint8_t* Spare(unsigned physical) {
        return Record(physical) + dbkHeaderSize + blockBytes;
    }

    unsigned Physical(unsigned logical) const { return bootSize / blockBytes - 1 - logical; }

    void Tag(unsigned physical, unsigned logical) {
        std::memcpy(Record(physical) + 4, "[GL]", 4);
        auto* spare = Spare(physical);
        if (pageBytes == 2048) spare[4] = 0x7f;  // This is part of the bad-block marker only on small pages.
        const uint16_t base = 0x1000 | (logical << 1);
        const uint16_t tag = base | __builtin_parity(base);
        for (unsigned i = 8; i < 14; i += 2) {
            spare[i] = tag;
            spare[i + 1] = tag >> 8;
        }
    }

    void WriteLogical(unsigned offset, const uint8_t* data, size_t size) {
        while (size) {
            const unsigned logical = offset / blockBytes;
            const unsigned column = offset % blockBytes;
            const size_t count = std::min<size_t>(size, blockBytes - column);
            const unsigned physical = Physical(logical);
            Tag(physical, logical);
            std::memcpy(Record(physical) + dbkHeaderSize + column, data, count);
            data += count;
            size -= count;
            offset += count;
        }
    }

    void WriteParts(unsigned offset, uint32_t rootSize) {
        std::array<uint8_t, 48> table{};
        const uint32_t diskSize = blockBytes * 1024;
        const uint32_t rootEnd = bootSize + rootSize;
        store32(table.data() + 4, bootSize);
        std::memcpy(table.data() + 8, "BOOT", 4);
        store32(table.data() + 16, bootSize);
        store32(table.data() + 20, rootEnd);
        std::memcpy(table.data() + 24, "FSRO", 4);
        store32(table.data() + 32, rootEnd);
        store32(table.data() + 36, diskSize);
        std::memcpy(table.data() + 40, "FSRW", 4);
        WriteLogical(offset, table.data(), table.size());
    }

    const unsigned pageBytes, spareBytes, pagesPerBlock, blockBytes, recordBytes;
    std::vector<uint8_t> bytes;
};

void checkInfo(const SpitzNandInfo& info, const Backup& backup, SpitzNandModel model, unsigned rootSize) {
    assert(info.model == model && info.bootBytes == bootSize && info.rootBytes == rootSize);
    assert(info.homeBytes == 1024 * backup.blockBytes - bootSize - rootSize);
}

void controllerTest(std::vector<uint8_t>& raw) {
    auto* mem = memInit();
    MemoryBuffer buffer{};
    assert(memoryBufferAllocate(&buffer, MEMORY_BUFFER_GRANULARITY));
    Reschedule schedule{[](void*, uint32_t) {}, nullptr};
    auto* controller = spitzNandInit(mem, schedule, raw.data(), raw.size(), &buffer);
    assert(controller);
    auto* flash = spitzNandGetNand(controller);
    assert(nandPageBytes(flash) == 2112 && nandRawBytes(flash) == raw.size());

    const auto write = [&](unsigned address, uint8_t value) {
        assert(memAccess(mem, base + address, 1, true, &value));
    };
    const auto read = [&](unsigned address) {
        uint8_t value;
        assert(memAccess(mem, base + address, 1, false, &value));
        return value;
    };
    const auto readWide = [&](unsigned size) {
        std::array<uint8_t, 4> value{};
        assert(memAccess(mem, base + 0x14, size, false, value.data()));
        return value;
    };
    const auto command = [&](uint8_t value) {
        write(0x18, 0x1a);
        write(0x14, value);
    };
    const auto address = [&](std::initializer_list<uint8_t> bytes) {
        write(0x18, 0x1c);
        for (auto byte : bytes) write(0x14, byte);
        write(0x18, 0x18);
    };
    const auto drainBusy = [&]() {
        for (unsigned i = 0; i < 100 && !(read(0x18) & 0x20); ++i) nandPeriodic(flash);
        assert(read(0x18) & 0x20);
    };
    const auto readPage = [&](uint16_t column) {
        command(0x00);
        address({uint8_t(column), uint8_t(column >> 8), 0xff, 0xff});
        command(0x30);
        write(0x18, 0x18);
        drainBusy();
    };

    drainBusy();
    command(0x90);
    address({0});
    assert(read(0x14) == 0xec && read(0x14) == 0xf1);

    std::array<uint8_t, 2112> page;
    page.fill(0xff);
    for (unsigned step = 0; step < 8; ++step) page[256 * step + 3 + 25 * step] = 0xfe;
    page[2048 + 4] = 0x7f;
    page[2048 + 5] = 0x6a;
    command(0x80);
    address({0, 0, 0xff, 0xff});
    for (auto byte : page) write(0x14, byte);
    command(0x10);
    drainBusy();

    const auto checkEcc = [&](unsigned step) {
        const unsigned position = 3 + 25 * step;
        uint16_t rows = 0;
        for (unsigned bit = 0; bit < 8; ++bit)
            rows |= (1u << ((position >> bit) & 1)) << (2 * bit);
        assert(read(0x00) == (rows & 0xff) && read(0x04) == (rows >> 8));
        assert(read(0x08) == 0x15 && read(0x0c) == 0);
    };

    readPage(0);
    for (unsigned step = 0; step < 8; ++step) {
        write(0x10, 0);
        for (unsigned i = 0; i < 256; ++i) assert(read(0x14) == page[256 * step + i]);
        checkEcc(step);
    }
    const auto load32 = [&]() {
        const auto value = readWide(4);
        return uint32_t(value[0]) | uint32_t(value[1]) << 8 |
               uint32_t(value[2]) << 16 | uint32_t(value[3]) << 24;
    };
    const auto checkTerrierWord = [&](unsigned offset) {
        const uint32_t first = load32(), second = load32();
        // The Sharp driver takes bits 0–7 and 16–23 from each word.
        const uint32_t word = (first & 0xff) | ((first >> 8) & 0xff00) |
                              ((second << 16) & 0xff0000) | ((second << 8) & 0xff000000);
        for (unsigned i = 0; i < 4; ++i) assert(uint8_t(word >> (8 * i)) == page[offset + i]);
    };

    readPage(0);
    for (unsigned step = 0; step < 8; ++step) {
        write(0x10, 0);
        for (unsigned i = 0; i < 256; i += 4) checkTerrierWord(256 * step + i);
        checkEcc(step);
    }

    readPage(2048);
    for (unsigned i = 2048; i < page.size(); i += 4) checkTerrierWord(i);

    readPage(2048 + 4);
    const auto spare = readWide(2);
    assert(spare[0] == 0x7f && spare[1] == 0);
    assert(read(0x14) == 0x6a);

    command(0x60);
    address({0xff, 0xff});
    command(0xd0);
    drainBusy();
    readPage(2048 + 4);
    assert(read(0x14) == 0xff);

    spitzNandDestroy(controller);
    memoryBufferRelease(&buffer);
    memDeinit(mem);
    free(mem);
}

void fallbackFontTest() {
    std::vector<uint8_t> cs0(8u << 20, 0xff);
    assert(!frondZaurusFontRom::fillFallback(cs0.data(), cs0.size() - 1));
    assert(frondZaurusFontRom::fillFallback(cs0.data(), cs0.size()));
    assert(!frondZaurusFontRom::fillFallback(cs0.data(), cs0.size()));
    const auto read32 = [](const uint8_t* src) {
        return uint32_t(src[0]) | uint32_t(src[1]) << 8 | uint32_t(src[2]) << 16 | uint32_t(src[3]) << 24;
    };
    const auto* directory = cs0.data() + 0x80000;
    assert(std::memcmp(directory, "ROM_DATA_BLOCK", 15) == 0);
    assert(read32(directory + 16) == 1 && read32(directory + 20) == 0);
    const auto* qpf = directory + 28;
    const auto* end = qpf + read32(qpf - 4);
    assert(end < directory + 4096 && std::memcmp(qpf, "C700_QPF_DATA", 14) == 0);
    assert(read32(qpf + 16) == 7);
    const auto* records = qpf + 48;
    const uint8_t fontSizes[] = {10, 12, 16, 18, 20, 24, 36};
    for (unsigned i = 0; i < 7; ++i) {
        const auto recordOffset = read32(qpf + 20 + i * 4);
        assert(recordOffset % 4 == 0 && records + recordOffset + 4 < end);
        const auto* record = records + recordOffset;
        const auto* body = record + 4;
        const size_t bitmapBytes = body[20] * body[22];
        assert(body[0] == fontSizes[i] && body[10] == 0xff && body[11] == 0xfd && body[15] == 0);
        assert(body[1] == 0 && body[20] == (body[21] + 7) / 8);
        assert(read32(record) == 36 + bitmapBytes && body + 36 + bitmapBytes <= end);
        if (i == 0) assert(body[36] == 0xf8 && body[37] == 0x88);
    }
    assert(cs0[0] == 0xff && cs0[0x7ec000] == 0xff);
}

const char* modelName(SpitzNandModel model) {
    switch (model) {
        case SpitzNandModel::slC1000: return "SL-C1000";
        case SpitzNandModel::slC3000: return "SL-C3000";
        case SpitzNandModel::slC3100: return "SL-C3100";
        case SpitzNandModel::slC3200: return "SL-C3200";
        case SpitzNandModel::unknown: break;
    }
    return "SL-C9999";
}

void imageTest(SpitzNandModel model, bool controller) {
    const bool large = model != SpitzNandModel::slC3000;
    Backup backup(large);
    const uint32_t rootSize = (large ? 32 : 5) * 1024 * 1024;
    // The model name in the parameter area picks the device, and every model has its own profile.
    const auto* profile = deviceProfile5(spitzNandDevice(model));
    assert(profile && profile->frontend.available && profile->nandSize == backup.bytes.size() - 1025 * 16);
    const size_t rawSize = backup.bytes.size() - 1025 * 16;
    const auto device = int32_t(spitzNandDevice(model));
    assert(deviceProfileValidateFirmware5(device, 8u << 20, rawSize, false, true) == DeviceFirmwareError5::none);
    // The other page size is refused, and so is a missing explicit NAND choice.
    assert(deviceProfileValidateFirmware5(device, 8u << 20, large ? spitzNandRawSize : spitzLargeNandRawSize, false, true) == DeviceFirmwareError5::nandSize);
    assert(deviceProfileValidateFirmware5(device, 8u << 20, rawSize, false, false) == DeviceFirmwareError5::explicitNand);
    const uint32_t dbkSize = backup.bytes.size();
    const auto* dbk = backup.bytes.data();
    backup.WriteParts(0x60000, rootSize);
    backup.WriteParts(0x64000, rootSize);
    std::array<uint8_t, 0x40> param{};
    std::memcpy(param.data(), "SHARP SL-series ", 16);
    std::memcpy(param.data() + 0x30, modelName(model), 9);
    backup.WriteLogical(0x68000, param.data(), param.size());

    std::vector<uint8_t> expected(backup.blockBytes * 2 + 13);
    for (size_t i = 0; i < expected.size(); ++i) expected[i] = (i / 313) % 251;
    store32(expected.data() + 0x24, 0x016f2818);
    store32(expected.data() + 0x28, 0x1000);
    store32(expected.data() + 0x2c, 0x1000 + expected.size());
    backup.WriteLogical(kernelOffset, expected.data(), expected.size());
    // The kernel spans several remapped blocks. A third damaged tag copy is harmless.
    const unsigned kernelBlock = kernelOffset / backup.blockBytes;
    backup.Spare(backup.Physical(kernelBlock))[12] ^= 0x20;
    // A physical bad block with the same tag must not hide the good block.
    backup.Tag(0, kernelBlock);
    backup.Spare(0)[large ? 0 : 4] = 0;

    const size_t prefixSize = spitzNandBootPrefixSize(dbkSize);
    assert(prefixSize > 0 && prefixSize < dbkSize);
    SpitzNandInfo info;
    assert(!spitzReadNandInfoFromPrefix(dbk, prefixSize - 1, dbkSize, info));
    assert(spitzReadNandInfoFromPrefix(dbk, prefixSize, dbkSize, info));
    checkInfo(info, backup, model, rootSize);

    // Distinguish boot metadata reads from validating a complete DBK.
    auto* lateRecord = backup.Record(1000) + 4;
    lateRecord[0] = 0;
    std::vector<uint8_t> raw{0x7a};
    assert(!spitzImportDbk(dbk, dbkSize, raw) && raw.size() == 1 && raw[0] == 0x7a);
    std::memcpy(lateRecord, "[E] ", 4);
    backup.Spare(1000)[3] = 0x5a;
    assert(spitzImportDbk(dbk, dbkSize, raw));
    const size_t rawBlockBytes = backup.pagesPerBlock * (backup.pageBytes + backup.spareBytes);
    assert(raw[1000 * rawBlockBytes + backup.pageBytes + 3] == 0x5a);
    assert(spitzReadNandInfo(raw.data(), raw.size(), info));
    checkInfo(info, backup, model, rootSize);

    std::vector<uint8_t> kernel;
    assert(spitzExtractKernel(raw.data(), raw.size(), kernel) && kernel == expected);
    // A good duplicate of one partition table can cover a missing copy.
    const uint8_t invalid = 'X';
    backup.WriteLogical(0x60008, &invalid, 1);
    assert(spitzReadNandInfo(dbk, dbkSize, info));
    checkInfo(info, backup, model, rootSize);
    // Two usable but conflicting tables cannot both describe this disk.
    backup.WriteParts(0x60000, rootSize + backup.blockBytes);
    assert(!spitzReadNandInfo(dbk, dbkSize, info));
    // Valid duplicate FTL claims for the kernel are ambiguous.
    backup.Tag(1, kernelBlock);
    assert(spitzImportDbk(dbk, dbkSize, raw));
    assert(!spitzExtractKernel(raw.data(), raw.size(), kernel) && kernel == expected);

    if (controller) controllerTest(raw);
}
}  // namespace

// A parameter area that names no Sharp model is read as unknown and has no device.
void unknownModelTest() {
    Backup backup(true);
    backup.WriteParts(0x60000, 32 * 1024 * 1024);
    backup.WriteParts(0x64000, 32 * 1024 * 1024);
    std::array<uint8_t, 0x40> param{};
    std::memcpy(param.data(), "SHARP SL-series ", 16);
    std::memcpy(param.data() + 0x30, "SL-C3500", 9);
    backup.WriteLogical(0x68000, param.data(), param.size());
    SpitzNandInfo info;
    assert(spitzReadNandInfo(backup.bytes.data(), backup.bytes.size(), info));
    assert(info.model == SpitzNandModel::unknown && spitzNandDevice(info.model) == deviceTypeInvalid);
    // A backup of the wrong size is not a Zaurus NAND at all.
    assert(!spitzReadNandInfo(backup.bytes.data(), backup.bytes.size() - 1, info));
    assert(spitzNandBootPrefixSize(backup.bytes.size() - 1) == 0);
}


// Update mode starts Sharp's NAND loader (logical 0) at 0x210000 in the state the PROM leaves:
// SVC mode, MMU on with the section table at 0xa1ff0000, PSPR clear. The stub stores what it sees.
constexpr uint32_t loaderResults = 0xa0200000;

uint32_t readPhysical(SocPXA& soc, uint32_t address) {
    uint32_t value = 0;
    assert(memAccess(cpuGetMem(soc.GetCpu()), address, 4, false, &value));
    return value;
}

void runLoaderStub(SocPXA& soc) {
    for (unsigned i = 0; i < 100 && readPhysical(soc, loaderResults + 28) != 0x55; ++i) soc.Run(20000, 1000000);
    const auto result = [&](unsigned index) { return readPhysical(soc, loaderResults + index * 4); };
    assert(result(7) == 0x55);
    assert(result(0) == 0x5877);             // control: MMU, caches, high-vector bit clear
    assert(result(1) == 0xa1ff0000);         // TTB
    assert(result(2) == 1);                  // DACR: domain 0 client
    assert((result(3) & 0xff) == 0x93);      // SVC, IRQ masked
    assert(result(4) == 0);                  // PSPR
    assert(result(5) == 0xa0200c0e);         // the section holding 0x210000: RAM, cached and buffered
    assert(result(6) == 0x01effdac);         // sp
}

// The maintenance zImage header at 0x220000 and INITRD.GZ's gzip magic at 0x360000.
void writeMaintenanceKernel(Backup& backup) {
    uint8_t magic[4];
    store32(magic, 0x016f2818);
    backup.WriteLogical(0x220024, magic, sizeof(magic));
    const uint8_t gzip[] = {0x1f, 0x8b, 0x08, 0x08};
    backup.WriteLogical(0x360000, gzip, sizeof(gzip));
}

void writeModel(Backup& backup, const char* name) {
    std::array<uint8_t, 0x40> param{};
    std::memcpy(param.data(), "SHARP SL-series ", 16);
    std::memcpy(param.data() + 0x30, name, 9);
    backup.WriteLogical(0x68000, param.data(), param.size());
}

// Reads logical boot-area bytes from a raw NAND by its spare tags.
std::vector<uint8_t> readRawLogical(const std::vector<uint8_t>& raw, bool large, uint32_t offset, size_t size) {
    const unsigned page = large ? 2048 : 512, spare = page / 32, pages = large ? 64 : 32;
    const unsigned blockData = page * pages, blockBytes = pages * (page + spare);
    std::vector<int> physical(1024, -1);
    for (unsigned block = 0; block < bootSize / blockData; ++block) {
        const auto* tag = raw.data() + block * blockBytes + page + 8;
        const unsigned value = tag[0] | tag[1] << 8;
        if ((value & 0xf000) != 0x1000) continue;
        assert(physical[(value >> 1) & 0x3ff] < 0);  // one block for each logical block
        physical[(value >> 1) & 0x3ff] = block;
    }
    std::vector<uint8_t> out;
    for (uint32_t at = offset; at < offset + size; ++at) {
        const int block = physical[at / blockData];
        const unsigned column = at % blockData;
        out.push_back(block < 0 ? 0xff
                                : raw[block * blockBytes + column / page * (page + spare) + column % page]);
    }
    return out;
}

// A same-model DBK gives an updater-built NAND MAINTE.BIN, the maintenance zImage and INITRD.GZ with
// their version entries; nothing else in the NAND changes.
void maintenanceCopyTest(bool large) {
    const char* model = large ? "SL-C3100" : "SL-C3000";
    const uint32_t logicalBytes = large ? 0x680000 : 0x6a0000;
    Backup donor(large);
    writeModel(donor, model);
    donor.WriteParts(0x60000, 0x2000000);
    std::vector<uint8_t> pattern(logicalBytes);
    uint32_t seed = 1;
    for (auto& byte : pattern) {
        seed = seed * 1103515245u + 12345u;
        byte = seed >> 24;
    }
    pattern[3] = 0xea;  // the loader's branch
    donor.WriteLogical(0, pattern.data(), spitzLoaderSize);
    donor.WriteLogical(0x220000, pattern.data() + 0x220000, logicalBytes - 0x220000);
    writeMaintenanceKernel(donor);
    std::array<uint8_t, 8 * 0x30> versions;
    versions.fill(0);
    for (unsigned id = 1; id <= 8; ++id) {
        auto* entry = versions.data() + (id - 1) * 0x30;
        store32(entry, 0xaa55aa55);
        std::memcpy(entry + 4, "PART", 4);
        store32(entry + 16, id);
    }
    donor.WriteLogical(0x48000, versions.data(), versions.size());
    donor.WriteLogical(0x41000, reinterpret_cast<const uint8_t*>("DONOR"), 5);
    std::vector<uint8_t> donorRaw;
    assert(spitzImportDbk(donor.bytes.data(), donor.bytes.size(), donorRaw));

    for (const bool mapped : {false, true}) {
        // mapped: every logical block is written, erased where the updater has nothing, like
        // tools/create-zaurus-nand.py; otherwise the blocks for update mode are missing.
        Backup nand(large);
        if (mapped) {
            const std::vector<uint8_t> erased(logicalBytes, 0xff);
            nand.WriteLogical(0, erased.data(), erased.size());
            nand.WriteLogical(0x41000, reinterpret_cast<const uint8_t*>("OWN"), 3);
        }
        writeModel(nand, model);
        nand.WriteParts(0x60000, 0x2000000);
        nand.WriteLogical(kernelOffset, pattern.data() + 0x1000, 0x1000);
        std::vector<uint8_t> raw;
        assert(spitzImportDbk(nand.bytes.data(), nand.bytes.size(), raw));
        const auto before = raw;
        assert(!spitzHasUpdateMode(raw.data(), raw.size()));

        // Another model, another page size or a NAND without update mode in the DBK are refused.
        Backup other(large);
        writeModel(other, large ? "SL-C3200" : "SL-C1000");
        assert(spitzCopyMaintenance(raw, other.bytes.data(), other.bytes.size()) ==
               SpitzMaintenanceCopy::otherModel);
        Backup wrongSize(!large);
        assert(spitzCopyMaintenance(raw, wrongSize.bytes.data(), wrongSize.bytes.size()) ==
               SpitzMaintenanceCopy::otherModel);
        assert(spitzCopyMaintenance(raw, nand.bytes.data(), nand.bytes.size()) ==
               SpitzMaintenanceCopy::noMaintenance);
        assert(raw == before);

        assert(spitzCopyMaintenance(raw, donor.bytes.data(), donor.bytes.size()) == SpitzMaintenanceCopy::copied);
        assert(spitzHasUpdateMode(raw.data(), raw.size()));
        assert(readRawLogical(raw, large, 0, spitzLoaderSize) == readRawLogical(donorRaw, large, 0, spitzLoaderSize));
        assert(readRawLogical(raw, large, 0x220000, logicalBytes - 0x220000) ==
               readRawLogical(donorRaw, large, 0x220000, logicalBytes - 0x220000));
        const auto version = readRawLogical(raw, large, 0x48000, versions.size());
        for (unsigned id = 1; id <= 8; ++id) {
            const bool copied = id == 1 || id == 3 || id == 4;
            const auto* entry = version.data() + (id - 1) * 0x30;
            if (copied) assert(std::equal(entry, entry + 0x30, versions.data() + (id - 1) * 0x30));
            else assert(std::all_of(entry, entry + 0x30, [](uint8_t b) { return b == 0xff; }));
        }
        const auto own = readRawLogical(raw, large, 0x41000, 5);
        assert(mapped ? std::equal(own.begin(), own.begin() + 3, "OWN")
                      : std::all_of(own.begin(), own.end(), [](uint8_t b) { return b == 0xff; }));
        assert(readRawLogical(raw, large, kernelOffset, 0x1000) ==
               std::vector<uint8_t>(pattern.data() + 0x1000, pattern.data() + 0x2000));
        assert(readRawLogical(raw, large, 0x60000, 0x10000) == readRawLogical(before, large, 0x60000, 0x10000));
        // Past the boot area nothing changes.
        assert(std::equal(raw.begin() + bootSize / 32 * 33, raw.end(),
                          before.begin() + bootSize / 32 * 33));
        if (large) {
            // Sharp's ECC and tag, checked against tools/create-zaurus-nand.py, on the first page of
            // logical block 1 (the pattern from seed 1, past the changed branch byte).
            const uint8_t expected[] = {
                0xff, 0xfc, 0xc3, 0xcf, 0xff, 0xfc, 0x0c, 0xff, 0x02, 0x10, 0x02, 0x10, 0x02, 0x10, 0xff, 0xff,
                0xff, 0xa5, 0x6b, 0x3c, 0xff, 0x99, 0xcf, 0xc3, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                0xff, 0xa5, 0x9b, 0x96, 0xff, 0xa9, 0xa6, 0xa7, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                0xff, 0x33, 0xc3, 0x5a, 0xff, 0xf0, 0x69, 0x97, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
            bool found = false;
            for (unsigned block = 0; block < bootSize / 0x20000; ++block) {
                const auto* spare = raw.data() + block * 64 * 2112 + 2048;
                if (spare[8] != 0x02 || spare[9] != 0x10) continue;
                assert(std::equal(std::begin(expected), std::end(expected), spare));
                found = true;
            }
            assert(found);
        }
    }
}

void loaderTest() {
    Backup backup(true);
    std::array<uint8_t, 0x40> param{};
    std::memcpy(param.data(), "SHARP SL-series ", 16);
    std::memcpy(param.data() + 0x30, "SL-C1000 ", 9);
    backup.WriteLogical(0x68000, param.data(), param.size());
    std::vector<uint8_t> raw;
    assert(spitzImportDbk(backup.bytes.data(), backup.bytes.size(), raw));
    std::vector<uint8_t> rom(8u << 20, 0xff);
    {
        // Without a loader there is no update mode.
        SocPXA soc(deviceTypeAkita, 64u << 20, rom.data(), rom.size(), raw.data(), raw.size(), -1, 2, true);
        assert(!soc.SpitzUpdateModeAvailable() && !soc.RequestSpitzUpdateMode());
    }
    constexpr uint32_t stub[] = {
        0xea000000, 0xffffffff,  // b 0x08
        0xe3a00602,              // mov r0, #0x200000
        0xee111f10, 0xe5801000,  // control
        0xee121f10, 0xe5801004,  // TTB
        0xee131f10, 0xe5801008,  // DACR
        0xe10f1000, 0xe580100c,  // CPSR
        0xe3a02101, 0xe382260f, 0xe5921008, 0xe5801010,  // PSPR at 0x40f00008
        0xee122f10, 0xe242220a, 0xe5921008, 0xe5801014,  // section entry 2, through VA 0 = 0xa0000000
        0xe580d018,              // sp
        0xe3a01055, 0xe580101c,  // done
        0xeafffffe,
    };
    std::vector<uint8_t> code(spitzLoaderSize);  // the loader area spans two large-page blocks
    for (size_t i = 0; i < std::size(stub); ++i) store32(code.data() + i * 4, stub[i]);
    backup.WriteLogical(0, code.data(), code.size());
    assert(spitzImportDbk(backup.bytes.data(), backup.bytes.size(), raw));
    assert(!spitzHasUpdateMode(raw.data(), raw.size()));  // the loader alone isn't update mode
    writeMaintenanceKernel(backup);
    assert(spitzImportDbk(backup.bytes.data(), backup.bytes.size(), raw));
    assert(spitzHasUpdateMode(raw.data(), raw.size()));
    std::vector<uint8_t> loader;
    assert(spitzReadLoader(raw.data(), raw.size(), loader) && loader.size() == spitzLoaderSize &&
           std::equal(code.begin(), code.end(), loader.begin()));

    SocPXA soc(deviceTypeAkita, 64u << 20, rom.data(), rom.size(), raw.data(), raw.size(), -1, 2, false, false, true);
    runLoaderStub(soc);
    // Asked for at run time, update mode takes the next reset.
    uint32_t zero = 0;
    assert(memAccess(cpuGetMem(soc.GetCpu()), loaderResults + 28, 4, true, &zero));
    assert(soc.RequestSpitzUpdateMode());
    soc.Reset();
    runLoaderStub(soc);
}

int main() {
    fallbackFontTest();
    imageTest(SpitzNandModel::slC3000, false);
    imageTest(SpitzNandModel::slC3100, true);
    imageTest(SpitzNandModel::slC1000, false);
    imageTest(SpitzNandModel::slC3200, false);
    unknownModelTest();
    loaderTest();
    maintenanceCopyTest(true);
    maintenanceCopyTest(false);
    puts("Sharp NAND backup, FTL, partition, large-page controller and update mode loader tests passed.");
}
