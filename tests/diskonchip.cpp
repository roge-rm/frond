#include "mmiodev_DiskOnChip.h"
#include "nand.h"
#include "memory_buffer.h"
#include "treo650_asic6.h"

#include <array>
#include <cassert>
#include <memory>
#include <vector>

namespace {
void Write(DiskOnChip& chip, uint32_t offset, uint8_t value) {
    assert(chip.Access(offset, 1, true, &value));
}

uint16_t Read(DiskOnChip& chip, uint32_t offset) {
    std::array<uint8_t, 2> bytes{};
    assert(chip.Access(offset, bytes.size(), false, bytes.data()));
    return bytes[0] | (uint16_t(bytes[1]) << 8);
}

void Address(DiskOnChip& chip, uint32_t row) {
    Write(chip, 0x1036, row);
    Write(chip, 0x1036, row >> 8);
    Write(chip, 0x1036, row >> 16);
}

void Seek(DiskOnChip& chip, uint32_t row, uint8_t column, bool upper = false) {
    Write(chip, 0x1034, upper ? 0x50 : 0x00);
    Write(chip, 0x1034, 0x60);
    Address(chip, row);
    Write(chip, 0x1034, 0x60);
    Address(chip, row | 0x40);
    Write(chip, 0x1034, 0x30);
    Write(chip, 0x1034, 0x05);
    Write(chip, 0x1036, column);
    Write(chip, 0x1034, 0xe0);
}
}

