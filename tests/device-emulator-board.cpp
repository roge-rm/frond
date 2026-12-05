#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "CPU.h"
#include "device_emulator_board.h"
#include "spitz_cf_ethernet.h"

#ifndef _WIN32
#include <cerrno>
#include <chrono>
#include <thread>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include "ir/Sir.h"
#endif

using namespace deviceEmulator;

static void displayAndInput(S3c2442Machine& machine, Board& board) {
    const auto read = [&](uint32_t address, unsigned size = 4) {
        uint32_t value = 0;
        assert(cpuMemOpExternal(machine.cpu(), &value, address, size, false));
        return value;
    };
    const auto write = [&](uint32_t address, uint32_t value) {
        assert(cpuMemOpExternal(machine.cpu(), &value, address, 4, true));
    };
    constexpr uint32_t lcd = 0x4d000000, adc = 0x58000000, spi = 0x59000020;
    constexpr uint32_t srcpnd = 0x4a000000, subsrcpnd = 0x4a000018, gpio = 0x56000000;
    constexpr uint32_t keyIrq = 1u << s3cIrq::eint1, touchIrq = 1u << s3cSubIrq::tc;

    write(gpio + 0x60, 0xaa);  // GPG0–3 to EINT8–11.
    write(gpio + 0x8c, 0x1111);  // These inactive virtual inputs must ignore the high GPIO pins.
    write(gpio + 0xa4, ~0xf00u);
    assert(!(read(gpio + 0xa8) & 0xf00) && !(read(srcpnd) & (1u << s3cIrq::eint8to23)));

    std::vector<uint32_t> pixels;
    unsigned width, height;
    std::string why;
    assert(!board.screen(pixels, width, height, why));
    write(lcd + 0x04, 319u << 14);
    write(lcd + 0x08, 239u << 8);
    write(lcd + 0x14, board.frameAddress() >> 1);
    write(lcd + 0x1c, 0x1f0);  // The renderer uses the guest's tightly packed framebuffer.
    write(lcd, 0x79);  // TFT, RGB565, enabled.
    const uint8_t colours[] = {0x00, 0xf8, 0xe0, 0x07, 0x1f, 0x00};
    assert(machine.loadRam(board.frameAddress() + 240 * 2, colours, sizeof colours));
    assert(board.screen(pixels, width, height, why));
    assert(width == 240 && height == 320 && pixels.size() == size_t(width) * height);
    assert(pixels[0] == 0 && pixels[240] == 0xff0000 && pixels[241] == 0x00ff00 && pixels[242] == 0x0000ff);

    write(adc + 4, 0x003);  // Wait for pen down.
    board.setStylus(true, 120, 160);
    assert(read(subsrcpnd) & touchIrq);
    write(subsrcpnd, touchIrq);
    write(adc + 4, 0x004);  // Sample both axes.
    write(adc, 1);
    assert(machine.run(5000) == S3c2442Stop::budget);
    assert((read(adc + 0xc) & 0x83ff) == 485 && (read(adc + 0x10) & 0x83ff) == 527);
    write(adc + 4, 0x103);  // Wait for pen up.
    board.setStylus(false, 120, 160);
    assert(read(subsrcpnd) & touchIrq);
    assert(read(adc + 0xc) & 0x8000);

    write(lcd + 0x2c, 1);  // Clockwise quarter turn, also used by the pen.
    assert(board.screen(pixels, width, height, why) && width == 320 && height == 240);
    assert(pixels[318] == 0xff0000 && pixels[width + 318] == 0x00ff00);
    write(adc + 4, 0x004);
    board.setStylus(true, 160, 120);
    write(adc, 1);
    assert(machine.run(5000) == S3c2442Stop::budget);
    assert((read(adc + 0xc) & 0x83ff) == 488 && (read(adc + 0x10) & 0x83ff) == 527);
    board.setStylus(false, 160, 120);
    write(lcd + 0x2c, 2);
    assert(board.screen(pixels, width, height, why) && width == 240 && height == 320);
    assert(pixels[318 * width + 239] == 0xff0000);
    write(lcd + 0x2c, 3);
    assert(board.screen(pixels, width, height, why) && width == 320 && height == 240);
    assert(pixels[239 * width + 1] == 0xff0000);
    write(lcd + 0x2c, 0);

    assert(!board.setKey(keyIdSelect, true));  // SPI keyboard disabled.
    write(spi, 0x3a);
    assert(board.setKey(keyIdSelect, true));
    assert(board.setKey(keyIdSelect, false));
    assert(read(srcpnd) & keyIrq);
    write(spi + 0x10, 0x1b);
    assert(read(spi + 4) == 1 && read(spi + 0x14) == 0);
    write(srcpnd, keyIrq);
    assert(read(srcpnd) & keyIrq);
    write(spi + 0x10, 0xff);
    assert(read(spi + 0x14) == 0x5a);
    assert(read(spi + 0x14) == 0xda);
    write(srcpnd, keyIrq);
    assert(!(read(srcpnd) & keyIrq) && read(spi + 0x14) == 0);

    assert(board.setKey(deviceEmulatorKey(0), true));
    assert(board.setKey(deviceEmulatorKey(0), false));
    for (const uint8_t expected : {0x63, 0x31, 0xe3, 0x63, 0xb1, 0xe3})
        assert(read(spi + 0x14) == expected);
    for (unsigned i = 0; i < 14; ++i) assert(board.setKey(keyIdLeft, true));
    assert(!board.setKey(deviceEmulatorKey(0), true));
    for (unsigned i = 0; i < 14; ++i) assert(read(spi + 0x14) == 0x6d);
    assert(read(spi + 0x14) == 0);

    write(gpio + 0x88, 2);  // Falling edge on EINT0.
    write(gpio + 0x50, 2);  // GPF0 to EINT0.
    board.setPowerButton(true);
    board.setPowerButton(false);
    assert(read(srcpnd) & 1);
    const uint32_t pressed = read(gpio + 0x54);
    assert(!(pressed & 1));
    write(gpio + 0x54, pressed | 1);  // The kernel's debug output reads and rewrites the port.
    assert(!(read(gpio + 0x54) & 1));
    assert(read(gpio + 0x54) & 1);

    constexpr uint32_t emulServ = 0x500f5000, battery = 0x500ffff0;
    write(emulServ, 0x40000001);
    assert(read(emulServ) == 0x40000001 && read(emulServ + 4) == 0);
    assert(!(read(gpio + 0xa8) & (1u << 11)));
    assert(read(battery, 1) == 0 && read(battery + 1, 1) == 0 && read(battery + 2, 2) == 280);
    board.setBattery({BatteryPower::Mode::level, 37, false});
    assert(!board.battery().ExternalPower() && board.battery().Percent() == 37);
    assert(read(battery, 1) == 1 && read(battery + 1, 1) == 63 && read(battery + 2, 2) == 280);
    board.setBattery({BatteryPower::Mode::host, 62, true});
    assert(read(battery, 1) == 0 && read(battery + 1, 1) == 38);

    auto byteWrite = [&](uint32_t address, uint32_t value) {
        assert(cpuMemOpExternal(machine.cpu(), &value, address, 1, true));
    };
    constexpr uint32_t route = 0x500fffc0, led = 0x500fffd0, emulIrq = 1u << 11;
    write(emulServ, 0);
    board.setAudioRoute(3);
    assert(board.audioRoute() == 3 && read(route, 1) == 3 && !(read(gpio + 0xa8) & emulIrq));
    write(emulServ, 1);
    assert(read(gpio + 0xa8) & emulIrq);
    assert(read(srcpnd) & (1u << s3cIrq::eint8to23));
    assert(read(emulServ + 4) == 1 && !(read(gpio + 0xa8) & emulIrq));
    byteWrite(route, 4);
    assert(read(route, 1) == 7 && read(emulServ + 4) == 0);
    board.setAudioRoute(2);
    assert(read(route, 1) == 2 && read(emulServ + 4) == 1);

    constexpr uint32_t folder = 0x500f4000, folderChanged = 1u << 30;
    write(emulServ, folderChanged);
    write(folder + 4, 4);
    assert(read(folder + 8) == 0 && read(folder + 12) == 1);
    assert(board.setCardFolder(std::filesystem::current_path(), why));
    assert((read(gpio + 0xa8) & emulIrq) && read(emulServ + 4) == folderChanged);
    write(folder + 8, 1);  // The busy register is read-only.
    write(folder + 4, 4);
    assert(read(folder + 8) == 0 && read(folder + 12) == 0 && read(emulServ + 4) == 0);
    assert(board.setCardFolder(std::filesystem::current_path(), why));
    assert(read(emulServ + 4) == folderChanged);
    write(folder + 4, 0);
    assert(read(folder + 12) == 1 && read(emulServ + 4) == 0);
    constexpr uint64_t guestHz = 203000000;
    assert(machine.run(guestHz / 8) == S3c2442Stop::budget);
    assert(read(emulServ + 4) == 0);
    assert(machine.run(guestHz / 4) == S3c2442Stop::budget);
    assert(read(emulServ + 4) == folderChanged);
    write(folder + 4, 0);
    assert(read(folder + 12) == 0);
    assert(board.setCardFolder({}, why));
    assert((read(gpio + 0xa8) & emulIrq) && read(emulServ + 4) == folderChanged);
    write(folder + 4, 4);
    assert(read(folder + 12) == 1);

    byteWrite(led, 1);
    assert(board.notificationLeds()[0]);
    byteWrite(led + 1, 2);
    byteWrite(led + 2, 1);
    byteWrite(led, 2);
    assert(!board.notificationLeds()[0]);
    byteWrite(led + 2, 9);  // Duration latches take effect when the mode is written again.
    assert(machine.run(21000000) == S3c2442Stop::budget);
    assert(board.notificationLeds()[0]);
    assert(machine.run(41000000) == S3c2442Stop::budget);
    assert(!board.notificationLeds()[0]);
    byteWrite(led + 3, 1);
    assert(board.vibrating() && board.notificationLeds()[1]);
    byteWrite(led + 3, 0);
    assert(!board.vibrating() && !board.notificationLeds()[1]);
}

