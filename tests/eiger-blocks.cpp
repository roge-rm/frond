#include <cassert>
#include <cstdio>
#include <cstring>

#include "clps6700.h"
#include "geofox_keys.h"
#include "geofox_pointer.h"
#include "machine_state_archive.h"
#include "psion5_board.h"
#include "osaris_board.h"

#include "revo_eeprom.h"
#include "soc_Eiger.h"

namespace {
void testBlocks(bool secondBank) {
    Windermere blocks;
    blocks.reset(0);
    Eiger eiger(blocks, secondBank);
    eiger.reset(true);
    auto read = [&](uint32_t offset, unsigned size = 4) {
        uint32_t v = 0;
        assert(eiger.access(offset, size, false, v) == WinAccess::ok);
        return v;
    };
    auto write = [&](uint32_t offset, uint32_t v, unsigned size = 4) {
        assert(eiger.access(offset, size, true, v) == WinAccess::ok);
    };
    assert(read(0x140) & (1u << 15));
    write(0x5c0, 0);
    assert(!(read(0x140) & (1u << 15)));
    write(0x40, 0xffff);
    write(0, 0xabcd, 2);
    assert(read(1, 1) == 0xab);
    assert(read(0, 2) == 0xabcd);
    write(0x200, 0x81, 1);
    assert(read(0x200) == 0x81);
    write(0x100, 0x30);  // TC1 periodic at 512 kHz.
    write(0x300, 2);
    write(0x280, (1u << winIrq::tc1) | (1u << winIrq::tick));
    blocks.advance(3, 0, 512);
    assert(eiger.irq() && (read(0x240) & (1u << winIrq::tc1)));
    write(0x6c0, 0);
    assert(!(read(0x240) & (1u << winIrq::tc1)) && eiger.pending());
    write(Eiger::tickEoi, 0);
    assert(!eiger.pending() && blocks.tickAcks == 1);
    write(Eiger::tickEoi, 0);
    assert(blocks.tickAcks == 1);
    write(0x540, 0x12345678);
    assert(read(0x542, 2) == 0x1234);
    write(0x500, 0x6091);
    assert(read(0x240) & (1u << winIrq::sspEnd));
    assert(read(0x500, 2) == 3000);
    assert(!(read(0x240) & (1u << winIrq::sspEnd)));
    write(0x500, 0x8091);
    assert(!(read(0x240) & (1u << winIrq::sspEnd)));
    write(0x4c0, 23);
    assert(blocks.uarts[0].baud() == 9600);
    write(0xb04, 0xaabbccdd);
    write(0xb05, 0x11, 1);
    assert(read(0xb04) == 0xaabb11dd);
    write(0x800, 0);
    assert(blocks.haltRequested);
    uint32_t v = 0x12345678;
    assert(eiger.access(0x304, 4, false, v) == WinAccess::unknown && v == 0x12345678);
    if (!secondBank) {
        assert(eiger.access(0x1000, 4, true, v) == WinAccess::unknown);
    } else {
        assert(read(0x1000) == 0xc);
        write(0x1000, 0x1d);
        assert(read(0x1000) == 0xd);
        write(0x2c0, 0);
        write(0x100, 1u << 12);
        WinFrame frame;
        assert(eiger.screen(false, [](uint32_t pa, void* dst, size_t size) {
            assert(pa == 0xd0000000);
            std::memset(dst, 0, size);
            return true;
        }, frame));
        write(0x1100, 1u << 8);
        write(0x1280, 1u << 12);
        assert((read(0x1240) & (1u << 12)) && eiger.irq());
        write(0x1280, 0);
        assert(!eiger.irq());
    }
}

void testLcd() {
    Windermere blocks;
    blocks.reset(0);
    Eiger eiger(blocks, false);
    eiger.reset(true);
    auto write = [&](uint32_t offset, uint32_t v) {
        assert(eiger.access(offset, 4, true, v) == WinAccess::ok);
    };
    const auto read = [](uint32_t pa, void* dst, size_t bytes) {
        assert(pa == 0xc0000000 && bytes == 16);
        std::memset(dst, 0x91, bytes);
        return true;
    };
    WinFrame frame;
    write(0x540, 0x76543210);
    write(0x580, 0xfedcba98);
    write(0x100, 1u << 12);
    for (unsigned bpp : {1, 2, 4}) {
        write(0x2c0, bpp == 1 ? 0 : bpp == 2 ? 1u << 30 : 3u << 30);
        assert(eiger.screen(false, read, frame));
        assert(frame.width == 16 && frame.height == 8 / bpp && frame.bpp == bpp);
        assert(frame.level.size() == 128 / bpp && frame.level[0] == 1);
        assert(frame.level[1] == (bpp == 4 ? 9 : 0));
    }
    const auto unexpected = [](uint32_t, void*, size_t) { assert(false); return false; };
    assert(eiger.screen(true, unexpected, frame) && !frame.level[0]);
    write(0x100, 0);
    assert(eiger.screen(false, unexpected, frame) && !frame.level[0]);
    write(0x2c0, 3u << 30 | 63u << 13);
    assert(!eiger.screen(false, unexpected, frame));
}

void testInput() {
    Windermere blocks;
    blocks.reset(0);
    Eiger eiger(blocks, false);
    eiger.reset(true);
    auto write = [&](uint32_t offset, uint32_t value) { assert(eiger.access(offset, 4, true, value) == WinAccess::ok); };
    auto read = [&](uint32_t offset, unsigned size = 4) {
        uint32_t value = 0;
        assert(eiger.access(offset, size, false, value) == WinAccess::ok);
        return value;
    };
    const auto* record = psion5Board::findKey("record");
    const auto* play = psion5Board::findKey("play");
    const auto* stop = psion5Board::findKey("stop");
    assert(record && record->column == 0 && record->row == 6);
    assert(play && play->column == 1 && play->row == 6);
    assert(stop && stop->column == 7 && stop->row == 5);
    blocks.keyboardRows = [stop](uint8_t scan) { return scan == 8 + stop->column ? 1u << stop->row : 0u; };
    write(0x100, 8 + record->column);
    assert(read(0, 1) == 0);
    write(0x100, 8 + stop->column);
    assert(read(0, 1) == 1u << stop->row);

    uint16_t x, y;
    psion5Board::touchReading(-16, 260, x, y);
    assert(x == 3914 && y == 330);
    eiger.setDigitiser(true, x, y);
    write(0x280, 1u << winIrq::eint3);
    assert(eiger.irq());
    write(0x500, 0x70c1);
    assert(read(0x500) == x);
    write(0x500, 0x7081);
    assert(read(0x500) == y);
    eiger.setDigitiser(false, 0, 0);
    assert(!eiger.irq() && !(read(Eiger::intStatus) & (1u << winIrq::eint3)));
}

void testOsarisCompactFlash() {
    ClPs6700 socket;
    constexpr uint32_t registers = 3 * ClPs6700::windowSize;
    constexpr uint32_t io = ClPs6700::windowSize;
    auto read = [&](uint32_t offset, unsigned bytes = 4) {
        uint8_t data[4]{};
        assert(socket.access(offset, bytes, false, data));
        return uint32_t(data[0]) | uint32_t(data[1]) << 8 | uint32_t(data[2]) << 16 | uint32_t(data[3]) << 24;
    };
    auto write = [&](uint32_t offset, uint32_t value, unsigned bytes = 4) {
        uint8_t data[]{uint8_t(value), uint8_t(value >> 8), uint8_t(value >> 16), uint8_t(value >> 24)};
        assert(socket.access(offset, bytes, true, data));
    };
    uint8_t dummy[4]{};
    assert(!socket.access(registers + 0x4400, 1, false, dummy));
    assert(!socket.access(registers + 0x4800, 4, false, dummy));
    assert(read(registers + 0x4400) == 0x40);
    assert(read(registers + 0x1c00) & 0x0c);
    assert(read(0, 1) == 0xff && !socket.readyPin());
    write(registers + 0x0400, 0x0c);
    for (unsigned offset : {0x1000u, 0x1400u, 0x1800u}) write(registers + offset, 0xffffffff);

    std::array<uint8_t, CfAta::sectorBytes> sector{};
    for (unsigned i = 0; i < sector.size(); ++i) sector[i] = i;
    using Sector = decltype(sector);
    assert(socket.attach({1, true, true, &sector,
                          [](void* context, uint32_t n, uint8_t* data) {
                              if (n) return false;
                              const auto& source = *static_cast<Sector*>(context);
                              std::memcpy(data, source.data(), source.size());
                              return true;
                          },
                          [](void* context, uint32_t n, const uint8_t* data) {
                              if (n) return false;
                              auto& dest = *static_cast<Sector*>(context);
                              std::memcpy(dest.data(), data, dest.size());
                              return true;
                          },
                          [](void*) { return true; }, nullptr}));
    assert(socket.present() && !socket.ready() && socket.interrupt() && !socket.interrupt(1));
    assert(!(read(registers + 0x1c00) & 0x0c));
    write(registers + 0x0800, 0xffff);
    assert(!socket.interrupt());

    write(registers + 0x2800, 0x38); // power on, with automatic power off and disable on removal
    write(registers + 0x2400, 0x1c00);
    assert(socket.powered() && !socket.readyPin() && read(0, 1) == 0xff);
    write(registers + 0x2400, 0x0c00);
    assert(socket.readyPin() && read(0, 1) == 1 && read(1, 1) == 0xff && read(2, 1) == 3);
    write(CfConfig::base, 0x41, 1);
    write(registers + 0x2400, 0x0d80);
    write(registers + 0x0800, 0xffff);
    write(registers + 0x0400, 0x0400);
    write(registers + 0x0c00, 0x0400);
    write(io + 6, 0xe0, 1);
    write(io + 2, 1, 1);
    write(io + 3, 0, 1);
    write(io + 7, 0x20, 1);
    assert(socket.ready() && !socket.readyPin() && !socket.interrupt() && socket.interrupt(1));
    assert(read(io + 7, 1) == 0x58 && socket.readyPin());
    write(registers + 0x0800, 0x0400);
    assert(!socket.interrupt(1));
    assert(read(io) == 0x03020100);
    std::vector<uint8_t> bytes;
    StateWriter writer(bytes);
    uint32_t sectors = socket.sectors();
    socket.state(writer, sectors);
    ClPs6700 resumed;
    StateReader reader(bytes.data(), bytes.size());
    sectors = 0;
    resumed.state(reader, sectors);
    assert(reader.complete() && sectors == 1);
    resumed.restoreBus(&socket, false);
    socket = resumed;
    for (unsigned i = 4; i < sector.size(); i += 4) {
        assert(read(io) == (uint32_t(sector[i]) | uint32_t(sector[i + 1]) << 8 |
                            uint32_t(sector[i + 2]) << 16 | uint32_t(sector[i + 3]) << 24));
    }
    assert(read(io + 7, 1) == 0x50);

    socket.setWriteProtected(true);
    write(io + 2, 1, 1);
    write(io + 7, 0x30, 1);
    assert(read(io + 7, 1) == 0x51 && read(io + 1, 1) == 4);
    socket.detach();
    assert(!socket.powered() && !socket.readyPin() && (read(registers + 0x1c00) & 0x0c));
    assert(!(read(registers + 0x2800) & 0x20));
    assert(!(read(registers + 0x2400) & 0x0400));
}

void testOsarisSecondBank() {
    Windermere blocks;
    blocks.reset(0);
    Eiger eiger(blocks, true);
    eiger.reset(true);
    auto write = [&](uint32_t offset, uint32_t value) { assert(eiger.access(offset, 4, true, value) == WinAccess::ok); };
    auto read = [&](uint32_t offset, unsigned size = 4) {
        uint32_t v = 0;
        assert(eiger.access(offset, size, false, v) == WinAccess::ok);
        return v;
    };
    blocks.rtc.seconds = 12345;
    blocks.rtc.keepNextSet = true;
    write(0x380, 0xfc3e27f8);
    assert(read(0x380) == 12345 && !blocks.rtc.keepNextSet);
    write(0x380, 0xfc3e27f8);
    assert(read(0x380) == 0xfc3e27f8);

    write(0x1100, 0x24);
    assert(read(0x1100) == 0x24 && eiger.cardEnabled());
    write(0x40, 0x100);
    assert(read(1, 1) == 0);
    blocks.gpio.input[WinGpio::b] = 1;
    assert(read(1, 1) == 1);  // PRDY overrides PB0's GPIO direction.
    write(0x12c0, 0x663);
    assert(read(0x12c0) == 0x63);
    write(0x1500, 0x345678);
    assert(read(0x1500) == 0 && (read(0x1140) & 8));
    write(0x1800, 0);
    uint32_t unused = 0;
    assert(eiger.access(0x1800, 4, false, unused) == WinAccess::unknown);
    write(0x1100, 0x410c);
    assert(!eiger.cardEnabled() && eiger.fixedBuzzer() && blocks.uarts[1].enabled());
    write(0x14c0, 23);
    assert(blocks.uarts[1].baud() == 9600 && (read(0x1240) & 0x1000));
    write(0x1480, 0x41);
    assert(read(0x1240) & 0x1000);  // The first byte moved into the shifter.
    write(0x1480, 0x42);
    assert(!(read(0x1240) & 0x1000));
    eiger.advanceUarts(2000000);
    assert(read(0x1240) & 0x1000);

    int col = -1, row = -1;
    assert(osarisBoard::findKey("esc", col, row) && col == 0 && row == 2);
    assert(osarisBoard::findKey("ctrl", col, row) && col == 8 && row == 2);
    assert(!osarisBoard::findKey("record", col, row));
    blocks.keyboardRows = [](uint8_t scan) { return scan == 8 ? 4 : 0; };
    blocks.gpio.input[WinGpio::a] = 0x80;
    write(0x100, 8);
    assert(read(0, 1) == 0x84);
    assert((read(0x1240) & 1) && !eiger.irq() && eiger.keyboardWake());
    write(0x1280, 1);
    assert(eiger.irq());
    write(0x1700, 0);
    assert(!eiger.irq() && read(0, 1) == 0x84);
    write(0x100, 9);
    assert(read(0, 1) == 0x80);
    write(0x100, 8);
    assert(eiger.irq());

    for (const auto& icon : osarisBoard::printedIcons) {
        uint16_t x, y;
        osarisBoard::touchReading(icon.x, icon.y, x, y);
        assert((8220 * x - 46 * y - 6440782) >> 16 == icon.x);
        assert((-7 * x + 4929 * y - 3369451) >> 16 == icon.y);
        eiger.setDigitiser(true, x, y);
        assert(read(0x240) & (1u << winIrq::eint2));
        write(0x500, 0x70c1);
        assert(read(0x500) == x);
        write(0x500, 0x7081);
        assert(read(0x500) == y);
        eiger.setDigitiser(false, 0, 0);
    }
    const auto factory = osarisBoard::options().series5Eeprom.words;
    assert(factory[12] == 0xbeef && factory[13] == 0xdead);
    uint8_t checksum = 0;
    for (auto word : factory) checksum ^= uint8_t(word) ^ uint8_t(word >> 8);
    assert(checksum == 0x42);
}

void testGeofoxInput() {
    Windermere blocks;
    blocks.reset(0);
    Eiger eiger(blocks, false);
    eiger.reset(true);
    auto read = [&](uint32_t offset, unsigned size) {
        uint32_t value = 0;
        assert(eiger.access(offset, size, false, value) == WinAccess::ok);
        return value;
    };
    auto write = [&](uint32_t offset, uint32_t value, unsigned size) {
        assert(eiger.access(offset, size, true, value) == WinAccess::ok);
    };

    std::array<uint16_t, geofoxKeys::columns> keys{};
    keys[0] = 0x801;
    keys[7] = 0x404;
    eiger.wideKeyboardRows = [&](uint8_t scan) { return geofoxKeys::scan(keys, scan); };
    blocks.gpio.input[WinGpio::b] = 0x40;
    write(0x41, 0x21, 1);
    write(1, 0x21, 1);
    assert(read(0, 1) == 0x05 && read(1, 1) == 0x6d);
    assert(read(0, 2) == 0x6d05);
    write(0x100, 15, 4);
    assert(read(1, 1) == 0x65 && read(0, 2) == 0x6504);
    write(0x100, 8, 4);
    assert(read(1, 1) == 0x69 && read(0, 2) == 0x6901);
    write(0x100, 1, 4);
    assert(read(0, 2) == 0x6100);

    GeofoxPointer pointer;
    eiger.syncTransfer = [&](uint8_t command) {
        return command == 0x80 ? pointer.transfer() : uint16_t(0xffff);
    };
    auto pointerWord = [&] {
        write(0x500, 0x7080, 4);
        return read(0x500, 2);
    };
    assert(!pointer.hasPacket());
    pointer.moveTo(300, 180);
    pointer.setTouch(true);
    assert(pointer.hasPacket() && pointerWord() == 0x31ec);
    pointer.setTouch(false);
    assert(pointerWord() == 0xec00);
    assert(pointer.hasPacket() && pointerWord() == 0 && pointerWord() == 0);
    assert(!pointer.hasPacket());

    pointer.setMenu(true);
    pointer.setMenu(false);
    assert(pointerWord() == 0x0200 && pointerWord() == 0);
    assert(pointer.hasPacket() && pointerWord() == 0 && pointerWord() == 0);
    assert(!pointer.hasPacket());

    pointer.moveTo(1000, -10);
    assert(pointerWord() == 127 && pointerWord() == 0x7f00);
    assert(pointerWord() == 127 && pointerWord() == 0x3500);
    assert(pointerWord() == 85 && pointerWord() == 0);
    assert(!pointer.hasPacket());

    // Touchpad strokes go as relative packets, kept on the screen; a tap is Touch down then up in place.
    pointer.moveBy(-20, 30);
    assert(pointer.hasPacket() && pointerWord() == 0x30ec && pointerWord() == 0xe200);
    assert(!pointer.hasPacket());
    pointer.moveBy(100, 0);
    assert(pointerWord() == 0x0014 && pointerWord() == 0);
    pointer.moveBy(0, -500);
    assert(pointerWord() == 0 && pointerWord() == 0x1e00);
    assert(!pointer.hasPacket());
    pointer.setTouch(true);
    pointer.setTouch(false);
    assert(pointerWord() == 0x0100 && pointerWord() == 0);
    assert(pointer.hasPacket() && pointerWord() == 0 && pointerWord() == 0);
    assert(!pointer.hasPacket());
}

void testSeries5Eeprom() {
    Microwire16x16 chip;
    const auto defaults = psion5Board::options(1, 2).series5Eeprom;
    assert(defaults.words[1] == 0x0244);
    assert(chip.Load(defaults));
    chip.Pins(true, false, true, false);
    auto bit = [&](bool one) {
        chip.Pins(true, false, true, one);
        chip.Pins(true, true, true, one);
        return chip.DataOut().high;
    };
    // Start and read opcode, then six address clocks. Reads stream from word fifteen to word zero.
    for (int i = 8; i >= 0; --i) bit((0x18f >> i) & 1);
    assert(!chip.DataOut().high);
    auto readWord = [&] {
        uint16_t value = 0;
        for (unsigned i = 0; i < 16; ++i) value = uint16_t(value << 1 | bit(false));
        return value;
    };
    assert(readWord() == defaults.words.back());
    assert(readWord() == defaults.words.front());
    assert(readWord() == defaults.words[1]);
    uint8_t checksum = 0;
    for (auto word : defaults.words) checksum ^= uint8_t(word) ^ uint8_t(word >> 8);
    assert(checksum == 0x42);
}
}

int main() {
    testBlocks(false);
    testBlocks(true);
    testLcd();
    assert(psion5Board::contrast(0, 0xa2, 0xbf) == 0);
    assert(psion5Board::contrast(11, 0x3c, 0x3c) == 0);
    assert(psion5Board::contrast(11, 0, 0x3c) == 31);
    assert(psion5Board::contrast(11, 0x92, 0x97) == 13);
    assert(psion5Board::contrast(11, 0x92, 0x9b) == 14);
    testInput();
    testSeries5Eeprom();
    testOsarisSecondBank();
    testOsarisCompactFlash();
    testGeofoxInput();
    std::puts("eiger-blocks: ok");
}
