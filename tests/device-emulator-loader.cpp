#include "device_emulator_firmware.h"

#include <cassert>
#include <cstdio>
#include <numeric>

namespace {
using Bytes = std::vector<uint8_t>;

void put(Bytes& bytes, size_t offset, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        bytes[offset + i] = uint8_t(value >> (i * 8));
}

void append(Bytes& bytes, uint32_t value) {
    const size_t offset = bytes.size();
    bytes.resize(offset + 4);
    put(bytes, offset, value);
}

void record(Bytes& image, uint32_t address, const Bytes& payload) {
    append(image, address);
    append(image, uint32_t(payload.size()));
    append(image, std::accumulate(payload.begin(), payload.end(), uint32_t(0)));
    image.insert(image.end(), payload.begin(), payload.end());
}

Bytes bin(uint32_t start, uint32_t ramStart, uint32_t extraAddress = 0) {
    Bytes image = {'B', '0', '0', '0', 'F', 'F', '\n'};
    append(image, start);
    append(image, extraAddress ? extraAddress - start + 4 : 0x104);

    Bytes rom(0x100);
    rom[0x40] = 'E'; rom[0x41] = 'C'; rom[0x42] = 'E'; rom[0x43] = 'C';
    put(rom, 0x44, start + 0x80);
    put(rom, 0x80 + 8, start);
    put(rom, 0x80 + 12, start + 0x104);
    put(rom, 0x80 + 20, ramStart);
    put(rom, 0x80 + 68, 0x01c0);

    // The BIN records need not be in address order.
    record(image, start + 0x100, {0xfe, 0xff, 0xff, 0xea});
    record(image, start, rom);
    if (extraAddress) record(image, extraAddress, {1, 2, 3, 4});
    append(image, 0);
    append(image, start + 0x100);
    append(image, 0);
    return image;
}
}

int main() {
    deviceEmulator::BootImage boot;
    std::string error;
    auto checkRecord = [&](uint32_t va, uint32_t ramStart, uint32_t pa) {
        const auto image = bin(va, ramStart);
        assert(deviceEmulator::PlanBoot(image.data(), image.size(), boot, error));
        assert(error.empty() && boot.record && boot.entry == pa + 0x100);
        assert(boot.spans.size() == 2 && boot.spans[0].physical == pa);
        assert(boot.spans[1].physical == pa + 0x100 && boot.spans[1].size == 4);
        assert(boot.spans[1].data == image.data() + 27 && boot.spans[1].data[3] == 0xea);
    };
    checkRecord(0x80040000, 0x8c210100, 0x32040000);
    checkRecord(0x92040000, 0x92000000, 0x00040000);
    checkRecord(0x88040000, 0x80070000, 0x00040000);
    checkRecord(0x80040000, 0x80070000, 0x30040000);
    checkRecord(0x80040000, 0x7fffffff, 0x30040000);

    const auto split = bin(0x80040000, 0x80070000, 0x88000100);
    assert(deviceEmulator::PlanBoot(split.data(), split.size(), boot, error));
    assert(boot.entry == 0x30040100 && boot.spans.size() == 3);
    assert(boot.spans[2].physical == 0x100 && boot.spans[2].data[3] == 4);

    const Bytes flat = {0xfe, 0xff, 0xff, 0xea, 1, 2, 3, 4};
    assert(deviceEmulator::PlanBoot(flat.data(), flat.size(), boot, error));
    assert(!boot.record && boot.entry == 0 && boot.spans.size() == 1);
    assert(boot.spans[0].physical == 0 && boot.spans[0].data == flat.data() && boot.spans[0].size == flat.size());

    const Bytes padded = {0, 0, 0, 0, 0xfe, 0xff, 0xff, 0xea};
    assert(deviceEmulator::PlanBoot(padded.data(), padded.size(), boot, error));
    assert(!boot.record && boot.entry == 4 && boot.spans.size() == 1);
    assert(boot.spans[0].data == padded.data() && boot.spans[0].size == padded.size());

    const auto reject = [&](const Bytes& invalid) {
        assert(!deviceEmulator::PlanBoot(invalid.data(), invalid.size(), boot, error));
        assert(!error.empty() && boot.entry == 4 && boot.spans[0].data == padded.data());
    };
    reject({});
    reject({0, 0, 0, 0xea});
    reject({1, 0, 0, 0xeb, 0, 0, 0, 0});
    reject({0, 1, 0, 0, 0xea, 0, 0, 0});
    auto broken = bin(0x80040000, 0x8c210100);
    broken[23] ^= 1;  // First record's checksum.
    reject(broken);
    broken = bin(0x80040000, 0x8c210100);
    broken.pop_back();
    reject(broken);
    broken = bin(0x80040000, 0x8c210100);
    put(broken, broken.size() - 8, 0x80040102);  // Unaligned entry outside the ARM word.
    reject(broken);
    std::puts("Device Emulator loaders: ok");
}