static void sessions() {
    constexpr uint32_t loop = 0xeafffffe;
    const BootImage boot{0, false, {{0, reinterpret_cast<const uint8_t*>(&loop), sizeof loop}}};
    constexpr uint32_t ram = 0x30030000, flag = 0x3002004e, emulServ = 0x500f5000, norData = 0x1f000;
    constexpr uint32_t nand = 0x4e000000, nandCmd = nand + 4, nandAddr = nand + 8, nandData = nand + 0xc;
    constexpr uint32_t marker = 0x89abcdef;

    auto write = [](Board& board, uint32_t address, uint32_t value, unsigned size = 1) {
        assert(cpuMemOpExternal(board.machine().cpu(), &value, address, size, true));
    };
    auto read = [](Board& board, uint32_t address, unsigned size = 1) {
        uint32_t value = 0;
        assert(cpuMemOpExternal(board.machine().cpu(), &value, address, size, false));
        return value;
    };
    auto page = [&](Board& board, uint8_t command, uint32_t row) {
        write(board, nandCmd, command);
        write(board, nandAddr, 0);
        write(board, nandAddr, row & 0xff);
        write(board, nandAddr, row >> 8);
    };
    auto checkStorage = [&](Board& board) {
        assert(read(board, norData, 2) == 0x42a5);
        write(board, nand, 0, 4);
        page(board, 0, 35);
        assert(read(board, nandData) == 0x59);
        page(board, 0, 36);
        assert(read(board, nandData) == 0x61 && read(board, nandData) == 0xc6);
        for (unsigned i = 2; i < S3cNand::pageSize; ++i) assert(read(board, nandData) == 0x7b);
    };

    std::vector<uint8_t> image;
    std::string why;
    Board::Options options{64, 240, 320, Board::Engine::exact};
    {
        auto board = Board::create(boot, options, why);
        assert(board);
        assert(board->machine().run(2000) == S3c2442Stop::budget);
        write(*board, ram, marker, 4);
        write(*board, flag, 0x5a03, 2);
        write(*board, emulServ, 0x40000001, 4);
        board->setBattery({BatteryPower::Mode::level, 37, false});
        board->setAudioRoute(7);
        write(*board, 0x500fffd0, 1);
        write(*board, 0x500fffd3, 1);

        write(*board, 0xaaa, 0xaa);
        write(*board, 0x554, 0x55);
        write(*board, 0xaaa, 0xa0);
        write(*board, norData, 0x42a5, 2);
        write(*board, 0xaa, 0x98);
        assert(read(*board, 0x20) == 'Q');

        write(*board, nand, 0, 4);
        page(*board, 0x80, 35);
        write(*board, nandData, 0x59);
        write(*board, nandCmd, 0x10);
        page(*board, 0x80, 36);
        write(*board, nandData, 0x61);
        assert(board->saveState(image, why));
    }

#if FROND_TEST_FAST
    options.engine = Board::Engine::fast;
#endif
    {
        auto board = Board::create(boot, options, why);
        assert(board && board->loadState(image.data(), image.size(), why));
        assert(board->machine().fastEngine() == bool(FROND_TEST_FAST));
        assert(board->machine().retired() == 2000 && read(*board, ram, 4) == marker);
        assert(read(*board, flag, 2) == 0x5a03 && read(*board, emulServ, 4) == 0x40000001);
        assert(board->audioRoute() == 7 && read(*board, emulServ + 4, 4) == 1);
        assert(board->notificationLeds()[0] && board->vibrating());
        assert(board->battery().ExternalPower() && board->battery().Percent() == 100);
        assert(read(*board, 0x20) == 'Q');
        write(*board, 0, 0xf0);
        // Save after confirming a full page program, with the data pointer at the end of the page.
        write(*board, nandData, 0xc6);
        for (unsigned i = 2; i < S3cNand::pageSize; ++i) write(*board, nandData, 0x7b);
        write(*board, nandCmd, 0x10);
        assert(board->saveState(image, why));
        checkStorage(*board);
    }

    options.engine = Board::Engine::exact;
    auto board = Board::create(boot, options, why);
    assert(board && board->loadState(image.data(), image.size(), why));
    assert(!board->machine().fastEngine());
    assert(read(*board, ram, 4) == marker);
    checkStorage(*board);

    write(*board, ram, marker + 1, 4);
    assert(!board->loadState(image.data(), image.size() - 1, why));
    assert(read(*board, ram, 4) == marker + 1);
    auto wrongOptions = options;
    wrongOptions.height = 240;
    auto wrong = Board::create(boot, wrongOptions, why);
    assert(wrong && !wrong->loadState(image.data(), image.size(), why));
    wrong.reset();

    board->softReset();
    assert(board->machine().pc() == 0 && board->machine().retired() == 2000);
    assert(read(*board, flag, 2) == 0x5a03 && read(*board, ram, 4) == marker + 1);
    assert(read(*board, emulServ, 4) == 0);
    assert(board->audioRoute() == 7 && !board->notificationLeds()[0] && !board->vibrating());
    checkStorage(*board);
    board->hardReset();
    assert(board->machine().pc() == 0 && board->machine().retired() == 2000);
    assert(read(*board, flag, 2) == 0x5a02);
    checkStorage(*board);
}