int main() {
    constexpr uint32_t row = 0x80;
    std::vector<uint8_t> image(DiskOnChip::imageSize, 0xff);
    const auto page = row * DiskOnChip::rowSize;
    image[page] = 0x12;
    image[page + 1] = 0x34;
    image[page + DiskOnChip::pageSize] = 'B';
    image[page + DiskOnChip::pageSize + 1] = 'I';
    const auto secondSpare = (row | 0x40) * DiskOnChip::rowSize + DiskOnChip::pageSize;
    image[secondSpare] = 0x56;
    image[secondSpare + 1] = 0x78;
    MemoryBuffer pageBuffer{};
    assert(memoryBufferAllocate(&pageBuffer, MEMORY_BUFFER_GRANULARITY));
    constexpr NandSpecs specs{DiskOnChip::rowSize, DiskOnChip::rowCount / DiskOnChip::rowsPerBlockPair, 7, 0, 0, {}};
    const Reschedule noSchedule{[](void*, uint32_t) {}, nullptr};
    std::unique_ptr<NAND, decltype(&nandDestroy)> storage(
        nandInit(image.data(), &pageBuffer, noSchedule, image.size(), &specs, nullptr, nullptr), nandDestroy);
    assert(storage);
    DiskOnChip chip(storage.get());
    assert(Read(chip, 0x1000) == 0x0200);
    assert(Read(chip, 0x1074) == 0xfdff);
    Write(chip, 0x1004, 0x11);
    Write(chip, 0x100c, 4);
    Write(chip, 0x1072, 0xfb);
    assert(Read(chip, 0x1004) == 0);

    Seek(chip, row, 0);
    assert(Read(chip, 0x0802) == 0x3412);
    assert(Read(chip, 0x0802) == 0xffff);
    Seek(chip, row, 0);
    Write(chip, 0x101b, 0x40);
    assert(Read(chip, 0x0802) == 0x0012);
    assert(Read(chip, 0x0802) == 0x0034);
    Write(chip, 0x101b, 0);
    Seek(chip, row, 0x80);
    assert(Read(chip, 0x0802) == 0x4942);
    Seek(chip, row, 4, true);
    assert(Read(chip, 0x0802) == 0x7856);
    Seek(chip, row, 8, true);
    assert(Read(chip, 0x0802) == 0xffaa);

    Write(chip, 0x1034, 0x22);
    Write(chip, 0x1034, 0x80);
    Write(chip, 0x1036, 0);
    Address(chip, row);
    Write(chip, 0x0800, 0x06);
    Write(chip, 0x1034, 0x10);
    assert(image[page] == 0x02);
    assert(image[page + DiskOnChip::rowSize] == 0x06);
    Write(chip, 0x1032, 0x27);
    Write(chip, 0x1034, 0x60);
    Address(chip, row);
    Write(chip, 0x1034, 0xd0);
    Seek(chip, row, 0);
    assert(Read(chip, 0x0802) == 0xffff);

    Write(chip, 0x1034, 0x22);
    Write(chip, 0x1034, 0x80);
    Write(chip, 0x1036, 0);
    Address(chip, row);
    Write(chip, 0x101b, 0x40);
    std::array<uint8_t, 2> first{0x9a, 0x00}, second{0xbc, 0x00};
    assert(chip.Access(0x0800, first.size(), true, first.data()));
    assert(chip.Access(0x0800, second.size(), true, second.data()));
    Write(chip, 0x1034, 0x10);
    assert(image[page] == 0x9a && image[page + 1] == 0xbc);

    Write(chip, 0x101b, 0);
    auto program = [&](uint32_t firstRow, bool bothPlanes) {
        Write(chip, 0x1034, 0x00);
        Write(chip, 0x1032, 0x1d);
        Write(chip, 0x1034, 0x80);
        Write(chip, 0x1036, 0);
        Address(chip, firstRow);
        Write(chip, 0x1034, 0x11);
        Write(chip, 0x1034, 0x80);
        Write(chip, 0x1036, 0);
        Address(chip, firstRow | 0x40);
        for (size_t i = 0; i < DiskOnChip::rowSize; ++i) Write(chip, 0x0800, 0xa5);
        if (bothPlanes)
            for (size_t i = 0; i < DiskOnChip::rowSize; ++i) Write(chip, 0x0800, 0x5a);
        Write(chip, 0x1034, 0x10);
    };
    auto checkRow = [&](uint32_t programmedRow, uint8_t expected) {
        for (unsigned copy = 0; copy < 2; ++copy)
            for (size_t i = 0; i < DiskOnChip::rowSize; ++i)
                assert(image[(programmedRow + copy) * DiskOnChip::rowSize + i] == expected);
    };
    // Stock addresses both planes before streaming either one page or both pages.
    program(0x100, false);
    checkRow(0x100, 0xa5);
    checkRow(0x140, 0xff);
    program(0x102, true);
    checkRow(0x102, 0xa5);
    checkRow(0x142, 0x5a);

    Write(chip, 0x1040, 0x0f);
    Write(chip, 0x1041, 0x9a);
    Seek(chip, 0x100, 0x84);
    for (size_t i = 0; i < DiskOnChip::rowSize; i += 2) assert(Read(chip, 0x0800) == 0xffff);
    assert(Read(chip, 0x1042) == 0x80);
    assert(Read(chip, 0x1048) == 0x72cf && Read(chip, 0x104a) == 0x1bfc);
    assert(Read(chip, 0x104c) == 0xc7a9 && Read(chip, 0x104e) == 0x00b9);
    Seek(chip, 0x102, 0x84);
    for (size_t i = 0; i < DiskOnChip::rowSize; i += 2) assert(Read(chip, 0x0800) == 0x5a5a);
    assert(Read(chip, 0x1042) == 0x20);
    assert(Read(chip, 0x1048) == 0);


    Treo650Asic6 asic;
    std::array<uint8_t, 2> data{0xfa, 0};
    assert(asic.Access(0x44, data.size(), true, data.data()));
    data.fill(0);
    assert(asic.Access(0x44, data.size(), false, data.data()));
    assert(data[0] == 0xfa && data[1] == 0);
    assert(!asic.Access(0x18, data.size(), false, data.data()));
    uint8_t highByte = 0x55;
    assert(asic.Access(0x45, 1, true, &highByte));
    assert(asic.Access(0x44, data.size(), false, data.data()));
    assert(data[0] == 0xfa && data[1] == 0x55);
    std::array<uint8_t, 4> word{};
    assert(asic.Access(0x44, word.size(), false, word.data()));
    assert((word == std::array<uint8_t, 4>{0xfa, 0x55, 0, 0}));
    assert(asic.Access(0x30, word.size(), false, word.data()));
    for (unsigned offset = 0x40; offset < 0x68; offset += word.size())
        assert(asic.Access(offset, word.size(), false, word.data()));

    auto writeAsic = [&](uint32_t offset, uint8_t value) {
        assert(asic.Access(offset, 1, true, &value));
    };
    auto readAsic = [&](uint32_t offset) {
        uint8_t value = 0;
        assert(asic.Access(offset, 1, false, &value));
        return value;
    };
    writeAsic(0x06, 0x80);
    writeAsic(0x00, 4);
    writeAsic(0x02, 2);
    assert(readAsic(0x00) == 4 && readAsic(0x02) == 2);
    writeAsic(0x06, 0x03);
    assert(readAsic(0x00) == 0 && readAsic(0x02) == 0);
    assert(readAsic(0x04) == 1 && readAsic(0x0a) == 0x60);

    auto readBatteryByte = [&] {
        writeAsic(0xb2, 0xff);
        return readAsic(0xb2);
    };
    writeAsic(0xb0, 1);
    writeAsic(0xb0, 0);
    writeAsic(0xb2, 0x33);
    assert(readBatteryByte() == 0x30);
    writeAsic(0xb0, 1);
    writeAsic(0xb0, 0);
    writeAsic(0xb2, 0xcc);
    writeAsic(0xb2, 0x69);
    writeAsic(0xb2, 0x0c);
    assert(readBatteryByte() == 0x69);
    assert(readBatteryByte() == 0);
    storage.reset();
    memoryBufferRelease(&pageBuffer);
}
