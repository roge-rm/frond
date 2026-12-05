#include "device_emulator_nor.h"

#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>

namespace {
uint16_t readWord(const DeviceEmulatorNor& nor, uint32_t address) {
    uint8_t data[2]{};
    assert(nor.read(address, sizeof(data), data));
    return uint16_t(data[0] | (data[1] << 8));
}

void writeWord(DeviceEmulatorNor& nor, uint32_t address, uint16_t value) {
    const uint8_t data[] = {uint8_t(value), uint8_t(value >> 8)};
    assert(nor.write(address, sizeof(data), data));
}

void unlock(DeviceEmulatorNor& nor, uint8_t command) {
    writeWord(nor, 0xaaa0, 0xaa);
    writeWord(nor, 0x5550, 0x55);
    writeWord(nor, 0xaaa0, command);
}

void erase(DeviceEmulatorNor& nor, uint32_t address, uint8_t command) {
    unlock(nor, 0x80);
    writeWord(nor, 0xaaa0, 0xaa);
    writeWord(nor, 0x5550, 0x55);
    writeWord(nor, address, command);
}
}  // namespace

int main() {
    DeviceEmulatorNor nor(32u << 20);
    std::array<uint8_t, 32> image{};
    for (unsigned i = 0; i < image.size(); ++i) image[i] = uint8_t(i);
    assert(nor.load(0, image.data(), image.size()));
    std::array<uint8_t, 32> got{};
    assert(nor.read(0, got.size(), got.data()) && got == image);
    assert(readWord(nor, 0x20000) == 0xffff);
    assert(!nor.load(nor.size() - 1, image.data(), image.size()));
    assert(!nor.read(nor.size() - 1, got.size(), got.data()));
    const uint8_t byte = 0;
    assert(!nor.write(nor.size(), 1, &byte));

    // Query at a word address on the x16 bus.
    writeWord(nor, 0xaa, 0x98);
    assert(!nor.arrayMode());
    assert(readWord(nor, 0x20) == 'Q' && readWord(nor, 0x22) == 'R' && readWord(nor, 0x24) == 'Y');
    assert(readWord(nor, 0x26) == 2 && readWord(nor, 0x4e) == 25 && readWord(nor, 0x58) == 4);
    // 511 uniform 64 KiB sectors after the 64 KiB group of bottom boot sectors.
    assert(readWord(nor, 0x72) == 0xfe && readWord(nor, 0x74) == 1);
    assert(readWord(nor, 0x76) == 0 && readWord(nor, 0x78) == 1);
    writeWord(nor, 0, 0xf0);
    assert(nor.arrayMode() && readWord(nor, 0) == 0x0100);

    // Device Emulator's unlock addresses and its AMD bottom boot part ID.
    unlock(nor, 0x90);
    assert(!nor.arrayMode());
    assert(readWord(nor, 0) == 0x0001 && readWord(nor, 2) == 0x225b);
    nor.reset();
    assert(nor.arrayMode() && readWord(nor, 2) == 0x0302);

    // An incomplete sequence leaves the data unchanged.
    writeWord(nor, 0xaaa0, 0xaa);
    writeWord(nor, 0x5550, 0);
    writeWord(nor, 0x20000, 0x55aa);
    assert(readWord(nor, 0x20000) == 0xffff);

    // Program data is also the completed polling value.
    unlock(nor, 0xa0);
    writeWord(nor, 0x20000, 0xabf0);
    assert(nor.arrayMode() && readWord(nor, 0x20000) == 0xabf0);
    unlock(nor, 0xa0);
    writeWord(nor, 0x20000, 0x1350);
    assert(!nor.arrayMode());
    assert((readWord(nor, 0x20000) & 0xe0) == 0xa0);
    writeWord(nor, 0, 0xf0);
    assert(readWord(nor, 0x20000) == (0xabf0 & 0x1350));

    // An address inside a sector erases the whole sector and leaves its neighbour.
    writeWord(nor, 0xaaa, 0xaa);
    writeWord(nor, 0x554, 0x55);
    writeWord(nor, 0xaaa, 0xa0);
    writeWord(nor, 0x30000, 0x1234);
    erase(nor, 0x20002, 0x30);
    assert(readWord(nor, 0x20000) == 0xffff && readWord(nor, 0x30000) == 0x1234);
    assert(nor.load(0x4000, image.data(), image.size()));
    assert(nor.load(0x6000, image.data(), image.size()));
    erase(nor, 0x4100, 0x30);
    assert(readWord(nor, 0x4000) == 0xffff && readWord(nor, 0x6000) == 0x0100);

    erase(nor, 0xaaa0, 0x10);
    assert(readWord(nor, 0) == 0xffff && readWord(nor, 0x30000) == 0xffff);
    std::puts("device emulator NOR: ok");
}