static void wakeWithAudioRoute() {
    constexpr uint32_t loop = 0xeafffffe, sleepAddress = 0x30010000;
    const BootImage boot{0, false, {{0, reinterpret_cast<const uint8_t*>(&loop), sizeof loop}}};
    constexpr uint32_t sleepCode[] = {
        0xe59f0008, 0xe3a01008, 0xe5801000, loop, 0x4c00000c,  // Write CLKCON.POWER_OFF.
    };
    constexpr uint32_t gpio = 0x56000000, eint11 = 1u << 11;
    constexpr uint32_t emulServ = 0x500f5000, led = 0x500fffd0;

    const Board::Options options{64, 240, 320, Board::Engine::exact};
    std::string why;
    auto board = Board::create(boot, options, why);
    assert(board);
    auto write = [&](uint32_t address, uint32_t value, unsigned size) {
        assert(cpuMemOpExternal(board->machine().cpu(), &value, address, size, true));
    };
    auto read = [&](uint32_t address) {
        uint32_t value = 0;
        assert(cpuMemOpExternal(board->machine().cpu(), &value, address, 4, false));
        return value;
    };

    write(gpio + 0x8c, 1u << 12, 4);  // EINT11 high level.
    write(gpio + 0xa4, ~eint11, 4);
    write(emulServ, 1, 4);
    write(led, 2, 1);  // Starts dark, with minimum 100 ms durations.
    write(led + 3, 1, 1);
    auto& machine = board->machine();
    assert(machine.loadRam(sleepAddress, reinterpret_cast<const uint8_t*>(sleepCode), sizeof sleepCode));
    machine.start(sleepAddress);
    assert(machine.run(21000000) == S3c2442Stop::budget && machine.asleep());
    assert(board->notificationLeds()[0] && board->vibrating());

    board->setAudioRoute(3);
    assert(machine.gpio.eintpend & eint11);
    std::vector<uint8_t> image;
    assert(board->saveState(image, why));
    board = Board::create(boot, options, why);
    assert(board && board->loadState(image.data(), image.size(), why));
    auto& restored = board->machine();
    assert(restored.asleep() && restored.run(50) == S3c2442Stop::budget);
    assert(!restored.asleep() && restored.wakeCount() == 1 && restored.lastWakeSources() == eint11);
    assert(board->audioRoute() == 3 && board->notificationLeds()[0] && board->vibrating());
    assert(read(emulServ) == 1 && read(emulServ + 4) == 1 && read(emulServ + 4) == 0);
    assert(!(read(gpio + 0xa8) & eint11));
}

static void activeSyncDma() {
    constexpr uint32_t loop = 0xeafffffe;
    BootImage boot{0, false, {{0, reinterpret_cast<const uint8_t*>(&loop), sizeof loop}}};
    std::string why;
    auto board = Board::create(boot, {64, 240, 320, Board::Engine::exact}, why);
    assert(board);
    auto& machine = board->machine();
    const auto read = [&](uint32_t address) {
        uint32_t value = 0;
        assert(cpuMemOpExternal(machine.cpu(), &value, address, 4, false));
        return value;
    };
    const auto write = [&](uint32_t address, uint32_t value) {
        assert(cpuMemOpExternal(machine.cpu(), &value, address, 4, true));
    };
    constexpr uint32_t dma = 0x500f0000, bank = dma + 0x20c0, status = dma + 0x2008;
    constexpr uint32_t gpio = 0x56000000, eint10 = 1u << 10;
    write(gpio + 0x8c, 1u << 8);
    write(gpio + 0xa4, ~eint10);
    write(dma + 0x2100, 6);
    write(dma + 0x2104, 4);
    assert(read(dma + 0x2108) == 0);
    assert(board->setActiveSync(Board::SyncPort::dma, why));
    write(dma + 0x2104, 4);
    assert(read(dma + 0x2108) == 1);
    assert((read(status) & 1) && !(read(gpio + 0xa8) & eint10));
    write(bank, 0x101);
    assert(read(gpio + 0xa8) & eint10);
    write(bank + 0x14, 0);
    write(bank + 8, 0);
    assert(read(dma + 0x2010) == 4096 && read(dma + 0x2018) == 0);
    assert(read(dma) == 0x0001ffff && !(read(status) & 1));
    write(bank + 0x14, 0);
    assert(!(read(gpio + 0xa8) & eint10));
    write(dma + 0x201c, 4097);
    write(bank + 0xc, 0);
    assert(read(dma + 0x2024) == UINT32_MAX);
    write(dma + 0x201c, 4096);
    write(dma + 0x1000, 0x4c430006);  // Length 6 and CL.
    write(dma + 0x1004, 0x544e4549);  // IENT.
    write(bank + 0xc, 0);
    assert(read(dma + 0x2024) == 0);
    assert(machine.run(50000) == S3c2442Stop::budget);
    assert((read(status) & 1) && (read(gpio + 0xa8) & eint10));
    write(bank + 8, 0);
    assert(read(dma) == 0x4c43000c && read(dma + 4) == 0x544e4549);
    assert(read(dma + 8) == 0x56524553 && (read(dma + 12) & 0xffff) == 0x5245);
    assert(board->reconnectActiveSync(why));
    write(dma + 0x2104, 4);
    assert(read(dma + 0x2108) == 0 && (read(status) & 1));
    write(bank + 8, 0);
    assert(read(dma) == 0x0002ffff && !(read(status) & 1));
    assert(board->setActiveSync(Board::SyncPort::off, why));
    write(bank + 8, 0);
    assert(read(dma) == 0x0002ffff);
    write(bank + 8, 0);
    assert(read(dma + 0x2010) == 0 && read(dma + 0x2018) == UINT32_MAX);

    assert(board->setActiveSync(Board::SyncPort::dma, why));
    assert(board->setActiveSync(Board::SyncPort::off, why));
    assert(read(status) & 1);
    board->softReset();
    assert(!(read(status) & 1) && !(read(gpio + 0xa8) & eint10));
}

static std::array<uint8_t, 342> dhcpPacket(bool request) {
    std::array<uint8_t, 342> frame{};
    std::fill_n(frame.begin(), 6, 0xff);
    std::copy(SpitzCfEthernet::mac.begin(), SpitzCfEthernet::mac.end(), frame.begin() + 6);
    frame[12] = 8;
    auto* ip = frame.data() + 14;
    ip[0] = 0x45;
    ip[2] = 1;
    ip[3] = 72;
    ip[8] = 64;
    ip[9] = 17;
    std::fill_n(ip + 16, 4, 0xff);
    unsigned checksum = 0;
    for (unsigned i = 0; i < 20; i += 2) checksum += (ip[i] << 8) | ip[i + 1];
    checksum = (checksum & 0xffff) + (checksum >> 16);
    ip[10] = uint8_t(~checksum >> 8);
    ip[11] = uint8_t(~checksum);
    auto* udp = ip + 20;
    udp[1] = 68;
    udp[3] = 67;
    udp[4] = 1;
    udp[5] = 52;
    auto* bootp = udp + 8;
    bootp[0] = 1;
    bootp[1] = 1;
    bootp[2] = 6;
    bootp[4] = 0x31;
    bootp[10] = 0x80;
    std::copy(SpitzCfEthernet::mac.begin(), SpitzCfEthernet::mac.end(), bootp + 28);
    const uint8_t options[] = {99, 130, 83, 99, 53, 1, uint8_t(request ? 3 : 1),
                               50, 4, 10, 0, 2, 15, 54, 4, 10, 0, 2, 2, 255};
    std::copy_n(options, request ? sizeof options : 7, bootp + 236);
    if (!request) bootp[243] = 255;
    return frame;
}

static void checkDhcp(const std::vector<uint8_t>& frame, bool request) {
    assert(frame.size() >= 286);
    const auto* bootp = frame.data() + 42;
    assert(bootp[0] == 2 && bootp[4] == 0x31);
    assert(bootp[16] == 10 && bootp[17] == 0 && bootp[18] == 2 && bootp[19] == 15);
    assert(bootp[240] == 53 && bootp[241] == 1 && bootp[242] == (request ? 5 : 2));
}

static void ethernet(S3c2442Machine& machine, Board& board) {
    using Adapter = Board::NetworkAdapter;
    const auto read = [&](uint32_t address, unsigned size) {
        uint32_t value = 0;
        assert(cpuMemOpExternal(machine.cpu(), &value, address, size, false));
        return value;
    };
    const auto write = [&](uint32_t address, uint32_t value, unsigned size) {
        assert(cpuMemOpExternal(machine.cpu(), &value, address, size, true));
    };
    constexpr uint32_t cs = 0x19000300, page = 0x18000000, pd = 0x110003e0;
    constexpr uint32_t ne = 0x11000300, cardRam = 0x10000000;
    constexpr uint32_t gpio = 0x56000000, srcpnd = 0x4a000000;
    const auto pdWrite = [&](uint8_t index, uint8_t data) {
        write(pd, index, 1);
        write(pd + 1, data, 1);
    };
    const auto pdRead = [&](uint8_t index) {
        write(pd, index, 1);
        return read(pd + 1, 1);
    };
    const auto service = [&] { assert(machine.run(400000) == S3c2442Stop::budget); };

    std::string why;
    assert(read(page, 2) == 0xffff && pdRead(1) == 0);
    assert(board.setNetworkAdapter(Adapter::cs8900, why));
    assert(read(page, 2) == 0x630e && (read(page + 0x134, 2) & 0x80));
    write(cs + 10, 0, 2);
    assert(read(cs + 12, 2) == 0x630e);
    write(gpio + 0x8c, 0x11, 4);
    write(gpio + 0xa4, ~0x300u, 4);
    write(page + 0x116, 0x8000, 2);
    for (bool request : {false, true}) {
        const auto tx = dhcpPacket(request);
        write(cs + 6, tx.size(), 2);
        for (unsigned i = 0; i < tx.size(); i += 2) write(cs, tx[i] | (tx[i + 1] << 8), 2);
        service();
        assert((read(gpio + 0xa8, 4) & 0x200) && read(cs + 8, 2) == 0x0304);
        assert(read(cs, 2) & 0x0100);
        const auto size = read(cs, 2);
        assert(size >= 286 && size <= 1518);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < size; i += 2) {
            const auto word = read(cs, 2);
            frame.push_back(uint8_t(word));
            if (i + 1 < size) frame.push_back(uint8_t(word >> 8));
        }
        checkDhcp(frame, request);
        assert(read(cs + 8, 2) == 0);
    }

    assert(board.setNetworkAdapter(Adapter::ne2000, why));
    assert(read(page, 2) == 0xffff && pdRead(0) == 0x83);
    assert((read(srcpnd, 4) & (1u << 3)) && pdRead(4) == 8 && pdRead(4) == 0);
    assert(pdRead(1) == 0x0c && read(ne, 1) == 0xff);
    pdWrite(2, 0x90);
    assert(pdRead(1) == 0x2c && read(cardRam, 2) == 0x0101);
    pdWrite(3, 3);
    pdWrite(8, 0x00);
    pdWrite(9, 0x03);
    pdWrite(10, 0x1f);
    pdWrite(11, 0x03);
    pdWrite(6, 0x40);
    write(ne, 0x21, 1);
    write(ne + 0xe, 1, 1);
    write(ne + 0xa, 16, 1);
    write(ne, 0x0a, 1);
    for (const auto byte : SpitzCfEthernet::mac) assert(read(ne + 0x10, 1) == byte);
    assert(read(ne + 0x10, 1) == 0 && read(ne + 0x10, 1) == 0x57);
    assert(read(ne + 7, 1) & 0x40);
    write(ne, 0x21, 1);
    write(ne + 1, 0x46, 1);
    write(ne + 2, 0x80, 1);
    write(ne + 3, 0x46, 1);
    write(ne + 4, 0x40, 1);
    write(ne + 0xc, 4, 1);
    write(ne + 0xf, 1, 1);
    write(ne, 0x61, 1);
    for (unsigned i = 0; i < SpitzCfEthernet::mac.size(); ++i)
        write(ne + 1 + i, SpitzCfEthernet::mac[i], 1);
    write(ne + 7, 0x47, 1);
    write(ne, 0x22, 1);
    unsigned pageIndex = 0x47;
    for (bool request : {false, true}) {
        const auto tx = dhcpPacket(request);
        write(ne + 8, 0, 1);
        write(ne + 9, 0x40, 1);
        write(ne + 0xa, uint8_t(tx.size()), 1);
        write(ne + 0xb, tx.size() >> 8, 1);
        write(ne, 0x12, 1);
        for (unsigned i = 0; i < tx.size(); i += 2)
            write(ne + 0x10, tx[i] | (tx[i + 1] << 8), 2);
        write(ne + 5, uint8_t(tx.size()), 1);
        write(ne + 6, tx.size() >> 8, 1);
        write(ne, 0x26, 1);
        service();
        assert((read(gpio + 0xa8, 4) & 0x100) && (read(ne + 7, 1) & 1));
        const auto offset = cardRam + pageIndex * 256;
        const auto size = read(offset + 2, 2);
        assert(size >= 290 && size <= 1522);
        std::vector<uint8_t> frame;
        for (unsigned i = 0; i < size - 4; ++i) frame.push_back(uint8_t(read(offset + 4 + i, 1)));
        checkDhcp(frame, request);
        pageIndex = read(offset + 1, 1);
        write(ne + 7, 1, 1);
    }
    std::vector<uint8_t> state;
    assert(board.saveState(state, why));
    assert(board.setNetworkAdapter(Adapter::off, why) && pdRead(1) == 0);
    assert(board.loadState(state.data(), state.size(), why));
    assert(board.networkAdapter() == Adapter::ne2000 && pdRead(1) == 0x2c);
    assert(read(ne, 1) == 0x22);
    assert(board.setNetworkAdapter(Adapter::off, why));
}

#ifndef _WIN32
namespace {
class Loopback {
   public:
    explicit Loopback(const std::string& endpoint) {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        assert(fd >= 0);
        const auto separator = endpoint.rfind(':');
        assert(separator != std::string::npos);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(uint16_t(std::stoi(endpoint.substr(separator + 1))));
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        assert(connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0);
    }
    ~Loopback() { close(fd); }

    void sendBytes(const std::vector<uint8_t>& bytes) const {
        for (size_t offset = 0; offset < bytes.size();) {
            const auto sent = send(fd, bytes.data() + offset, bytes.size() - offset, 0);
            assert(sent > 0);
            offset += size_t(sent);
        }
    }

    std::vector<uint8_t> receiveBytes(S3c2442Machine& machine, size_t size) const {
        std::vector<uint8_t> bytes(size);
        size_t received = 0;
        for (unsigned attempt = 0; attempt < 1000 && received < size; ++attempt) {
            step(machine);
            const auto count = recv(fd, bytes.data() + received, size - received, MSG_DONTWAIT);
            if (count > 0) received += size_t(count);
            else {
                assert(count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK));
                waitWorker();
            }
        }
        assert(received == size);
        return bytes;
    }

    static void step(S3c2442Machine& machine) {
        assert(machine.run(120000) == S3c2442Stop::budget);
    }

    static void waitWorker() { std::this_thread::sleep_for(std::chrono::milliseconds(1)); }

   private:
    int fd;
};

class GuestUart {
   public:
    GuestUart(S3c2442Machine& machine, unsigned channel)
        : machine(machine), base(0x50000000 + channel * 0x4000) {}

    void configure(bool ir = false) {
        write(0x00, ir ? 0x43 : 3);
        write(0x28, ir ? 329 : 26);
        write(0x08, 3);
        write(0x04, 5);
    }

    uint32_t read(unsigned reg) {
        uint32_t value{};
        assert(cpuMemOpExternal(machine.cpu(), &value, base + reg, 4, false));
        return value;
    }

    void write(unsigned reg, uint32_t value) {
        assert(cpuMemOpExternal(machine.cpu(), &value, base + reg, 4, true));
    }

    void send(const std::vector<uint8_t>& data) {
        for (uint8_t byte : data) write(0x20, byte);
    }

    std::vector<uint8_t> receive(size_t count) {
        std::vector<uint8_t> bytes;
        for (unsigned attempt = 0; attempt < 1000 && bytes.size() < count; ++attempt) {
            Loopback::step(machine);
            if (!(read(0x10) & 1)) Loopback::waitWorker();
            while (bytes.size() < count && (read(0x10) & 1)) bytes.push_back(uint8_t(read(0x24)));
        }
        assert(bytes.size() == count);
        return bytes;
    }

    S3c2442Machine& machine;
    uint32_t base;
};

void serialAndInfrared() {
    const uint32_t loop = 0xeafffffe;
    const BootImage boot{0, false, {{0, reinterpret_cast<const uint8_t*>(&loop), sizeof loop}}};
    std::string why;
    const auto a = Board::create(boot, {64, 240, 320, Board::Engine::exact}, why);
    assert(a);
    HostSerial::Config tcp;
    assert(HostSerial::Parse("tcp:0", tcp));
    const std::array<std::vector<uint8_t>, 3> serialPayloads{{{0x00, 0x31, 0x80}, {0x01, 0x32, 0x81}, {0x02, 0x33, 0x82}}};
    for (unsigned channel = 0; channel < serialPayloads.size(); ++channel)
        assert(a->setSerialLink(channel, tcp, why));
    assert(!a->setActiveSync(Board::SyncPort::serial, why));
    assert(!a->setInfraredLink(tcp, why));
    {
        const Loopback one(a->serialEndpoint(0)), two(a->serialEndpoint(1)), three(a->serialEndpoint(2));
        const Loopback* endpoints[]{&one, &two, &three};
        for (unsigned channel = 0; channel < serialPayloads.size(); ++channel) {
            GuestUart uart(a->machine(), channel);
            uart.configure();
            for (unsigned attempt = 0; attempt < 1000 && !(uart.read(0x1c) & 1); ++attempt) {
                Loopback::step(a->machine());
                Loopback::waitWorker();
            }
            assert(uart.read(0x1c) & 1);
            const auto& payload = serialPayloads[channel];
            uart.send(payload);
            const auto bytes = endpoints[channel]->receiveBytes(a->machine(), payload.size());
            assert(bytes == payload);
            endpoints[channel]->sendBytes(bytes);
            assert(uart.receive(payload.size()) == payload);
        }
        GuestUart fast(a->machine(), 1);
        fast.write(0x28, 11);
        const std::vector<uint8_t> burst{1, 2, 3, 4, 5, 6, 7, 8, 9};
        two.sendBytes(burst);
        for (unsigned attempt = 0; attempt < 1000 && !(fast.read(0x10) & 1); ++attempt) {
            assert(a->machine().run(2000) == S3c2442Stop::budget);
            Loopback::waitWorker();
        }
        assert(fast.read(0x10) & 1);
        // The eight remaining 8N1 characters take about 300 us at this divisor.
        assert(a->machine().run(78000) == S3c2442Stop::budget);
        assert((fast.read(0x18) & 0xf) == burst.size());
        for (const auto byte : burst) assert(fast.read(0x24) == byte);
    }
    assert(a->setSerialLink(0, {}, why));
    assert(a->setActiveSync(Board::SyncPort::serial, why));
    GuestUart syncUart(a->machine(), 0);
    const std::string request = "CLIENT", response = "CLIENTSERVER";
    syncUart.configure();
    syncUart.send({request.begin(), request.end()});
    const auto reply = syncUart.receive(response.size());
    assert(std::string(reply.begin(), reply.end()) == response);
    assert(!a->serialEndpoint(1).empty() && !a->serialEndpoint(2).empty());
    assert(a->setActiveSync(Board::SyncPort::off, why));
    for (unsigned channel : {1u, 2u}) assert(a->setSerialLink(channel, {}, why));
    std::puts("Device Emulator serial loopback: UART0, UART1, UART2");

    const auto b = Board::create(boot, {64, 240, 320, Board::Engine::exact}, why);
    assert(b && a->setInfraredLink(tcp, why) && b->setInfraredLink(tcp, why));
    assert(!a->setSerialLink(2, tcp, why));
    GuestUart uartA(a->machine(), 2), uartB(b->machine(), 2);
    uartA.configure(true);
    uartB.configure(true);
    const Loopback endA(a->infraredEndpoint()), endB(b->infraredEndpoint());

    // Give each listener time to accept its peer before transmitting a SIR frame.
    for (unsigned i = 0; i < 20; ++i) {
        Loopback::step(a->machine());
        Loopback::step(b->machine());
        Loopback::waitWorker();
    }
    const frondIr::Bytes frame{0x21, 0x10, 'I', 'r', 0xc0, 0xc1, 0x7d, 0xff, 0};
    const auto beam = [&](GuestUart& sender, const Loopback& source, GuestUart& receiver, const Loopback& target) {
        frondIr::Bytes sir;
        frondIr::SirWrap(frame, 2, sir);
        sender.send(sir);
        const auto wire = source.receiveBytes(sender.machine, sir.size());
        assert(wire == sir);
        target.sendBytes(wire);
        frondIr::SirUnwrapper decoder;
        for (const auto byte : receiver.receive(sir.size())) {
            if (decoder.Feed(byte)) assert(decoder.Frame() == frame);
        }
        assert(decoder.Frame() == frame && !decoder.BadFrames());
    };
    beam(uartA, endA, uartB, endB);
    beam(uartB, endB, uartA, endA);
    assert(b->setInfraredLink({}, why));
    assert(b->infraredEndpoint().empty() && b->setSerialLink(2, tcp, why));
    std::puts("Device Emulator infrared: SIR frame and FCS in both directions between two boards");
}
}
#endif

int main() {
#ifndef _WIN32
    serialAndInfrared();
#endif
    cpuSetJitSync(true);
    sessions();
    wakeWithAudioRoute();
    activeSyncDma();
    constexpr uint32_t endOfRam = 0x35fffffc;  // Last word of 96 MiB SDRAM.
    constexpr uint32_t marker = 0x12345678;
    const uint32_t program[] = {
        0xe59f0014, 0xe59f1014, 0xe5801000, 0xe5902000,  // Write and read the last word.
        0xe5801004, 0xe5903004, 0xeafffffe,             // The next word is on the empty bus.
        endOfRam, marker,
    };
    BootImage boot{0, false, {{0, reinterpret_cast<const uint8_t*>(program), sizeof program}}};
    std::string why;
    {
        const auto board = Board::create(boot, {96, 240, 320, Board::Engine::exact}, why);
        assert(board);
        auto& machine = board->machine();
        const auto* mailbox = machine.sdramSpan(0x30020044, 13);
        assert(mailbox && mailbox[0] == 0x34 && mailbox[3] == 0xde &&
               mailbox[4] == 240 && mailbox[6] == 0x40 && mailbox[7] == 1 && mailbox[8] == 16);
        assert(!cpuArm920JitOn(machine.cpu()));
        assert(machine.pc() == 0 && machine.run(20) == S3c2442Stop::budget);
        assert(cpuGetRegExternal(machine.cpu(), 2) == marker);
        assert(cpuGetRegExternal(machine.cpu(), 3) == 0);
        assert(machine.sdramSpan(endOfRam, 4) && !machine.sdramSpan(endOfRam, 5));
        displayAndInput(machine, *board);
        ethernet(machine, *board);
    }

    {
        const auto board = Board::create(boot, {128, 176, 220, Board::Engine::exact, Edition::standard}, why);
        assert(board);
        auto* cpu = board->machine().cpu();
        const auto read = [&](uint32_t address) {
            uint32_t value = 0;
            assert(cpuMemOpExternal(cpu, &value, address, 4, false));
            return value;
        };
        const auto write = [&](uint32_t address, uint32_t value) {
            assert(cpuMemOpExternal(cpu, &value, address, 4, true));
        };
        constexpr uint32_t adc = 0x58000000, spi = 0x59000020;
        write(adc + 4, 0x003);  // Wait for pen down.
        board->setStylus(true, 50, 50);
        assert(read(adc + 0xc) & 0x8000);
        assert(!(read(0x4a000018) & (1u << s3cSubIrq::tc)));
        board->setStylus(false, 50, 50);

        write(spi, 0x3a);
        write(spi + 0x10, 0xff);
        const auto checkKey = [&](KeyId key, uint8_t scan, bool function) {
            for (const bool down : {true, false}) {
                assert(board->setKey(key, down));
                if (function) assert(read(spi + 0x14) == 0x21);
                assert(read(spi + 0x14) == (down ? scan : (scan | 0x80)));
                if (function) assert(read(spi + 0x14) == 0xa1);
                assert(read(spi + 0x14) == 0);
            }
        };
        constexpr uint8_t phoneKeys[] = {0x31, 0x39, 0x2f, 0x37, 0x31, 0x39, 0x2f, 0x37,
                                         0x3f, 0x47, 0x4f, 0x57, 0x41, 0x57, 0x49, 0x41};
        for (unsigned i = 0; i < std::size(phoneKeys); ++i)
            checkKey(deviceEmulatorKey(i), phoneKeys[i], i < 4 || i == 13 || i == 15);
        checkKey(keyIdUp, 0x6c, false);
        checkKey(keyIdDown, 0x6a, false);
        checkKey(keyIdLeft, 0x6d, false);
        checkKey(keyIdRight, 0x6f, false);
        checkKey(keyIdSelect, 0x5a, false);
        checkKey(keyIdHome, 0x60, false);
        checkKey(keyIdBack, 0x29, false);
        checkKey(keyIdVolumeUp, 0x47, true);
        checkKey(keyIdVolumeDown, 0x4f, true);

        // Older scripted sessions could save with the pen held down.
        board->machine().setStylus(true, 50, 50);
        assert(board->machine().adc.stylusDown());
        std::vector<uint8_t> saved;
        assert(board->saveState(saved, why));
        assert(board->loadState(saved.data(), saved.size(), why));
        assert(!board->machine().adc.stylusDown());
    }

    constexpr uint32_t recordEntry = 0x32041000;
    const uint32_t loop = 0xeafffffe;
    const BootImage record{recordEntry, true, {{recordEntry, reinterpret_cast<const uint8_t*>(&loop), sizeof loop}}};
    {
        const auto board = Board::create(record, {64, 240, 320}, why);
        assert(board);
        auto& machine = board->machine();
        const auto* mailbox = machine.sdramSpan(0x301ff000, 0x81);
        assert(mailbox && mailbox[4] == 'B' && mailbox[7] == 'T' &&
               mailbox[0x72] == 240 && mailbox[0x74] == 0x40 && mailbox[0x75] == 1 && mailbox[0x78] == 16);
        assert(machine.pc() == recordEntry && machine.run(10000) == S3c2442Stop::budget);
        assert(machine.fastEngine() == bool(FROND_TEST_FAST));
        assert((machine.jitRetired() > 0) == bool(FROND_TEST_FAST));
        assert(cpuGetRegExternal(machine.cpu(), 13) == 0x30010000 && mailbox[0x80] == 0);
        board->softReset();
        assert(machine.pc() == recordEntry && mailbox[0x80] == 1);

        auto access = [&](uint32_t offset, uint32_t value, bool write, unsigned size = 1) {
            assert(cpuMemOpExternal(machine.cpu(), &value, 0x4e000000 + offset, size, write));
            return value;
        };
        auto page = [&](uint8_t command, uint8_t rowHigh) {
            access(4, command, true);
            access(8, 0, true);
            access(8, 0, true);
            access(8, 0, true);
            access(8, rowHigh, true);
        };

        access(0, 0xf777, true, 4);
        access(4, 0x90, true);
        access(8, 0, true);
        assert(access(0xc, 0, false) == 0xec && access(0xc, 0, false) == 0x76);

        page(0x80, 1);
        access(0xc, 0x42, true);
        access(4, 0x10, true);
        assert(access(0xc, 0, false) == 0xc0);
        board->hardReset();
        assert(machine.pc() == recordEntry && machine.run(20) == S3c2442Stop::budget);
        assert(cpuGetRegExternal(machine.cpu(), 13) == 0x30010000 && mailbox[0x80] == 0);
        access(0, 0xf777, true, 4);
        page(0, 0);
        assert(access(0xc, 0, false) == 0xff);
        page(0, 1);
        assert(access(0xc, 0, false) == 0x42);
        access(4, 0x60, true);
        access(8, 0, true);
        access(8, 0, true);
        access(8, 1, true);
        access(4, 0xd0, true);
        assert(access(0xc, 0, false) == 0xc0);
        page(0, 1);
        assert(access(0xc, 0, false) == 0xff);
    }
#if FROND_TEST_FAST
    {
        const uint32_t flashCode[] = {
            0xe3a00003, 0xeafffffd,  // mov r0, #3; b 0.
        };
        constexpr uint32_t readEntry = 0x30010000;
        const uint32_t readCode[] = {
            0xe5c34000,                         // strb r4, [r3]
            0xe3a01010, 0xe5d12000, 0xeafffffd,  // mov r1, #0x10; ldrb r2, [r1]; b to ldrb.
        };
        const BootImage flash{0, false, {{0, reinterpret_cast<const uint8_t*>(flashCode), sizeof flashCode},
                                        {readEntry, reinterpret_cast<const uint8_t*>(readCode), sizeof readCode}}};
        const auto board = Board::create(flash, {}, why);
        assert(board);
        auto& machine = board->machine();
        auto* cpu = machine.cpu();
        auto command = [&](uint32_t address, uint8_t data) {
            assert(cpuMemOpExternal(cpu, &data, address, 1, true));
        };
        assert(machine.fastEngine() && cpuArm920JitOn(cpu));
        assert(machine.run(10000) == S3c2442Stop::budget && machine.jitRetired() > 0);
        assert(cpuGetRegExternal(cpu, 0) == 3);
        command(0xaaa, 0xaa);
        command(0x554, 0x55);
        command(0xaaa, 0xa0);
        command(0, 1);
        assert(machine.run(10000) == S3c2442Stop::budget);
        assert(cpuGetRegExternal(cpu, 0) == 1);

        cpuSetReg(cpu, 15, readEntry + 4);
        const auto before = machine.jitRetired();
        assert(machine.run(10000) == S3c2442Stop::budget && machine.jitRetired() > before);
        assert(cpuGetRegExternal(cpu, 2) == 0xff);
        cpuSetReg(cpu, 3, 0x55);
        cpuSetReg(cpu, 4, 0x98);
        cpuSetReg(cpu, 15, readEntry);
        assert(machine.run(10000) == S3c2442Stop::budget);
        assert(cpuGetRegExternal(cpu, 2) == 'Q');
        command(0, 0xf0);
        assert(machine.run(10000) == S3c2442Stop::budget);
        assert(cpuGetRegExternal(cpu, 2) == 0xff);
    }
#else
    assert(!Board::create(boot, {64, 240, 320, Board::Engine::fast}, why));
#endif
    boot.spans[0].physical = 0x17fffffc;
    assert(!Board::create(boot, {64, 240, 320}, why));
    std::puts("device emulator board: ok");
}
