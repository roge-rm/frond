// The Windermere machine with the Revo board, without firmware: the LCD frame at each depth with its
// palette and the contrast, the keyboard matrix through KSCAN with keys held together, the On key on the
// wake-up pin, the pen on EINT3 with its readings through the SSP, standby ended by the On key, the battery
// and mains inputs, the BQ2018 gauge over HDQ on PD7 and the dock serial port. The
// ROM is a few hand-made instructions; registers are reached through soc.access as the guest would.

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include "CPU.h"
#include "HostInfrared.h"
// HayesModem.h has unused parameters this file's -Wextra -Werror would stop on.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "SerialModem.h"
#pragma GCC diagnostic pop
#include "SerialPrinter.h"
#include "ir/Sir.h"
#include "machine_state_archive.h"
#include "mem.h"
#include "psion_5mx_board.h"
#include "psion5_board.h"
#include "osaris_board.h"
#include "geofox_board.h"
#include "revo_board.h"
#include "revo_sound.h"
#include "revo_gauge.h"
#include "revo_power.h"
#include "windermere_machine.h"

namespace {
uint32_t rd(WindermereMachine& m, uint32_t off, unsigned size = 4) {
    uint32_t v = 0xdeadbeef;
    assert(m.soc.access(off, size, false, v) == WinAccess::ok);
    return v;
}
void wr(WindermereMachine& m, uint32_t off, uint32_t v, unsigned size = 4) {
    assert(m.soc.access(off, size, true, v) == WinAccess::ok);
}

std::unique_ptr<WindermereMachine> make(std::vector<uint32_t> program = {0xeafffffe},
                                      WindermereOptions options = revoBoard::revo(0)) {
    std::vector<uint8_t> rom(program.size() * 4);
    for (size_t i = 0; i < program.size(); ++i)
        for (unsigned b = 0; b < 4; ++b) rom[4 * i + b] = uint8_t(program[i] >> (8 * b));
    std::string error;
    auto m = WindermereMachine::create(options, rom, false, error);
    if (!m) std::fprintf(stderr, "machine: %s\n", error.c_str());
    assert(m);
    return m;
}

void testMc218Rom() {
    const auto options = psion5mxBoard::options(0, psion5mxBoard::Model::mc218);
    assert(options.romChipBytes == 8u << 20 && options.cs1Bytes() == 4u << 20 && options.ramBytes == 16u << 20);
    const auto& eeprom = options.eeprom.bytes;
    constexpr std::string_view name = "Ericsson MC 218", key = "PSIONPSIONPSION";
    assert(revoEeprom::valid(options.eeprom) && eeprom[0x28] == name.size());
    for (size_t i = 0; i < name.size(); ++i) assert((eeprom[0x29 + i] ^ key[i]) == name[i]);
    assert(eeprom[0x38] == 1 && eeprom[0x39] == 1);

    // Read the first word of CS1 through its second mirror in both engines.
    constexpr uint32_t program[] = {0xe59f0004, 0xe5901000, 0xeafffffe, 0x10400000};
    constexpr uint32_t marker = 0x21825900;
    std::vector<uint8_t> rom(options.romChipBytes + options.cs1Bytes());
    for (size_t i = 0; i < std::size(program); ++i)
        for (unsigned b = 0; b < 4; ++b) rom[4 * i + b] = uint8_t(program[i] >> (8 * b));
    for (unsigned b = 0; b < 4; ++b) rom[options.romChipBytes + b] = uint8_t(marker >> (8 * b));
    std::string error;
    auto m = WindermereMachine::create(options, rom, false, error);
    assert(m && m->run(1000) == WinStop::budget && cpuGetRegisters(m->cpu())[1] == marker);
    m->softReset();
    assert(m->setFastEngine(true) && m->run(1000) == WinStop::budget && cpuGetRegisters(m->cpu())[1] == marker);
}

void testFiveMxProBootBoard() {
    const auto options = psion5mxBoard::options(0, psion5mxBoard::Model::series5mxPro);
    assert(options.bootFlash && options.romChipBytes == 128u << 10 && options.cs1Bytes() == 0);
    assert(options.ramBytes == 32u << 20);
    // Load from just past the boot flash and from the empty CS1 window.
    auto m = make({0xe59f000c, 0xe5901000, 0xe59f0008, 0xe5902000, 0xeafffffe, 0x20000, 0x10000000}, options);
    for (bool fast : {false, true}) {
        assert(m->setFastEngine(fast));
        assert(m->run(1000) == WinStop::budget);
        assert(cpuGetRegisters(m->cpu())[1] == UINT32_MAX && cpuGetRegisters(m->cpu())[2] == UINT32_MAX);
        m->softReset();
        assert(rd(*m, 0x400) & WinPower::warmStart);
    }
    m->hardReset(0);
    assert((rd(*m, 0x400) & (WinPower::coldStart | WinPower::warmStart)) == WinPower::coldStart);
    auto osWord = [&](uint32_t offset, uint32_t value) {
        assert(m->writeDram(WindermereMachine::dramBase + offset, &value, sizeof(value)));
    };
    assert(!m->englishProKeyboard());
    osWord(0x80, 0x013f0501);
    osWord(0x84, 0x4fcbb000);
    osWord(0x90, 0x00b00000);
    assert(!m->englishProKeyboard());  // An OS header can arrive before the loader finishes.
    osWord(0x08, 0xabbadaba);
    assert(m->englishProKeyboard());
    osWord(0x90, 0x01000000);
    assert(!m->englishProKeyboard());
    osWord(0x90, 0x00b00000);
    m->softReset();
    assert(m->englishProKeyboard());
    std::string error;
    std::vector<uint8_t> state;
    assert(m->saveState(state, error));
    m->hardReset(0);
    assert(!m->englishProKeyboard());
    assert(m->loadState(state.data(), state.size(), error) && m->englishProKeyboard());
    auto access = [&](uint32_t address, bool write = false, uint32_t value = 0) {
        assert(memAccess(cpuGetMem(m->cpu()), address, 1, write, &value));
        return value;
    };
    constexpr uint32_t etna = psion5mxBoard::etnaBase;
    assert(access(etna + 0x0a) & 1);
    auto& store = sdCardStore(1);
    store.initialize(16384, "0123456789abcdef0123456789abcdef");
    assert(m->insertCompactFlash(false));
    assert(access(etna + 0x0a) == 0x38);
    access(etna + 0x0b, true, 1);
    assert(access(etna + 0x0a) == 0xb8);
    constexpr uint32_t cis = PsionEtna::cardBase;
    assert(access(cis + 10) == 0x18 && access(cis + 14) == 0xdf && access(cis + 16) == 1);
    m->ejectCompactFlash();
    store.reset();
}

void testFiveMxPeripherals() {
    auto m = make({0xeafffffe}, psion5mxBoard::options(0));
    constexpr uint32_t eint2 = 1u << winIrq::eint2;
    assert(m->caseOpen() && !(rd(*m, 0xe04) & 0x40));
    m->setCaseOpen(false);
    assert(!m->caseOpen() && (rd(*m, 0xe04) & 0x40) && !(rd(*m, 0x504) & eint2));
    m->setKey(0, 6, true);
    assert(m->soc.power.wakeLevel && (rd(*m, 0x504) & eint2));
    m->setKey(1, 6, true);
    m->setKey(0, 6, false);
    assert(m->soc.power.wakeLevel);
    m->setKey(1, 6, false);
    assert(!m->soc.power.wakeLevel);
    assert(!m->backlightOn());
    wr(*m, 0xe08, 0x10);
    wr(*m, 0x200, 1);
    assert(m->backlightOn());
    wr(*m, 0xe0c, 0x13);
    assert(m->recorderLightOn() && m->codecGain() == 65536);

    BatteryPower battery;
    assert(BatteryPower::Parse("level 50 battery", battery));
    m->setPower(psion5mxBoard::powerInputs(battery));
    assert(m->soc.ssp.channel[2] == 2550 && m->soc.ssp.channel[6] == psion5mxBoard::backupBattery);
    assert(!(rd(*m, 0x400) & 0x80) && !m->power().chargeLight);
    battery.charging = true;
    m->setPower(psion5mxBoard::powerInputs(battery));
    assert((rd(*m, 0x400) & 0x80) && !(rd(*m, 0xe04) & 0x80));

    m->microphoneSample = [] { return uint8_t(0xaa); };
    wr(*m, 0xa04, 2);
    m->soc.advance(64, 0, 0);
    std::vector<uint8_t> saved;
    std::string error;
    assert(m->saveState(saved, error));
    m->setCaseOpen(true);
    assert(rd(*m, 0xa00) == 0xaa && (rd(*m, 0xa08) & 1));
    assert(m->loadState(saved.data(), saved.size(), error));
    assert(!m->caseOpen() && m->backlightOn() && rd(*m, 0xa00) == 0xaa);
    m->soc.rtc.match = 5;
    m->forwardClock(4);
    assert(m->soc.rtc.seconds == 4 && !(rd(*m, 0x504) & (1u << winIrq::rtcMatch)));
    m->forwardClock(2);
    assert(m->soc.rtc.seconds == 6 && (rd(*m, 0x504) & (1u << winIrq::rtcMatch)));

    auto sleep = [&] {
        wr(*m, 0x40c, 0);
        assert(m->run(16) == WinStop::budget && m->inStandby());
    };
    sleep();
    m->setKey(0, 6, true);
    assert(!m->inStandby() && (m->soc.power.flags & Windermere::wuon));
    m->setKey(0, 6, false);
    wr(*m, 0xb0c, 0xe500);
    sleep();
    m->setPen(true, 310, 120);
    assert(m->inStandby());
    m->setPen(false);
    wr(*m, 0xb0c, 0xe400);
    m->setPen(true, 310, 120);
    assert(!m->inStandby());
    m->setPen(false);
    sleep();
    m->setCaseOpen(true);
    assert(m->inStandby());
    m->setCaseOpen(false);
    wr(*m, 0xe04, 0x40);
    wr(*m, 0xe14, 0x40);
    m->setCaseOpen(true);
    assert(!m->inStandby());
}

void testCompactFlash(bool series5) {
    auto m = make({0xeafffffe}, series5 ? psion5Board::options() : psion5mxBoard::options(0));
    auto* memory = cpuGetMem(m->cpu());
    constexpr uint32_t etna = psion5mxBoard::etnaBase;
    constexpr uint32_t cf = PsionEtna::cardBase;
    constexpr uint32_t io = cf + 3 * PsionEtna::windowSize;
    constexpr uint32_t doorIrq = 1u << winIrq::mediaChange, ataIrq = 1u << winIrq::eint1;
    auto read = [&](uint32_t address, unsigned size = 1) {
        uint32_t value = 0;
        assert(memAccess(memory, address, size, false, &value));
        return value;
    };
    auto write = [&](uint32_t address, uint32_t value, unsigned size = 1) {
        assert(memAccess(memory, address, size, true, &value));
    };
    auto raw = [&] {
        const auto status = series5 ? Eiger::base + Eiger::intStatus : Windermere::base + 0x504;
        return read(status, 4) & (doorIrq | ataIrq);
    };
    auto cardSupply = [&] {
        write(Eiger::base + 0x500, 0x70e1, 4);
        return read(Eiger::base + 0x500, 4);
    };
    auto& store = sdCardStore(1);
    assert(read(etna + 9) & 1);
    if (series5) assert(cardSupply() == 0);
    assert(!m->insertCompactFlash(false));
    constexpr char id[] = "0123456789abcdef0123456789abcdef";
    store.initialize(16384, id);
    const std::array<uint8_t, 512> blank{};
    assert(store.write(8, blank.data()));
    assert(m->insertCompactFlash(false));
    assert(raw() == doorIrq && read(etna + 9) == 0x38 && read(cf) == 0xff);
    write(series5 ? Eiger::base + 0x640 : Windermere::base + 0x414, 0, 4);
    assert(raw() == 0);
    write(etna + 0xb, 3);
    assert(read(etna + 9) == 0x38 && read(cf) == 0xff);
    write(etna + 0xb, 1);
    assert(read(etna + 9) == 0xb8 && read(cf) == 1 && read(cf + 1) == 0xff);
    if (series5) assert(cardSupply() == 3300);
    write(cf + CfConfig::base, 0x41);

    write(io + 7, 0xec);
    assert(read(etna + 6) == 1 && raw() == 0);
    write(etna + 7, 1);
    assert(raw() == ataIrq && (read(io + 0xe) & 8) && raw() == ataIrq);
    write(etna + 8, 1);
    assert(raw() == 0 && read(etna + 6) == 0);
    assert(read(io + 7) & 8);
    const auto dataSize = series5 ? 4 : 2;
    assert(read(io, dataSize) == 0x848a);
    for (unsigned i = 2; i < 512; i += 2) read(io, dataSize);
    assert((read(io + 7) & 8) == 0);

    auto beginWrite = [&] {
        write(io + 2, 1);
        write(io + 3, 8);
        write(io + 4, 0);
        write(io + 5, 0);
        write(io + 6, 0xe0);
        write(io + 7, 0x30);
    };
    beginWrite();
    write(io, 0xa5b6, dataSize);
    std::string error;
    std::vector<uint8_t> saved;
    assert(m->saveState(saved, error));
    m->ejectCompactFlash();
    assert(raw() == doorIrq && read(etna + 6) == 0 && read(io, 2) == 0xffff);
    if (series5) assert(cardSupply() == 0);
    std::array<uint8_t, 512> sector;
    assert(store.read(8, sector.data()) && sector == blank);
    assert(!m->loadState(saved.data(), saved.size(), error) && !m->compactFlashInserted());
    assert(m->insertCompactFlash(false) && m->loadState(saved.data(), saved.size(), error));
    for (unsigned i = 2; i < 512; i += 2) write(io, 0x7856, dataSize);
    assert(store.read(8, sector.data()) && sector[0] == 0xb6 && sector[1] == 0xa5);
    for (unsigned i = 2; i < 512; i += 2) assert(sector[i] == 0x56 && sector[i + 1] == 0x78);
    assert(raw() == ataIrq);
    write(etna + 8, 1);

    m->setCompactFlashWriteProtect(true);
    beginWrite();
    assert((read(io + 7) & 9) == 1 && (read(io + 1) & 4) && raw() == ataIrq);
    std::array<uint8_t, 512> protectedSector;
    assert(store.read(8, protectedSector.data()) && protectedSector == sector);
    write(etna + 0xb, 0);
    assert(raw() == 0 && read(io + 7) == 0xff);
    m->ejectCompactFlash();
    m->setCompactFlashSwapOnLoad(true);
    assert(m->loadState(saved.data(), saved.size(), error));
    assert(!m->compactFlashInserted() && raw() == doorIrq);
    store.reset();
}

// The LCD as EPOC sets it up: 480 x 160, frame at 0xc000d000.
constexpr uint32_t frameBase = 0xc000d000;
void lcdOn(WindermereMachine& m) {
    wr(m, 0x210, frameBase);
    wr(m, 0x220, 0x010109d0);
    wr(m, 0x224, 0x0101089f);
    wr(m, 0x200, 3);
}

void writePalette(WindermereMachine& m, unsigned depth) {
    uint8_t head[32];
    for (unsigned i = 0; i < 16; ++i) {
        // Level 15 - i, so value 0 is the darkest, with the depth in word 0.
        const uint16_t w = uint16_t((15 - i) | (i == 0 ? depth << 12 : 0));
        head[2 * i] = uint8_t(w);
        head[2 * i + 1] = uint8_t(w >> 8);
    }
    assert(m.writeDram(frameBase, head, sizeof head));
}

void testFrame() {
    auto m = make();
    lcdOn(*m);
    const unsigned w = 480, h = 160;
    for (unsigned depth = 0; depth < 3; ++depth) {
        const unsigned bpp = 1u << depth, values = 1u << bpp;
        writePalette(*m, depth);
        // Pixel n gets value n % values, packed from each byte's low bits.
        std::vector<uint8_t> pixels(w * h * bpp / 8);
        for (unsigned p = 0; p < w * h; ++p)
            pixels[p * bpp / 8] |= uint8_t((p % values) << (bpp * (p % (8 / bpp))));
        assert(m->writeDram(frameBase + 32, pixels.data(), pixels.size()));
        WinFrame f;
        assert(m->screen(f));
        assert(f.width == w && f.height == h && f.bpp == bpp && f.level.size() == w * h);
        for (unsigned p = 0; p < w * h; ++p) assert(f.level[p] == 15 - p % values);
    }
    // 8 bpp isn't known.
    writePalette(*m, 3);
    WinFrame f;
    assert(!m->screen(f));
    // Panel off: all clear.
    writePalette(*m, 2);
    wr(*m, 0x200, 2);
    assert(m->screen(f) && f.bpp == 4);
    for (uint8_t l : f.level) assert(l == 0);
    // A frame outside DRAM.
    wr(*m, 0x200, 3);
    wr(*m, 0x210, 0x80000000);
    assert(!m->screen(f));
}

void testContrast() {
    auto m = make();
    lcdOn(*m);
    writePalette(*m, 2);
    std::vector<uint8_t> px(240, 0x10);  // pixels alternate value 0 (level 15) and 1 (level 14)
    assert(m->writeDram(frameBase + 32, px.data(), px.size()));
    // ECust's setting 10: PB2-5 = ~10 & 15 = 5, PD5 = 1 (bit 4 of ~10).
    wr(*m, 0xe04, 5 << 2);
    wr(*m, 0xe0c, 1 << 5);
    assert(m->contrast() == 10);
    std::vector<uint8_t> grey;
    unsigned w = 0, h = 0;
    assert(m->screenGrey(grey, w, h) && w == 480 && h == 160);
    assert(grey[0] == 0 && grey[1] == revoBoard::shade(14, 10) && grey[480 * 2] == 0);
    // Every level is evenly spaced at the default, and darker at a higher setting.
    for (unsigned l = 0; l < 16; ++l) assert(revoBoard::shade(uint8_t(l), 10) == 255 - l * 17);
    assert(revoBoard::shade(8, 20) < revoBoard::shade(8, 10) && revoBoard::shade(8, 0) > revoBoard::shade(8, 10));
    assert(revoBoard::shade(0, 31) < 255 && revoBoard::shade(0, 20) == 255);
    // The user's offset moves it and clamps.
    m->userContrast = 5;
    assert(m->contrast() == 15);
    m->userContrast = 40;
    assert(m->contrast() == 31);
    m->userContrast = -40;
    assert(m->contrast() == 0);
    m->userContrast = 0;
    wr(*m, 0xe04, 0);
    wr(*m, 0xe0c, 0);
    assert(m->contrast() == 31);
}

// Port A as EKeyb reads it after picking columns with KSCAN.
uint8_t scan(WindermereMachine& m, uint32_t kscan) {
    wr(m, 0xe28, kscan, 1);
    return uint8_t(rd(m, 0xe00, 1) & 0x7f);
}

void testKeyboard() {
    auto m = make();
    wr(*m, 0xe10, 0, 1);  // port A all inputs
    for (unsigned c = 0; c < 8; ++c) assert(scan(*m, 8 + c) == 0);
    assert(scan(*m, 0) == 0);
    // Every key in the table reads at its own spot alone.
    for (const auto& k : revoBoard::revoKeys) {
        m->setKey(k.column, k.row, true);
        assert(scan(*m, 0) == 1u << k.row && scan(*m, 1) == 0 && scan(*m, 2) == 0);
        for (unsigned c = 0; c < 8; ++c) assert(scan(*m, 8 + c) == (c == k.column ? 1u << k.row : 0));
        m->setKey(k.column, k.row, false);
    }
    // Several held, in one column and across columns: each column reads only its own, no ghosts.
    const auto* a = revoBoard::findKey("a");
    const auto* s = revoBoard::findKey("s");
    const auto* q = revoBoard::findKey("q");
    const auto* shift = revoBoard::findKey("lshift");
    const auto* space = revoBoard::findKey("space");
    assert(a && s && q && shift && space && a->column == s->column);
    for (const auto* k : {a, s, q, shift, space}) m->setKey(k->column, k->row, true);
    assert(scan(*m, 8 + a->column) == ((1u << a->row) | (1u << s->row)));
    assert(scan(*m, 8 + q->column) == 1u << q->row);
    assert(scan(*m, 8 + shift->column) == ((1u << shift->row) | (1u << space->row)));
    assert(scan(*m, 0) == ((1u << a->row) | (1u << s->row) | (1u << q->row) | (1u << shift->row) | (1u << space->row)));
    for (unsigned c = 0; c < 8; ++c)
        if (c != a->column && c != q->column && c != shift->column) assert(scan(*m, 8 + c) == 0);
    m->setKey(s->column, s->row, false);
    assert(scan(*m, 8 + a->column) == 1u << a->row);
    // A row pin the guest drives reads its latch, not the key.
    wr(*m, 0xe00, 0, 1);
    wr(*m, 0xe10, 1u << a->row, 1);
    assert(!(scan(*m, 8 + a->column) & (1u << a->row)));
    // Names and spots.
    assert(revoBoard::findKey("esc")->column == revoBoard::onColumn && revoBoard::findKey("esc")->row == revoBoard::onRow);
    assert(!revoBoard::findKey("nope"));
}

void testOnKey() {
    auto m = make();
    assert(!(rd(*m, 0x504) & (1u << winIrq::eint2)) && !(rd(*m, 0x400) & 0x300));
    m->setKey(revoBoard::onColumn, revoBoard::onRow, true);
    assert(rd(*m, 0x504) & (1u << winIrq::eint2));
    assert((rd(*m, 0x400) & 0x300) == 0x300);
    wr(*m, 0x420, 0);  // E2EOI
    assert(!(rd(*m, 0x504) & (1u << winIrq::eint2)));
    // Held: no new edge.
    m->setKey(revoBoard::onColumn, revoBoard::onRow, true);
    assert(!(rd(*m, 0x504) & (1u << winIrq::eint2)));
    m->setKey(revoBoard::onColumn, revoBoard::onRow, false);
    assert((rd(*m, 0x400) & 0x300) == 0x200);
    wr(*m, 0x41c, 0);  // STFCLR
    assert(!(rd(*m, 0x400) & 0x300));
    // Other keys don't touch the pin.
    m->setKey(0, 0, true);
    assert(!(rd(*m, 0x504) & (1u << winIrq::eint2)) && !(rd(*m, 0x400) & 0x300));
}

// One ADS7843 conversion as EKern does it: command, 0, 0 out; the 2nd and 3rd frames back hold the result.
uint16_t convert(WindermereMachine& m, unsigned channel) {
    wr(m, 0xb00, 0x87);
    for (uint32_t f : {(0x80u | channel << 4) << 8, 0u, 0u}) wr(m, 0xb0c, f);
    uint32_t r[3];
    for (auto& v : r) v = rd(m, 0xb0c);
    return uint16_t(((r[1] & 0x7f) << 5) | ((r[2] & 0xf8) >> 3));
}

void testPen() {
    auto m = make();
    assert(!(rd(*m, 0x504) & (1u << winIrq::eint3)));
    // Points on the LCD and on the panel around it come back where they went in.
    const int points[][2] = {{0, 0}, {479, 159}, {240, 80}, {455, 105}, {12, 140}, {-30, 40}, {200, 190}};
    for (const auto& p : points) {
        m->setPen(true, p[0], p[1]);
        assert(m->penDown() && (rd(*m, 0x504) & (1u << winIrq::eint3)));
        const uint16_t rawX = convert(*m, revoBoard::touchXChannel), rawY = convert(*m, revoBoard::touchYChannel);
        int x = 0, y = 0;
        revoBoard::touchPoint(rawX, rawY, x, y);
        assert(x == p[0] && y == p[1]);
    }
    // The interrupt reaches the CPU only once enabled, and goes with the pen.
    wr(*m, 0x508, 1u << winIrq::eint3);
    assert(rd(*m, 0x500) & (1u << winIrq::eint3));
    m->setPen(false);
    assert(!m->penDown() && !(rd(*m, 0x504) & (1u << winIrq::eint3)) && !rd(*m, 0x500));
    // Readings run from the left of the LCD to the right as X grows, and from the bottom up as Y grows.
    uint16_t x0, y0, x1, y1;
    revoBoard::touchReading(0, 0, x0, y0);
    revoBoard::touchReading(479, 159, x1, y1);
    assert(x1 > x0 && y1 < y0);
}

void testStandby() {
    // mov r0, #0x80000000; mov r1, #0x40; str r1, [r0, #0x508] (INTENS EINT2); str r1, [r0, #0x40c] (STBY);
    // mov r2, #1; b .
    auto m = make({0xe3a00102, 0xe3a01040, 0xe5801508, 0xe580140c, 0xe3a02001, 0xeafffffe});
    assert(m->run(36864) == WinStop::budget);
    assert(m->inStandby() && m->soc.power.standbys == 1);
    // Time runs on in standby: the tick keeps counting but isn't enabled, so nothing wakes it.
    const uint64_t ticks = m->soc.rtc.ticks;
    assert(m->run(36864000 / 8) == WinStop::budget && m->inStandby() && m->soc.rtc.ticks > ticks);
    assert(cpuGetRegisters(m->cpu())[2] == 0);
    // Another key doesn't: the keyboard has no interrupt (EKeyb polls) and only Esc drives the wake-up pin.
    const auto* enter = revoBoard::findKey("enter");
    assert(enter && !(enter->column == revoBoard::onColumn && enter->row == revoBoard::onRow));
    m->setKey(enter->column, enter->row, true);
    assert(m->run(368640) == WinStop::budget && m->inStandby());
    assert(cpuGetRegisters(m->cpu())[2] == 0 && !(m->soc.power.flags & Windermere::wuon));
    assert(!(m->soc.intc.raw & (1u << winIrq::eint2)));
    m->setKey(enter->column, enter->row, false);
    // On does; the CPU goes on after the STBY write (and takes no interrupt, as IRQs are off after reset).
    m->setKey(revoBoard::onColumn, revoBoard::onRow, true);
    assert(m->run(36864) == WinStop::budget && !m->inStandby());
    assert(cpuGetRegisters(m->cpu())[2] == 1);
    assert(m->idleCycles() > 36864000 / 8);
}
}

// The Revo's case switch on PB6, as on the 5mx: high when closed, kept in a save, open from a save made
// before it had one, and opening wakes standby only while ECust drives PB6 high.
void testRevoCase() {
    // mov r0, #0x80000000; mov r1, #0x40; str r1, [r0, #0x508] (INTENS EINT2); str r1, [r0, #0x40c] (STBY);
    // mov r2, #1; b .
    const std::vector<uint32_t> program = {0xe3a00102, 0xe3a01040, 0xe5801508, 0xe580140c, 0xe3a02001, 0xeafffffe};
    auto m = make(program);
    assert(m->caseOpen() && !(rd(*m, 0xe04) & 0x40));
    revoPower::Inputs power = m->power();
    power.charger = true;
    m->setPower(power);
    m->setCaseOpen(false);
    assert(!m->caseOpen() && (rd(*m, 0xe04) & 0xc0) == 0xc0);
    m->setCaseOpen(true);
    assert(m->caseOpen() && (rd(*m, 0xe04) & 0xc0) == 0x80);
    m->setCaseOpen(false);

    std::string why;
    std::vector<uint8_t> saved;
    assert(m->saveState(saved, why));
    auto loaded = make(program);
    assert(loaded->caseOpen());
    assert(loaded->loadState(saved.data(), saved.size(), why));
    assert(!loaded->caseOpen() && (rd(*loaded, 0xe04) & 0x40));
    // The same state without the REVB section loads open.
    {
        StateContainerReader file;
        assert(file.open(saved.data(), saved.size()) == StateContainerError::ok);
        assert(file.find(stateFourcc("REVB")));
        std::vector<uint8_t> old;
        StateContainerWriter writer(old, file.coreRevision, file.layoutFingerprint, file.flags);
        for (const char* name : {"WINI", "CPU ", "ICAC", "TLB ", "C710", "DRAM", "BLKS", "EEPR", "BQ18", "CODC", "MACH"}) {
            const char fourcc[5] = {name[0], name[1], name[2], name[3], 0};
            const StateSection* s = file.find(stateFourcc(fourcc));
            assert(s);
            StateWriter w = writer.begin(s->fourcc, s->version);
            w.DoBuffer(const_cast<uint8_t*>(saved.data() + s->offset), size_t(s->size));
            writer.end();
        }
        writer.finish();
        auto before = make(program);
        before->setCaseOpen(false);
        assert(before->loadState(old.data(), old.size(), why));
        assert(before->caseOpen() && !(rd(*before, 0xe04) & 0x40));
    }

    // Closed, standby, PB6 an input: opening doesn't wake it.
    assert(m->run(36864) == WinStop::budget && m->inStandby());
    m->setCaseOpen(true);
    assert(m->inStandby() && !(rd(*m, 0xe04) & 0x40));
    // Closed again with PB6 driven high: opening wakes it and the CPU goes on.
    m->setCaseOpen(false);
    wr(*m, 0xe04, 0x40);
    wr(*m, 0xe14, 0x40);
    m->setCaseOpen(true);
    assert(!m->inStandby() && (m->soc.power.flags & Windermere::wuon));
    assert(m->run(36864) == WinStop::budget && cpuGetRegisters(m->cpu())[2] == 1);
}

// A source raised but masked (the pen's EINT3 with INTENS only letting EINT2 through) leaves the machine in
// standby; enabling it wakes it.
void testMaskedWake() {
    auto m = make({0xe3a00102, 0xe3a01040, 0xe5801508, 0xe580140c, 0xe3a02001, 0xeafffffe});
    assert(m->run(36864) == WinStop::budget && m->inStandby());
    m->setPen(true, 100, 50);
    assert(rd(*m, 0x504) & (1u << winIrq::eint3));
    assert(m->run(368640) == WinStop::budget && m->inStandby());
    assert(cpuGetRegisters(m->cpu())[2] == 0);
    wr(*m, 0x508, (1u << winIrq::eint2) | (1u << winIrq::eint3));
    assert(m->run(36864) == WinStop::budget && !m->inStandby());
    assert(cpuGetRegisters(m->cpu())[2] == 1);
}

// The clock on a cold start: PWRSR's cold start flag is set at power on and on a hard reset, not on a soft
// one, and STFCLR clears it. The first setting of the seconds after a cold start, when it is EPOC's default
// time, is dropped whole in either half order; later ones go in, as does any after the first standby. A soft
// reset keeps the RTC and drops nothing; a hard reset keeps the RTC too.
void testColdStartClock() {
    auto setRtc = [](WindermereMachine& m, uint32_t s) { wr(m, 0xd04, s >> 16); wr(m, 0xd00, s & 0xffff); };
    auto rtc = [](WindermereMachine& m) { return rd(m, 0xd00) | rd(m, 0xd04) << 16; };
    WindermereOptions o = revoBoard::revo(849106553);
    std::string error;
    auto m = WindermereMachine::create(o, std::vector<uint8_t>{0xfe, 0xff, 0xff, 0xea}, false, error);
    assert(m);
    assert(rd(*m, 0x400) & WinPower::coldStart);
    wr(*m, 0x41c, 0);
    assert(!(rd(*m, 0x400) & WinPower::coldStart));
    setRtc(*m, 36600);
    assert(rtc(*m) == 849106553);
    setRtc(*m, 900000000);
    assert(rtc(*m) == 900000000);

    m->softReset();
    assert(!(rd(*m, 0x400) & WinPower::coldStart) && rtc(*m) == 900000000);
    setRtc(*m, 900000100);
    assert(rtc(*m) == 900000100);

    m->hardReset(m->soc.rtc.seconds);
    assert((rd(*m, 0x400) & WinPower::coldStart) && rtc(*m) == 900000100);
    setRtc(*m, 36600);
    assert(rtc(*m) == 900000100);

    // The default time with the low half first is dropped too; a setting that isn't the default goes in and
    // ends the cold start, so the default after it goes in.
    m->hardReset(900000100);
    wr(*m, 0xd00, 36600 & 0xffff);
    wr(*m, 0xd04, 36600 >> 16);
    assert(rtc(*m) == 900000100 && !m->soc.rtc.keepNextSet);
    m->hardReset(900000100);
    setRtc(*m, 900000200);
    assert(rtc(*m) == 900000200 && !m->soc.rtc.keepNextSet);
    setRtc(*m, 36600);
    assert(rtc(*m) == 36600);
    // A cold start that switches off before EPOC's setting: the first standby ends it, so the user's first
    // setting goes in, even the default time.
    m->hardReset(900000100);
    wr(*m, 0x40c, 0);
    assert(!m->soc.rtc.keepNextSet);
    setRtc(*m, 36600);
    assert(rtc(*m) == 36600);
    // 10:10 on 1 Jan of a later ROM year is EPOC's too; 10:10 on 2 Jan isn't.
    assert(WinRtc::epocDefaultTime(36600) && WinRtc::epocDefaultTime(366 * 86400 + 36600));
    assert(WinRtc::epocDefaultTime(revoBoard::secondsFrom2000(2001, 1, 1, 10, 10, 0)));
    assert(!WinRtc::epocDefaultTime(86400 + 36600) && !WinRtc::epocDefaultTime(36601));

    // Off, EPOC's own setting goes in, as on the real Revo.
    o.keepClockOnColdStart = false;
    auto real = WindermereMachine::create(o, std::vector<uint8_t>{0xfe, 0xff, 0xff, 0xea}, false, error);
    assert(real);
    setRtc(*real, 36600);
    assert(rtc(*real) == 36600);

    // The runner's host time: seconds from 2000-01-01.
    assert(revoBoard::secondsFrom2000(2000, 1, 1, 0, 0, 0) == 0);
    assert(revoBoard::secondsFrom2000(2000, 1, 1, 10, 10, 0) == 36600);
    assert(revoBoard::secondsFrom2000(2000, 3, 1, 0, 0, 0) == 60 * 86400);
    assert(revoBoard::secondsFrom2000(2026, 11, 27, 14, 55, 53) == 849106553);
    assert(revoBoard::secondsFrom2000(1999, 12, 31, 23, 59, 59) == -1);
}

// Across a reset: On held is the pin's level only (no WUON, no EINT2), the --adc levels come back on the
// touch channels with the pen up and the pen's readings with it down, and port A keeps PA7's board level
// beside the key rows.
void testReset() {
    WindermereOptions o = revoBoard::revo(0);
    o.adc[revoBoard::touchXChannel] = 1234;
    o.adc[revoBoard::touchYChannel] = 567;
    o.pinLevels[0] = 0x80;
    std::string error;
    auto m = WindermereMachine::create(o, std::vector<uint8_t>{0xfe, 0xff, 0xff, 0xea}, false, error);
    assert(m);
    m->setKey(revoBoard::onColumn, revoBoard::onRow, true);
    m->start();
    assert(m->soc.power.wakeLevel && !(m->soc.power.flags & Windermere::wuon));
    assert(!(rd(*m, 0x504) & (1u << winIrq::eint2)));
    // A press after the reset is seen.
    m->setKey(revoBoard::onColumn, revoBoard::onRow, false);
    m->setKey(revoBoard::onColumn, revoBoard::onRow, true);
    assert((m->soc.power.flags & Windermere::wuon) && (rd(*m, 0x504) & (1u << winIrq::eint2)));
    m->setKey(revoBoard::onColumn, revoBoard::onRow, false);

    m->setPen(true, 200, 80);
    const uint16_t penX = m->soc.ssp.channel[revoBoard::touchXChannel], penY = m->soc.ssp.channel[revoBoard::touchYChannel];
    assert(penX != 1234 && penY != 567);
    m->start();
    assert(m->soc.ssp.channel[revoBoard::touchXChannel] == penX && m->soc.ssp.channel[revoBoard::touchYChannel] == penY);
    assert(rd(*m, 0x504) & (1u << winIrq::eint3));
    m->setPen(false);
    m->start();
    assert(m->soc.ssp.channel[revoBoard::touchXChannel] == 1234 && m->soc.ssp.channel[revoBoard::touchYChannel] == 567);

    // KSCAN 0 (all columns) with a key down in row 2: PA2 and PA7.
    m->setKey(0, 2, true);
    wr(*m, 0xe28, 0);
    assert(rd(*m, 0xe00) == 0x84);
    m->setKey(0, 2, false);
    assert(rd(*m, 0xe00) == 0x80);
}

// A saved state carries on in a new machine as the first one does, and a refused state leaves the machine
// as it was. The program counts in DRAM with timer 1 running at 512 kHz periodic.
void testState() {
    const std::vector<uint32_t> program = {0xe3a00103, 0xe2811001, 0xe5801000, 0xeafffffc};
    std::vector<uint8_t> saved, ranOn, refusedBefore, refusedAfter;
    std::string why;
    {
        auto m = make(program);
        wr(*m, 0xc00, 300);
        wr(*m, 0xc08, 0xc8);
        m->setKey(3, 2, true);
        m->setPen(true, -30, 190);
        m->userContrast = 4;
        assert(m->run(100000) == WinStop::budget);
        assert(m->saveState(saved, why));
        assert(m->run(250000) == WinStop::budget);
        assert(m->saveState(ranOn, why));
    }
    auto m = make(program);
    assert(m->loadState(saved.data(), saved.size(), why));
    assert(m->keyDown(3, 2) && m->penDown() && m->userContrast == 4);
    assert(m->run(250000) == WinStop::budget);
    std::vector<uint8_t> loaded;
    assert(m->saveState(loaded, why));
    assert(loaded == ranOn);

    // Cut short, then from another ROM: both refused with the machine left as it was.
    assert(m->saveState(refusedBefore, why));
    const std::vector<uint8_t> bad(saved.begin(), saved.end() - 7);
    assert(!m->loadState(bad.data(), bad.size(), why));
    assert(m->saveState(refusedAfter, why) && refusedAfter == refusedBefore);
    m.reset();
    auto other = make({0xeafffffe});
    assert(other->saveState(refusedBefore, why));
    assert(!other->loadState(saved.data(), saved.size(), why));
    assert(other->saveState(refusedAfter, why) && refusedAfter == refusedBefore);
}

// The codec on guest time: a sample every 125 us whatever the run's slices, the interrupt at half full, and
// the FIFO and sample clock carried through a save and load.
void testCodecState() {
    const std::vector<uint32_t> program = {0xeafffffe};
    std::vector<uint8_t> saved, ranOn;
    std::string why;
    uint64_t sent = 0;
    {
        auto m = make(program);
        m->soc.codecSent = [&](uint8_t, uint64_t) { ++sent; };
        wr(*m, 0xa04, 3, 1);
        for (uint8_t b = 0; b < 8; ++b) wr(*m, 0xa00, 0x80 + b, 1);
        assert(rd(*m, 0xa08) == 2);
        // 18.432 MHz: 2304 clocks a sample. Three go in 7000 clocks, the interrupt not yet up.
        assert(m->run(7000) == WinStop::budget);
        assert(m->soc.codec.played == 3 && m->soc.codec.count == 5 && !(m->soc.intc.raw & (1u << winIrq::codec)));
        assert(m->saveState(saved, why));
        for (unsigned n = 0; n < 50; ++n) assert(m->run(1000) == WinStop::budget);
        assert(m->soc.codec.played == 24 && m->soc.codec.count == 0 && m->soc.codec.underruns == 16);
        assert(m->soc.intc.raw & (1u << winIrq::codec));
        assert(m->saveState(ranOn, why));
        assert(sent == 24);
    }
    // The same runs after the load come to the same state.
    auto m = make(program);
    assert(m->loadState(saved.data(), saved.size(), why));
    assert(m->soc.codec.played == 3 && m->soc.codec.count == 5 && m->soc.codec.on());
    for (unsigned n = 0; n < 50; ++n) assert(m->run(1000) == WinStop::budget);
    std::vector<uint8_t> loaded;
    assert(m->saveState(loaded, why));
    assert(loaded == ranOn);
    // A version 7 state (no CODC section, its own layout fingerprint) loads with the FIFO empty and runs on.
    {
        StateContainerReader file;
        assert(file.open(saved.data(), saved.size()) == StateContainerError::ok);
        std::vector<uint8_t> old;
        StateContainerWriter writer(old, file.coreRevision,
                                    stateLayoutMix(stateLayoutMix(0xcbf29ce484222325ull, 0x57494e44), 7), file.flags);
        for (const char* name : {"WINI", "CPU ", "ICAC", "TLB ", "C710", "DRAM", "BLKS", "EEPR", "BQ18", "MACH"}) {
            const char fourcc[5] = {name[0], name[1], name[2], name[3], 0};
            const StateSection* s = file.find(stateFourcc(fourcc));
            assert(s);
            const bool machine = s->version == WindermereMachine::stateVersion;
            StateWriter w = writer.begin(s->fourcc, machine ? 7 : s->version);
            w.DoBuffer(const_cast<uint8_t*>(saved.data() + s->offset), size_t(s->size));
            writer.end();
        }
        assert(file.find(stateFourcc("CODC")));
        writer.finish();
        auto v7 = make(program);
        assert(v7->loadState(old.data(), old.size(), why));
        assert(v7->soc.codec.on() && v7->soc.codec.count == 0 && v7->soc.codec.phase == 0 && v7->soc.codec.played == 0);
        const uint64_t at = v7->nanoseconds();
        for (unsigned n = 0; n < 50; ++n) assert(v7->run(1000) == WinStop::budget);
        assert(v7->nanoseconds() > at && v7->soc.codec.played == 21 && v7->soc.codec.underruns == 21);
        // A state with an unknown fingerprint is still refused.
        std::vector<uint8_t> bad;
        StateContainerWriter badWriter(bad, file.coreRevision, 12345, file.flags);
        badWriter.finish();
        assert(!v7->loadState(bad.data(), bad.size(), why));
    }
    // A restart sends 0x55 first, not the last sound's byte.
    {
        auto r = make(program);
        wr(*r, 0xa04, 3, 1);
        wr(*r, 0xa00, 0xaa, 1);
        assert(r->run(3000) == WinStop::budget && r->soc.codec.out == 0xaa);
        wr(*r, 0xa04, 0, 1);
        wr(*r, 0xa04, 3, 1);
        assert(r->soc.codec.out == 0x55);
    }
    // Off, no events: a long run takes one step.
    wr(*m, 0xa04, 0, 1);
    const uint64_t played = m->soc.codec.played;
    assert(m->run(10000000) == WinStop::budget && m->soc.codec.played == played);
}

// The clock multiplier (Faster and Uncapped): the CPU gets num / den times the clocks a guest second, so the
// same clocks take less guest time and the timers count less of them; 1 / 1 is PWRCNT's clock.
void testClockMultiplier() {
    WindermereOptions o = revoBoard::revo(0);
    std::string error;
    auto m = WindermereMachine::create(o, std::vector<uint8_t>{0xfe, 0xff, 0xff, 0xea}, false, error);
    assert(m);
    const uint64_t hz = m->soc.cpuHz();
    assert(m->runHz() == hz);
    const uint64_t clocks = hz / 100;
    uint64_t ns = m->nanoseconds();
    assert(m->run(clocks) == WinStop::budget);
    const uint64_t plain = m->nanoseconds() - ns;
    m->setClockMultiplier(2, 1);
    assert(m->runHz() == 2 * hz);
    ns = m->nanoseconds();
    assert(m->run(clocks) == WinStop::budget);
    const uint64_t doubled = m->nanoseconds() - ns;
    assert(doubled * 2 >= plain - 2 && doubled * 2 <= plain + 2);
    m->setClockMultiplier(0, 0);
    assert(m->runHz() == hz);
    // Uncapped's rate, never under PWRCNT's clock, follows a PWRCNT change at once.
    m->setClockRate(100000000);
    assert(m->runHz() == 100000000);
    m->setClockRate(1000);
    assert(m->runHz() == hz);
    m->soc.power.pwrcnt ^= 4;
    const uint64_t other = m->soc.cpuHz();
    assert(other != hz && m->runHz() == other);
    m->setClockRate(100000000);
    assert(m->runHz() == 100000000);
    m->soc.power.pwrcnt ^= 4;
    m->setClockMultiplier(1, 1);
    assert(m->runHz() == hz);
}

// The battery setting as EKern reads it: every level's channel 2 gives that level back through EKern's sums
// on battery and while charging (six levels on battery a level out), mains on PWRSR bit 7, the charger on PB7, the battery low FIQ on the line's
// rise only, and all of it through a reset and a state load.
void testPower() {
    for (bool charger : {false, true})
        for (unsigned p = 0; p <= 100; ++p) {
            const uint16_t n = revoPower::batteryCount(p, charger);
            const unsigned got = revoPower::levelFor(revoPower::chargeMah(revoPower::batteryMv(n, revoPower::referenceCount), charger));
            // On battery EKern's table is too steep for these to have a count of their own: the next one reads.
            const bool none = !charger && (p == 31 || p == 33 || p == 63 || p == 65 || p == 68 || p == 72);
            if (none ? got + 1 < p || got > p + 1 : got != p)
                std::fprintf(stderr, "level %u%s: channel 2 %u reads %u\n", p, charger ? " charging" : "", n, got);
            assert(none ? got + 1 >= p && got <= p + 1 : got == p);
        }
    BatteryPower b;
    assert(BatteryPower::Parse("level 40 battery", b));
    auto m = make();
    m->setPower(revoPower::inputs(b));
    assert(convert(*m, 2) == revoPower::batteryCount(40, false) && convert(*m, 6) == revoPower::referenceCount);
    assert(!(rd(*m, 0x400) & 0x80));
    wr(*m, 0xe14, 0x00, 1);  // PB7 an input
    assert(!(rd(*m, 0xe04, 1) & 0x80));
    assert(!(m->soc.intc.raw & (1u << winIrq::batteryLow)));
    assert(BatteryPower::Parse("level 40 charging", b));
    m->setPower(revoPower::inputs(b));
    assert(rd(*m, 0x400) & 0x80);
    assert(rd(*m, 0xe04, 1) & 0x80);
    assert(m->power().chargeLight);
    assert(convert(*m, 2) == revoPower::batteryCount(40, true));
    // Full on the charger: mains, the charger stopped, no light.
    m->setPower(revoPower::inputs(BatteryPower{}));
    assert((rd(*m, 0x400) & 0x80) && !(rd(*m, 0xe04, 1) & 0x80) && !m->power().chargeLight);
    // Level 0 on battery: battery low once; STFCLR leaves mains alone.
    assert(BatteryPower::Parse("level 0 battery", b));
    m->setPower(revoPower::inputs(b));
    assert(m->soc.intc.raw & (1u << winIrq::batteryLow));
    wr(*m, 0x410, 0);
    m->setPower(revoPower::inputs(b));
    assert(!(m->soc.intc.raw & (1u << winIrq::batteryLow)));
    // The line stays up at level 0: a reset or a state load latches it again.
    m->softReset();
    assert(m->soc.intc.raw & (1u << winIrq::batteryLow));
    wr(*m, 0x410, 0);
    m->hardReset(0);
    assert(m->soc.intc.raw & (1u << winIrq::batteryLow));
    wr(*m, 0x410, 0);
    {
        std::vector<uint8_t> low;
        std::string why;
        assert(m->saveState(low, why));
        // A load restores the latch as saved (cleared here), whatever this machine had.
        auto other = make();
        other->setPower(revoPower::inputs(b));
        assert(other->loadState(low.data(), low.size(), why));
        assert(!(other->soc.intc.raw & (1u << winIrq::batteryLow)));
        other->setPower(revoPower::inputs(b));
        assert(!(other->soc.intc.raw & (1u << winIrq::batteryLow)));
        auto full = make();
        assert(full->loadState(low.data(), low.size(), why));
        assert(!(full->soc.intc.raw & (1u << winIrq::batteryLow)));
        // A state saved with the line down, loaded where the setting has it up: the setting raises it.
        auto fine = make();
        std::vector<uint8_t> high;
        assert(fine->saveState(high, why));
        auto lowSet = make();
        lowSet->setPower(revoPower::inputs(b));
        assert(lowSet->loadState(high.data(), high.size(), why));
        assert(!(lowSet->soc.intc.raw & (1u << winIrq::batteryLow)));
        lowSet->setPower(revoPower::inputs(b));
        assert(lowSet->soc.intc.raw & (1u << winIrq::batteryLow));
    }
    m->setPower(revoPower::inputs(BatteryPower{}));
    wr(*m, 0x41c, 0);
    assert(rd(*m, 0x400) & 0x80);
    // Resets and a load keep the setting.
    assert(BatteryPower::Parse("level 70 charging", b));
    m->setPower(revoPower::inputs(b));
    m->softReset();
    assert((rd(*m, 0x400) & 0x80) && convert(*m, 2) == revoPower::batteryCount(70, true));
    m->hardReset(0);
    assert((rd(*m, 0x400) & 0x80) && convert(*m, 2) == revoPower::batteryCount(70, true));
    std::vector<uint8_t> saved;
    std::string why;
    assert(m->saveState(saved, why));
    auto other = make();
    assert(other->loadState(saved.data(), saved.size(), why));
    assert(!(rd(*other, 0x400) & 0x80) && convert(*other, 2) == other->power().battery);
}

// HDQ on PD7 as EKern drives it, at the CPU's clock: a break, an address and data byte LSB first, a 1 a short
// low and a 0 a long one; then a read, the gauge's answer bit by bit a break apart. The counts follow the
// battery's charge, the clear register clears them, and the gauge and its RAM stay through a hard reset and
// a state load.
struct Hdq {
    WindermereMachine& m;
    uint64_t unitNs;
    // Runs the guest's loop for ns of guest time.
    void wait(uint64_t ns) {
        const uint64_t end = m.nanoseconds() + ns;
        while (m.nanoseconds() < end) assert(m.run(std::max<uint64_t>(1, (end - m.nanoseconds()) * m.runHz() / 1000000000)) == WinStop::budget);
    }
    void line(bool high) { wr(m, 0xe0c, high ? 0x80 : 0x00, 1); }
    void brk() { line(false); wait(200 * unitNs); line(true); wait(40 * unitNs); }
    void bit(bool one) { line(false); wait(20 * unitNs); if (one) line(true); wait(70 * unitNs); line(true); wait(100 * unitNs); }
    void byte(uint8_t v) { for (unsigned i = 0; i < 8; ++i) bit((v >> i) & 1); }
    void write(uint8_t a, uint8_t v) { brk(); byte(a | 0x80); byte(v); }
    // Reads as EKern does: wait for low, sample 72 later, wait for high.
    int read(uint8_t a) {
        brk();
        byte(a);
        wr(m, 0xe1c, 0x80, 1);  // PD7 an input (the DDR sense is inverted on port D)
        unsigned v = 0;
        for (unsigned i = 0; i < 8; ++i) {
            unsigned passes = 0;
            while (m.gauge.released(m.nanoseconds())) {
                if (++passes > 4000) return -1;
                wait(unitNs);
            }
            wait(72 * unitNs);
            if (m.gauge.released(m.nanoseconds())) v |= 1u << i;
            wait(71 * unitNs);
            while (!m.gauge.released(m.nanoseconds())) wait(unitNs);
        }
        wr(m, 0xe1c, 0x00, 1);
        return int(v);
    }
};

void testGauge() {
    auto m = make();
    wr(*m, 0x404, 4);  // 36.864 MHz
    wr(*m, 0xe1c, 0x00, 1);
    // EKern's delays are instruction loops, so at Faster and Uncapped they take that much less guest time:
    // Original, 2x, then Uncapped at 500 MHz and 4 GHz, switched on the same machine.
    struct Rate { uint64_t num, den, hz; };
    for (const Rate& r : {Rate{1, 1, 0}, Rate{2, 1, 0}, Rate{1, 1, 500000000}, Rate{1, 1, 4000000000ull}})
    for (uint64_t unit : {1000u, 2100u}) {
        if (r.hz) m->setClockRate(r.hz);
        else m->setClockMultiplier(r.num, r.den);
        Hdq h{*m, std::max<uint64_t>(1, unit * m->soc.cpuHz() / m->runHz())};
        h.line(true);
        h.wait(3000000);  // the line idles high
        h.write(0x72, 0xaa);
        h.write(0x70, 0x5a);
        assert(m->gauge.ram[0x72] == 0xaa && m->gauge.ram[0x70] == 0x5a);
        assert(h.read(0x72) == 0xaa && h.read(0x70) == 0x5a);
        // The gauge's level changes are events: the next one is never in the past.
        h.brk();
        h.byte(0x72);
        wr(*m, 0xe1c, 0x80, 1);
        for (uint64_t at = m->gauge.nextChange(m->nanoseconds()); at != UINT64_MAX; at = m->gauge.nextChange(m->nanoseconds())) {
            assert(at > m->nanoseconds());
            h.wait(at - m->nanoseconds());
        }
        wr(*m, 0xe1c, 0x00, 1);
        h.write(0x72, 0);
        assert(m->gauge.ram[0x72] == 0);
    }
    m->setClockMultiplier(1, 1);
    // Counts: the first setting is where the battery is; a fall adds to the discharge count, a rise to the
    // charge count over the charge efficiency.
    BatteryPower b;
    assert(BatteryPower::Parse("level 50 battery", b));
    m->gauge.clear();
    m->setPower(revoPower::inputs(b));
    assert(m->gauge.dcr == 0 && m->gauge.ccr == 0);
    assert(BatteryPower::Parse("level 20 battery", b));
    m->setPower(revoPower::inputs(b));
    const int64_t fall = (revoPower::middleCentiMah(50) - revoPower::middleCentiMah(20)) * revoPower::countsPerMah / 100;
    assert(m->gauge.dcr == fall && m->gauge.ccr == 0);
    assert(BatteryPower::Parse("level 30 battery", b));
    m->setPower(revoPower::inputs(b));
    assert(m->gauge.ccr * 78 / 100 >= 694 - 1 && m->gauge.ccr * 78 / 100 <= 694 + 1);
    Hdq h{*m, 1000};
    assert(h.read(0x7e) == (m->gauge.dcr & 0xff) && h.read(0x7f) == m->gauge.dcr >> 8);
    assert(h.read(0x7c) == (m->gauge.ccr & 0xff));
    h.write(0x74, 0x1f);
    assert(m->gauge.dcr == 0 && m->gauge.ccr == 0 && h.read(0x7e) == 0);
    h.write(0x72, 0xaa);
    m->hardReset(0);
    assert(m->gauge.ram[0x72] == 0xaa);
    std::vector<uint8_t> saved;
    std::string why;
    assert(m->saveState(saved, why));
    auto other = make();
    assert(other->loadState(saved.data(), saved.size(), why) && other->gauge.ram[0x72] == 0xaa);
}

// UART1 in SIR mode with the transceiver on (PC5) reaches the IR phone through HostInfrared: the phone answers
// discovery at 9600 bits a second as it does a Palm, and with PC5 low it hears nothing.
void testInfraredPhone() {
    auto m = make();
    wr(*m, 0x404, 4);
    HostInfrared ir;
    std::string error;
    assert(ir.StartPhone(m->infraredPort(), error));
    wr(*m, 0x604, 0x70);  // FIFOs on, 8 bits
    wr(*m, 0x608, 47);    // 9600
    wr(*m, 0x60c, 5, 1);  // enabled, SIR
    assert(!m->infraredOn() && !m->infraredPort()->PowerEnabled());
    wr(*m, 0xe08, 0x20, 1);  // PC5: transceiver on
    assert(m->infraredOn() && m->infraredPort()->Mode().baud == 9600);
    frondIr::SirUnwrapper unwrap;
    std::vector<frondIr::Bytes> frames;
    auto pump = [&](uint64_t ns) {
        const uint64_t end = m->nanoseconds() + ns;
        while (m->nanoseconds() < end) {
            assert(m->run(m->runHz() / 1000) == WinStop::budget);
            while (!(rd(*m, 0x610, 1) & 0x10))
                if (unwrap.Feed(uint8_t(rd(*m, 0x600)))) frames.push_back(unwrap.Frame());
        }
    };
    auto send = [&](const frondIr::Bytes& frame) {
        std::vector<uint8_t> wire;
        frondIr::SirWrap(frame, 10, wire);
        for (uint8_t b : wire) {
            while (rd(*m, 0x610, 1) & 0x20) pump(1000000);
            wr(*m, 0x600, b);
        }
        while (rd(*m, 0x610, 1) & 0x08) pump(1000000);
    };
    auto discovery = [&](uint8_t slot) {
        frondIr::Bytes f{0xff, 0x3f, 0x01, 0x52, 0x65, 0x76, 0x6f, 0xff, 0xff, 0xff, 0xff, 0x01, slot, 0x00};
        if (slot == 0xff) f.insert(f.end(), {0x82, 0x04, 0x00, 'R', 'e', 'v', 'o'});
        return f;
    };
    auto answered = [&] {
        for (const auto& f : frames)
            if (f.size() >= 11 && f[1] == 0xbf && f[2] == 0x01 && f[7] == 0x52 && f[10] == 0x6f) return true;
        return false;
    };
    // Transceiver off: the frames go nowhere.
    wr(*m, 0xe08, 0x00, 1);
    for (uint8_t slot = 0; slot < 6; ++slot) {
        send(discovery(slot));
        pump(60000000);
    }
    assert(frames.empty() && m->soc.uarts[0].sent > 0);
    wr(*m, 0xe08, 0x20, 1);
    for (uint8_t slot = 0; slot < 6; ++slot) {
        send(discovery(slot));
        pump(60000000);
    }
    send(discovery(0xff));
    pump(20000000);
    if (!answered()) std::fprintf(stderr, "ir phone: %zu frames, %s\n", frames.size(), ir.PhoneStats().c_str());
    assert(answered() && m->soc.uarts[0].overruns == 0);
    // Connect at 9600, then turn the UART off and on as EPOC does around a speed change: the
    // transceiver stays powered, so the phone keeps the link and answers a poll with RR, not DM.
    frondIr::Bytes phoneAddress;
    for (const auto& f : frames)
        if (f.size() >= 11 && f[1] == 0xbf) phoneAddress.assign(f.begin() + 3, f.begin() + 7);
    frondIr::Bytes snrm{0xff, 0x93, 0x52, 0x65, 0x76, 0x6f};
    snrm.insert(snrm.end(), phoneAddress.begin(), phoneAddress.end());
    snrm.insert(snrm.end(), {0x6a, 0x01, 0x01, 0x02});
    frames.clear();
    send(snrm);
    pump(100000000);
    assert(!frames.empty() && frames.back()[0] == 0x6a && frames.back()[1] == 0x73);
    wr(*m, 0x60c, 4, 1);
    assert(!m->infraredOn() && m->infraredPort()->PowerEnabled());
    ir.Service();
    wr(*m, 0x60c, 5, 1);
    ir.Service();
    frames.clear();
    send({0x6b, 0x11});
    pump(50000000);
    assert(!frames.empty() && frames.back().size() == 2 && frames.back()[0] == 0x6a && frames.back()[1] == 0x11);
    // A reset tells the phone its link went.
    m->softReset();
    assert(!m->infraredOn());
    ir.Stop();
}

// UART1's receive slots run whether a peer is there or not: two machines with IR on for 10 s, one with the
// phone attached, save the same state; one saved without a peer and loaded with the phone attached takes no
// burst of bytes or overruns, and the phone answers discovery after it.
void testInfraredLoad() {
    auto setUp = [](WindermereMachine& m) {
        wr(m, 0x404, 4);
        wr(m, 0x604, 0x70);
        wr(m, 0x608, 47);
        wr(m, 0x60c, 5, 1);
        wr(m, 0xe08, 0x20, 1);
    };
    auto runFor = [](WindermereMachine& m, uint64_t ns) {
        const uint64_t end = m.nanoseconds() + ns;
        while (m.nanoseconds() < end) assert(m.run(m.runHz() / 1000) == WinStop::budget);
    };
    auto bare = make(), attached = make();
    setUp(*bare);
    setUp(*attached);
    HostInfrared ir;
    std::string error, why;
    assert(ir.StartPhone(attached->infraredPort(), error));
    runFor(*bare, 10000000000ull);
    runFor(*attached, 10000000000ull);
    assert(bare->soc.uarts[0].rxNextNs == attached->soc.uarts[0].rxNextNs);
    assert(bare->soc.uarts[0].rxNextNs > bare->nanoseconds() && bare->soc.uarts[0].rxNextNs <= bare->nanoseconds() + bare->soc.uarts[0].byteNs());
    std::vector<uint8_t> a, b;
    assert(bare->saveState(a, why) && attached->saveState(b, why) && a == b);
    ir.Stop();
    auto loaded = make();
    HostInfrared phone;
    assert(phone.StartPhone(loaded->infraredPort(), error));
    assert(loaded->loadState(a.data(), a.size(), why));
    runFor(*loaded, 50000000);
    assert(loaded->soc.uarts[0].received == 0 && loaded->soc.uarts[0].overruns == 0);
    frondIr::SirUnwrapper unwrap;
    bool answered = false;
    frondIr::Bytes f{0xff, 0x3f, 0x01, 0x52, 0x65, 0x76, 0x6f, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00};
    for (uint8_t slot = 0; slot < 6 && !answered; ++slot) {
        f[12] = slot;
        std::vector<uint8_t> wire;
        frondIr::SirWrap(f, 10, wire);
        for (uint8_t c : wire) {
            while (rd(*loaded, 0x610, 1) & 0x20) runFor(*loaded, 1000000);
            wr(*loaded, 0x600, c);
        }
        for (unsigned ms = 0; ms < 60; ++ms) {
            runFor(*loaded, 1000000);
            while (!(rd(*loaded, 0x610, 1) & 0x10))
                if (unwrap.Feed(uint8_t(rd(*loaded, 0x600)))) {
                    const auto& got = unwrap.Frame();
                    answered |= got.size() >= 11 && got[1] == 0xbf;
                }
        }
    }
    assert(answered && loaded->soc.uarts[0].overruns == 0);
    phone.Stop();
}

// The dock serial port (UART2) as the host's peer: the host's lines on FLG, the RS-232 driver on PC3 and RTS on
// PC0 holding input back, bytes each way, and the lines going off when the host lets go.
std::function<void()> modemService = [] {};

struct DockPeer {
    std::string in, out;
    static uint_fast16_t read(void* c) {
        auto* p = static_cast<DockPeer*>(c);
        if (p->in.empty()) return hostUartNone;
        const uint8_t b = uint8_t(p->in[0]);
        p->in.erase(0, 1);
        return b;
    }
    static void write(uint_fast16_t b, void* c) { static_cast<DockPeer*>(c)->out += char(b); }
    static bool active(void* c) { return !static_cast<DockPeer*>(c)->in.empty(); }
};

void testDockSerial() {
    auto m = make();
    auto runFor = [&](uint64_t ns) {
        const uint64_t end = m->nanoseconds() + ns;
        while (m->nanoseconds() < end) assert(m->run(m->runHz() / 1000) == WinStop::budget);
    };
    // No cable: CTS and DCD read as off (bits 0 and 2 set), DSR off (bit 1 clear).
    assert((rd(*m, 0x710) & 7) == 5);
    HostUartPort* port = m->serialPort();
    DockPeer peer;
    assert(port->Attach(DockPeer::read, DockPeer::write, DockPeer::active, nullptr, &peer));
    assert(port->SetInputs(hostUartCts | hostUartDsr | hostUartDcd));
    assert((rd(*m, 0x710) & 7) == 2 && (rd(*m, 0x714) & 4));
    wr(*m, 0x714, 0);
    assert(!(rd(*m, 0x714) & 4));
    assert(!port->ReceiverEnabled() && !port->WantsInput());
    // Port C driven (its DDR reads clear as out), PC3 up for the driver, PC0 and PC1 low for RTS and DTR.
    wr(*m, 0xe18, 0, 1);
    wr(*m, 0xe08, 0x08, 1);
    wr(*m, 0x708, 3);
    wr(*m, 0x704, 0x70);
    wr(*m, 0x70c, 1);
    assert(port->ReceiverEnabled() && port->WantsInput() && port->Mode().baud == 115200);
    peer.in = "hi";
    runFor(1000000);
    assert(peer.in.empty() && rd(*m, 0x700) == 'h' && rd(*m, 0x700) == 'i');
    wr(*m, 0x700, 'x');
    runFor(1000000);
    assert(peer.out == "x");
    // RTS off: the host holds its bytes.
    wr(*m, 0xe08, 0x09, 1);
    peer.in = "z";
    runFor(1000000);
    assert(!port->WantsInput() && peer.in == "z" && m->soc.uarts[1].received == 2);
    // A load with the cable still in: the host is let go but its lines stay, so DCD doesn't drop and come back.
    wr(*m, 0x714, 0);
    std::vector<uint8_t> saved;
    std::string why;
    assert(m->saveState(saved, why));
    assert(m->loadState(saved.data(), saved.size(), why));
    assert((rd(*m, 0x710) & 7) == 2 && !(rd(*m, 0x714) & 4));
    assert(port->Attach(DockPeer::read, DockPeer::write, DockPeer::active, nullptr, &peer));
    port->Detach();
    assert((rd(*m, 0x710) & 7) == 5);
}

void testEigerSerialAndInfrared(bool osaris) {
    auto m = make({0xeafffffe}, osaris ? osarisBoard::options() : psion5Board::options());
    auto read = [&](uint32_t offset) {
        uint32_t value = 0;
        assert(memAccess(cpuGetMem(m->cpu()), Eiger::base + offset, 4, false, &value));
        return value;
    };
    auto write = [&](uint32_t offset, uint32_t value, unsigned size = 4) {
        assert(memAccess(cpuGetMem(m->cpu()), Eiger::base + offset, size, true, &value));
    };
    auto transfer = [&](uint8_t byte) {
        write(0x480, byte);
        assert(m->run(m->runHz() / 100) == WinStop::budget);
    };
    const unsigned serialData = osaris ? 0x03 : 0x02;
    const uint8_t rtsOff = osaris ? 0x10 : 0x01;
    DockPeer cable, ir;
    auto* serial = m->serialPort();
    auto* infrared = m->infraredPort();
    const SerialHostHooks hooks{&ir, DockPeer::read, DockPeer::write, DockPeer::active};
    assert(serial->Attach(DockPeer::read, DockPeer::write, DockPeer::active, nullptr, &cable));
    assert(infrared->SetHooks(&hooks));

    assert((read(0x140) >> 8 & 7) == 5);
    serial->SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
    assert((read(0x140) >> 8 & 7) == 2);
    assert(read(Eiger::intStatus) & (1u << 14));
    write(0x780, 0);
    assert(!(read(Eiger::intStatus) & (1u << 14)));

    write(serialData, 0x08, 1);
    write(0x4c0, 0x70001);
    write(0x100, 0x100);
    assert(serial->Mode().baud == 115200 && serial->WantsInput() && !infrared->ReceiveEnabled());
    uint64_t now;
    bool dtr;
    assert(serial->ModemSide(now, dtr) && dtr);
    cable.in = "c";
    ir.in = "i";
    transfer('C');
    assert(cable.out == "C" && ir.out.empty());
    assert(read(0x480) == 'c' && cable.in.empty() && ir.in == "i");

    uint32_t drops, rises;
    assert(serial->DtrEdges(drops, rises) && drops == 0 && rises == 1);
    write(0x100, 0x8100);
    assert(serial->DtrEdges(drops, rises) && drops == 1 && rises == 1);
    if (osaris) {
        write(0x03, 0, 1);
        write(0xc0, 1, 1);
        write(0x80, 1, 1);
    } else {
        write(0x02, 0x20, 1);
    }
    write(0x4c0, 0x70017);
    assert(infrared->Mode().baud == 9600 && infrared->ReceiveEnabled() && !serial->ReceiverEnabled());
    assert(serial->ModemSide(now, dtr) && !dtr);
    cable.in = "b";
    transfer('I');
    assert(ir.out == "I" && cable.out == "C");
    assert(read(0x480) == 'i' && ir.in.empty() && cable.in == "b");

    infrared->SetHooks(nullptr);
    write(0x100, 0x100);
    if (osaris) write(0x80, 0, 1);
    write(serialData, 0x08 | rtsOff, 1);
    assert(!serial->WantsInput());
    transfer('R');
    assert(cable.in == "b");
    write(serialData, 0x08, 1);
    transfer('B');
    assert(read(0x480) == 'b' && cable.out == "CRB");
    serial->Detach();
    assert((read(0x140) >> 8 & 7) == 5);
}

// The Hayes modem on the dock: AT commands answered, DSR and CTS from the modem, DCD while a call is up, DTR
// dropped hangs up.
void testDockModem() {
    auto m = make();
    auto runFor = [&](uint64_t ns) {
        const uint64_t end = m->nanoseconds() + ns;
        while (m->nanoseconds() < end) {
            assert(m->run(m->runHz() / 1000) == WinStop::budget);
            modemService();
        }
    };
    SerialModem modem;
    modemService = [&] { modem.Service(); };
    std::string error;
    assert(modem.Start(m->serialPort(), error));
    modem.Service();
    // CTS and DSR asserted, DCD off.
    assert((rd(*m, 0x710) & 7) == 6);
    // Port C driven, the RS-232 driver on, RTS and DTR asserted; 115200 with the FIFOs.
    wr(*m, 0xe18, 0, 1);
    wr(*m, 0xe08, 0x08, 1);
    wr(*m, 0x708, 3);
    wr(*m, 0x704, 0x70);
    wr(*m, 0x70c, 1);
    std::string got;
    auto send = [&](const std::string& text) {
        for (char c : text) {
            while (rd(*m, 0x710) & 0x20) runFor(100000);
            wr(*m, 0x700, uint8_t(c));
        }
    };
    auto receive = [&](uint64_t ns, const char* until = nullptr) {
        const uint64_t end = m->nanoseconds() + ns;
        while (m->nanoseconds() < end && !(until && got.find(until) != std::string::npos)) {
            runFor(200000);
            while (!(rd(*m, 0x710) & 0x10)) got += char(rd(*m, 0x700) & 0xff);
        }
    };
    send("AT\r");
    receive(20000000);
    assert(got.find("OK\r\n") != std::string::npos);
    got.clear();
    send("ATDT5551234\r");
    // Dial tone, the digits, then ringing and training: about 10 s.
    receive(20000000000ull, "CONNECT");
    assert(got.find("CONNECT") != std::string::npos && modem.Describe().rfind("modem online", 0) == 0);
    assert((rd(*m, 0x710) & 7) == 2);
    // DTR off (PC1 high): the modem hangs up.
    got.clear();
    wr(*m, 0xe08, 0x0a, 1);
    receive(20000000);
    assert(got.find("NO CARRIER") != std::string::npos && modem.Describe() == "modem idle");
    assert((rd(*m, 0x710) & 7) == 6);
    // A load drops the modem off the port; it attaches again with the lines as they were.
    std::vector<uint8_t> saved;
    assert(m->saveState(saved, error) && m->loadState(saved.data(), saved.size(), error));
    modem.Service();
    assert((rd(*m, 0x710) & 7) == 6 && modem.Describe() == "modem idle");
    modem.Stop();
    assert((rd(*m, 0x710) & 7) == 5);
    modemService = [] {};
}

// Frond Printer on the dock port: CTS, DSR and DCD up; a job ends when DTR drops or after 5 s with nothing,
// and a load throws away a job still coming in.
void testDockPrinter() {
    auto m = make();
    SerialPrinter printer;
    auto runFor = [&](uint64_t ns) {
        const uint64_t end = m->nanoseconds() + ns;
        while (m->nanoseconds() < end) {
            assert(m->run(m->runHz() / 1000) == WinStop::budget);
            printer.Service();
        }
    };
    std::string error;
    assert(printer.Start(m->serialPort(), error));
    assert((rd(*m, 0x710) & 7) == 2 && printer.Describe() == "printer idle");
    wr(*m, 0xe18, 0, 1);
    wr(*m, 0xe08, 0x08, 1);
    wr(*m, 0x708, 3);
    wr(*m, 0x704, 0x70);
    wr(*m, 0x70c, 1);
    auto send = [&](const std::string& text) {
        for (char c : text) {
            while (rd(*m, 0x710) & 0x20) runFor(100000);
            wr(*m, 0x700, uint8_t(c));
        }
        runFor(5000000);
    };
    send("Hello\r\n\f");
    assert(printer.Receiving() && printer.ReceivingBytes() == 8);
    // DTR drops: the job ends once the line has been quiet a few byte times (20 ms at least).
    wr(*m, 0xe08, 0x0a, 1);
    runFor(2000000);
    assert(printer.Receiving());
    runFor(30000000);
    assert(!printer.Receiving() && printer.HeldJobs() == 1 && printer.HeldBytes() == 8);
    // A second job ends after 5 s with nothing.
    wr(*m, 0xe08, 0x08, 1);
    send("two");
    runFor(4000000000ull);
    assert(printer.Receiving());
    runFor(1500000000ull);
    assert(printer.HeldJobs() == 2 && printer.HeldBytes() == 11);
    struct Out {
        static RawPrintJob::Publication Take(void* to, const uint8_t* d, size_t n) {
            static_cast<std::string*>(to)->assign(reinterpret_cast<const char*>(d), n);
            return RawPrintJob::Publication::published;
        }
    };
    std::string out;
    // A save that writes nothing keeps the held output.
    struct Refuse {
        static RawPrintJob::Publication Take(void*, const uint8_t*, size_t) { return RawPrintJob::Publication::rejected; }
    };
    assert(printer.Save(Refuse::Take, nullptr) == RawPrintJob::State::rejected && printer.HeldJobs() == 2 &&
           printer.HeldBytes() == 11);
    assert(printer.Save(Out::Take, &out) == RawPrintJob::State::published && out == "Hello\r\n\ftwo");
    assert(printer.HeldBytes() == 0);
    // DTR low all through a job spread over many slices: one job.
    wr(*m, 0xe08, 0x0a, 1);
    runFor(1000000);
    send("low dtr");
    runFor(100000000);
    assert(printer.Receiving() && printer.ReceivingBytes() == 7);
    runFor(5500000000ull);
    assert(printer.HeldJobs() == 1 && printer.HeldBytes() == 7);
    printer.Clear();
    // A DTR blip between two slices' looks still splits the jobs; bytes still in the FIFO at a drop join
    // the job it ends.
    wr(*m, 0xe08, 0x08, 1);
    send("AB");
    wr(*m, 0xe08, 0x0a, 1);
    wr(*m, 0xe08, 0x08, 1);
    send("CD");
    wr(*m, 0x700, uint8_t('E'));
    wr(*m, 0xe08, 0x0a, 1);
    runFor(30000000);
    assert(!printer.Receiving() && printer.HeldJobs() == 2);
    assert(printer.Save(Out::Take, &out) == RawPrintJob::State::published && out == "ABCDE");
    // A load throws away the job coming in.
    send("three");
    std::vector<uint8_t> saved;
    assert(m->saveState(saved, error) && m->loadState(saved.data(), saved.size(), error));
    assert(!printer.Receiving() && printer.Dropped() == 1);
    printer.Service();
    assert((rd(*m, 0x710) & 7) == 2);
    printer.Stop();
    assert((rd(*m, 0x710) & 7) == 5);
}

// SerialPrinter on a bare port: a job past the limit is thrown away whole and the rest refused until the line
// goes idle, then the next job comes in as usual.
void testSerialPrinterLimit() {
    struct Port final : HostUartPort {
        Write write{};
        void* context{};
        uint64_t now = 0;
        bool Attach(Read, Write w, Active, Detached, void* c) override {
            write = w;
            context = c;
            return true;
        }
        void Detach() override { write = nullptr; }
        bool SetInputs(uint8_t) override { return true; }
        bool WantsInput() const override { return false; }
        bool ReceiverEnabled() const override { return true; }
        uint32_t DisableCount() const override { return 0; }
        void Kick() override {}
        HostUartMode Mode() const override { return {115200, 0, true, true}; }
        bool ModemSide(uint64_t& t, bool& dtr) const override {
            t = now;
            dtr = true;
            return true;
        }
    } port;
    SerialPrinter printer;
    std::string error;
    assert(printer.Start(&port, error));
    for (size_t i = 0; i <= SerialPrinter::limit + 100; i++) port.write('x', port.context);
    assert(!printer.Receiving() && printer.Refusing() && printer.Overflows() == 1 && printer.Dropped() == 1);
    assert(printer.Describe() == "printer refusing a job over 16 MB, 1 too big");
    port.now += SerialPrinter::idleNs;
    printer.Service();
    assert(!printer.Refusing() && printer.HeldJobs() == 0);
    port.write('y', port.context);
    port.now += SerialPrinter::idleNs;
    printer.Service();
    assert(printer.HeldJobs() == 1 && printer.HeldBytes() == 1);
}

// The 5mx Pro bootloader's CompactFlash sector copy (copyPass) on a hand-made loader: the same six-instruction loop
// at 0x8280, set-up code of its own before it and a word at 0x826c, never run, that gives the range the CRC the
// skip looks for. A run with the skip and one without leave the same registers, clocks and DRAM, in both engines,
// in one long run and in short slices.
void testCopySkip() {
    const auto options = psion5mxBoard::options(0, psion5mxBoard::Model::series5mxPro);
    std::vector<uint8_t> rom(options.romChipBytes);
    auto put = [&](uint32_t at, std::vector<uint32_t> words) {
        for (uint32_t w : words) {
            for (unsigned b = 0; b < 4; ++b) rom[at + b] = uint8_t(w >> (8 * b));
            at += 4;
        }
    };
    put(0, {0xea00209a});  // B 0x8270
    put(0x826c, {0xe1dd7bc2,  // the CRC word
                 0xe3a02103,  // MOV r2, #0xc0000000
                 0xe3a0e444,  // MOV lr, #0x44000000 (window 1's data port)
                 0xe3a03080,  // MOV r3, #128
                 0xe1a00000,  // NOP
                 0xe1de00b0,  // 0x8280 LDRH r0, [lr]
                 0xe0c200b2,  // STRH r0, [r2], #2
                 0xe1de00b0,  // LDRH r0, [lr]
                 0xe0c200b2,  // STRH r0, [r2], #2
                 0xe2533001,  // SUBS r3, r3, #1
                 0x8afffff9,  // BHI 0x8280
                 0xeafffffe});
    std::array<uint8_t, 512> sector;
    for (unsigned i = 0; i < sector.size(); ++i) sector[i] = uint8_t(i * 7 + 3);
    auto& store = sdCardStore(1);
    store.initialize(16384, "0123456789abcdef0123456789abcdef");
    assert(store.write(8, sector.data()));

    struct Result {
        std::array<uint32_t, 16> regs;
        uint32_t cpsr;
        uint64_t cycles, skips;
        std::array<uint8_t, 512> dram;
    };
    auto runOnce = [&](bool fast, bool skip, uint64_t slice) {
        std::string error;
        auto m = WindermereMachine::create(options, rom, false, error);
        assert(m);
        m->pollSkip = skip;
        assert(m->setFastEngine(fast));
        auto* memory = cpuGetMem(m->cpu());
        auto write = [&](uint32_t address, uint32_t value) { assert(memAccess(memory, address, 1, true, &value)); };
        constexpr uint32_t io = PsionEtna::cardBase + 3 * PsionEtna::windowSize;
        assert(m->insertCompactFlash(false));
        write(psion5mxBoard::etnaBase + 0xb, 1);
        write(PsionEtna::cardBase + CfConfig::base, 0x41);
        // READ SECTORS, one sector at LBA 8.
        write(io + 2, 1);
        write(io + 3, 8);
        write(io + 4, 0);
        write(io + 5, 0);
        write(io + 6, 0xe0);
        write(io + 7, 0x20);
        for (uint64_t done = 0; done < 40000; done += slice) assert(m->run(slice) == WinStop::budget);
        Result r{};
        std::memcpy(r.regs.data(), cpuGetRegisters(m->cpu()), sizeof r.regs);
        r.cpsr = cpuGetRegExternal(m->cpu(), ARM_REG_NUM_CPSR);
        r.cycles = m->cycles();
        r.skips = m->copySkips();
        assert(m->readDram(WindermereMachine::dramBase, r.dram.data(), r.dram.size()));
        m->ejectCompactFlash();
        return r;
    };
    for (bool fast : {false, true}) {
        for (uint64_t slice : {40000u, 997u}) {
            const Result with = runOnce(fast, true, slice), without = runOnce(fast, false, slice);
            assert(with.skips > 0 && without.skips == 0);
            assert(with.regs == without.regs && with.cpsr == without.cpsr && with.cycles == without.cycles);
            assert(with.dram == sector && without.dram == sector);
            assert(with.regs[3] == 0 && with.regs[2] == WindermereMachine::dramBase + 512);
        }
    }
    store.reset();
}

// The Revo's TC2 wait (pollLoops' 0x5000c998, its instructions as in the ROM) with TC1's IRQ coming during it.
// After 20 calls the handler masks TC1 in INTMR and leaves its raw bit set, as a handler that defers its work
// does, so the pass it runs in, cached by then, leaves the loop's registers, INTSR's raw bits included, and the
// cache as they were: the skip must still
// leave the same machine as the passes run one at a time. The ROM maps itself (sections: 0 and 0x50000000 to
// the ROM, 0x58000000 to the registers, 0xc0000000 to DRAM), starts TC1 (IRQ, 512 kHz, a few loads so the
// interrupt comes at different points of a pass) and TC2 (raw bit only, 2 kHz) and jumps to the loop; after
// it r6 counts.
void testPollSkipInterrupt() {
    const auto options = revoBoard::revo(0);
    std::vector<uint8_t> rom(0x10000);
    auto put = [&](uint32_t at, std::vector<uint32_t> words) {
        for (uint32_t w : words) {
            for (unsigned b = 0; b < 4; ++b) rom[at + b] = uint8_t(w >> (8 * b));
            at += 4;
        }
    };
    put(0, {0xea00000e});     // B 0x40
    put(0x18, {0xea000038});  // B 0x100
    put(0x40, {0xe3a00103,    // MOV r0, #0xc0000000
               0xee020f10,    // MCR p15, 0, r0, c2, c0, 0 (TTB)
               0xe3a00003,    // MOV r0, #3
               0xee030f10,    // MCR p15, 0, r0, c3, c0, 0 (domain 0 manager)
               0xe3a0000d,    // MOV r0, #0xd (MMU, cache, write buffer)
               0xee010f10,    // MCR p15, 0, r0, c1, c0, 0
               0xe1a00000,    // NOP
               0xe321f0d2,    // MSR CPSR_c, #0xd2 (IRQ mode)
               0xe3a0d103,    // MOV sp, #0xc0000000
               0xe28dd902,    // ADD sp, sp, #0x8000
               0xe321f053,    // MSR CPSR_c, #0x53 (SVC, IRQ on)
               0xe3a03458,    // MOV r3, #0x58000000
               0xe3a00000,    // MOV r0, #load (put below)
               0xe5830c00,    // STR r0, [r3, #0xc00] (TC1 load)
               0xe3a000c8,    // MOV r0, #0xc8
               0xe5830c08,    // STR r0, [r3, #0xc08] (TC1 on, periodic, 512 kHz)
               0xe3a00028,    // MOV r0, #40
               0xe5830c20,    // STR r0, [r3, #0xc20] (TC2 load)
               0xe3a000c0,    // MOV r0, #0xc0
               0xe5830c28,    // STR r0, [r3, #0xc28] (TC2 on, periodic, 2 kHz)
               0xe5830c2c,    // STR r0, [r3, #0xc2c] (TC2 EOI)
               0xe5830c0c,    // STR r0, [r3, #0xc0c] (TC1 EOI)
               0xe3a00c01,    // MOV r0, #0x100
               0xe5830508,    // STR r0, [r3, #0x508] (INTMR: TC1 on)
               0xe3a00205,    // MOV r0, #0x50000000
               0xe2800cc9,    // ADD r0, r0, #0xc900
               0xe2800098,    // ADD r0, r0, #0x98
               0xe1a0f000});  // MOV pc, r0
    // The IRQ handler: counts its calls at 0xc0009000; the first 20 clear TC1, the rest mask it.
    put(0x100, {0xe92d000b,   // STMFD sp!, {r0, r1, r3}
                0xe3a03458,   // MOV r3, #0x58000000
                0xe3a01103,   // MOV r1, #0xc0000000
                0xe2811a09,   // ADD r1, r1, #0x9000
                0xe5910000,   // LDR r0, [r1]
                0xe2800001,   // ADD r0, r0, #1
                0xe5810000,   // STR r0, [r1]
                0xe3500014,   // CMP r0, #20
                0xe3a00c01,   // MOV r0, #0x100
                0x95830c0c,   // STRLS r0, [r3, #0xc0c] (TC1 EOI)
                0x8583050c,   // STRHI r0, [r3, #0x50c] (INTMR: TC1 off)
                0xe8bd000b,   // LDMFD sp!, {r0, r1, r3}
                0xe25ef004}); // SUBS pc, lr, #4
    put(0xc998, {0xe3a00f80,  // MOV r0, #0x200
                 0xeb0005da,  // BL 0x5000e10c
                 0xe3500000,  // CMP r0, #0
                 0x0afffffb,  // BEQ 0x5000c998
                 0xe2866001,  // ADD r6, r6, #1
                 0xeafffffd}); // B 0x5000c9a8
    put(0xe10c, {0xe3a03458,  // MOV r3, #0x58000000
                 0xe5931504,  // LDR r1, [r3, #0x504] (INTSR raw)
                 0xe0000001,  // AND r0, r0, r1
                 0xe1a0f00e}); // MOV pc, lr

    struct Result {
        std::array<uint32_t, 16> regs;
        uint32_t cpsr;
        uint64_t cycles, skips;
    };
    auto runOnce = [&](bool fast, bool skip, uint64_t slice) {
        std::string error;
        auto m = WindermereMachine::create(options, rom, false, error);
        assert(m);
        m->pollSkip = skip;
        assert(m->setFastEngine(fast));
        auto* memory = cpuGetMem(m->cpu());
        auto section = [&](uint32_t va, uint32_t pa, uint32_t flags) {
            uint32_t value = pa | flags;
            assert(memAccess(memory, WindermereMachine::dramBase + (va >> 20) * 4, 4, true, &value));
        };
        section(0, 0, 0xc1e);
        section(0x50000000, 0, 0xc1e);
        section(0x58000000, Windermere::base, 0xc12);
        section(WindermereMachine::dramBase, WindermereMachine::dramBase, 0xc1e);
        for (uint64_t done = 0; done < 600000; done += slice) assert(m->run(slice) == WinStop::budget);
        Result r{};
        std::memcpy(r.regs.data(), cpuGetRegisters(m->cpu()), sizeof r.regs);
        r.cpsr = cpuGetRegExternal(m->cpu(), ARM_REG_NUM_CPSR);
        r.cycles = m->cycles();
        r.skips = m->pollSkips();
        return r;
    };
    unsigned differ = 0;
    for (uint32_t load = 100; load < 110; ++load) {
        put(0x70, {0xe3a00000 | load});
        for (bool fast : {false, true}) {
            for (uint64_t slice : {600000u, 997u}) {
                const Result with = runOnce(fast, true, slice), without = runOnce(fast, false, slice);
                if (with.regs != without.regs || with.cycles != without.cycles) {
                    std::fprintf(stderr, "poll skip, TC1 load %u, %s, slice %llu: r6 %u against %u\n", load,
                                 fast ? "fast" : "exact", (unsigned long long)slice, with.regs[6], without.regs[6]);
                    ++differ;
                }
                assert(with.skips > 0 && without.skips == 0);
                assert(with.regs[6] > 0);
            }
        }
    }
    assert(!differ);
}

// The Eiger TC2 wait pushes the same two words each pass. Exercise an unbuffered stack in the first
// bank, a buffered one in the second, a host deadline inside the wait and a change to a checked instruction.
void testEigerPollSkip(bool osaris) {
    const auto options = osaris ? osarisBoard::options() : psion5Board::options(0, 0);
    const uint32_t wait = osaris ? 0xbe40 : 0x1b420;
    const uint32_t check = osaris ? 0x3e64 : 0x186fc;
    const uint32_t read = osaris ? 0x4140 : 0x18848;
    const auto bl = [](uint32_t at, uint32_t target) {
        return 0xeb000000u | (((target - at - 8) >> 2) & 0xffffff);
    };
    std::vector<uint8_t> rom(0x20000);
    auto put = [&](uint32_t at, std::initializer_list<uint32_t> words) {
        for (uint32_t word : words) {
            for (unsigned b = 0; b < 4; ++b) rom[at + b] = uint8_t(word >> (8 * b));
            at += 4;
        }
    };
    put(0, {0xe3a00103, 0xee020f10,  // TTB = 0xc0000000
            0xe3a00003, 0xee030f10,  // Domain 0 manager
            0xe3a0000d, 0xee010f10,  // MMU, cache and write buffer on
            0xe3a0d103, 0xe28dd902,  // SP = 0xc0008000
            0xe59ff000, 0xe1a00000, 0x50000000 + wait});
    put(wait, {0xe3a00f80, bl(wait + 4, check), 0xe3500000, 0x0afffffb,  // Wait for TC2 in INTSR
               0xe2866001, 0xe5830800, 0xeafffffe});                    // Count completion, then HALT
    put(check, {0xe92d4010, 0xe1a04000, 0xe3a00f90, bl(check + 12, read),  // Save r4/lr and read INTSR
                0xe0000004, 0xe8bd8010});                                 // Mask the bit and return
    put(read, {0xe3a03458, 0xe7900003, 0xe1a0f00e});                      // Read the offset at 0x58000000

    struct Result {
        std::array<uint32_t, 16> regs;
        std::array<uint32_t, 2> stack;
        uint32_t cpsr;
        uint64_t cycles, idle, hostAt, skips;
    };
    auto runOnce = [&](bool fast, bool skip, bool buffered, uint64_t slice) {
        std::string error;
        auto m = WindermereMachine::create(options, rom, fast, error);
        assert(m && m->fastEngine() == fast);
        m->pollSkip = skip;
        auto* memory = cpuGetMem(m->cpu());
        auto write = [&](uint32_t at, uint32_t value) { assert(memAccess(memory, at, 4, true, &value)); };
        auto section = [&](uint32_t va, uint32_t pa, uint32_t flags) {
            write(WindermereMachine::dramBase + (va >> 20) * 4, pa | flags);
        };
        section(0, 0, 0xc1a);
        section(0x50000000, 0, 0xc1a);
        section(0x58000000, Eiger::base, 0xc12);
        const auto stackBank = WindermereMachine::dramBase + (buffered ? WindermereMachine::bankSize : 0);
        section(WindermereMachine::dramBase, stackBank, buffered ? 0xc1e : 0xc1a);
        write(Eiger::base + 0x100, 0xc0); // TC2 periodic at 512 kHz
        write(Eiger::base + 0x340, 6143); // Underflow at 12 ms
        write(Eiger::base + 0x700, 0);
        Result r{};
        m->hostNextNs = 1'234'000;
        m->hostService = [&] {
            assert(cpuGetRegisters(m->cpu())[6] == 0);
            r.hostAt = m->nanoseconds();
        };
        constexpr uint64_t end = 300000;
        while (m->cycles() < end) assert(m->run(std::min(slice, end - m->cycles())) == WinStop::budget);
        std::memcpy(r.regs.data(), cpuGetRegisters(m->cpu()), sizeof r.regs);
        assert(m->readDram(stackBank + 0x7ff8, r.stack.data(), sizeof r.stack));
        r.cpsr = cpuGetRegExternal(m->cpu(), ARM_REG_NUM_CPSR);
        r.cycles = m->cycles();
        r.idle = m->idleCycles();
        r.skips = m->pollSkips();
        assert(r.regs[6] == 1 && r.stack[1] == 0x50000008 + wait && r.idle && r.hostAt >= 1'234'000);
        return r;
    };

    for (bool buffered : {false, true}) {
        for (uint64_t slice : {300000, 997}) {
            const Result with = runOnce(true, true, buffered, slice);
            const Result without = runOnce(true, false, buffered, slice);
            assert(with.skips > 0 && without.skips == 0);
            assert(with.regs == without.regs && with.stack == without.stack && with.cpsr == without.cpsr);
            assert(with.cycles == without.cycles && with.idle == without.idle && with.hostAt == without.hostAt);
        }
    }
    assert(runOnce(false, true, true, 997).skips == 0);
    put(wait, {0xe3b00f80}); // MOVS r0, #0x200, with flags overwritten by the CMP
    assert(runOnce(true, true, true, 997).skips == 0);
}

static void testSeries5State() {
    const auto options = psion5Board::options(1, 2);
    std::vector<uint8_t> rom(options.romChipBytes + options.cs1Bytes());
    const uint8_t loop[] = {0xfe, 0xff, 0xff, 0xea}; // B .
    std::memcpy(rom.data(), loop, sizeof loop);
    std::string why;
    auto exact = WindermereMachine::create(options, rom, false, why);
    auto fast = WindermereMachine::create(options, rom, true, why);
    assert(exact && fast && fast->fastEngine());
    auto access = [](WindermereMachine& m, uint32_t address, uint32_t v, bool write) {
        assert(memAccess(cpuGetMem(m.cpu()), address, 4, write, &v));
        return v;
    };
    constexpr uint32_t markerAddress = WindermereMachine::dramBase + 0x100, marker = 0x12345678;
    access(*exact, markerAddress, marker, true);
    access(*exact, Eiger::base + 0x100, 0x1000, true);
    access(*exact, Eiger::base + 0x540, 0x76543210, true);
    access(*exact, Eiger::base + 0x500, 0x60c1, true);
    exact->setPen(true, 100, 50);
    assert(exact->run(1024) == WinStop::budget);
    std::vector<uint8_t> saved;
    assert(exact->saveState(saved, why));
    assert(fast->loadState(saved.data(), saved.size(), why));
    assert(fast->lcdOn() && fast->penDown() && fast->nanoseconds() == exact->nanoseconds());
    assert(access(*fast, markerAddress, 0, false) == marker);
    assert(access(*fast, Eiger::base + 0x540, 0, false) == 0x76543210);
    assert(access(*fast, Eiger::base + 0x500, 0, false) == 2048);
    assert(fast->run(1024) == WinStop::budget);

    std::vector<uint8_t> continued, after;
    assert(fast->saveState(continued, why));
    assert(!fast->loadState(saved.data(), saved.size() - 1, why));
    assert(fast->saveState(after, why) && after == continued);
    rom.back() ^= 1;
    auto other = WindermereMachine::create(options, rom, false, why);
    assert(other && !other->loadState(saved.data(), saved.size(), why));
    assert(exact->loadState(continued.data(), continued.size(), why));
    assert(exact->nanoseconds() == fast->nanoseconds());

    exact->softReset();
    assert(access(*exact, markerAddress, 0, false) == marker && !exact->lcdOn());
    exact->hardReset(42);
    assert(access(*exact, markerAddress, 0, false) == 0 && exact->soc.rtc.seconds == 42);
    assert(exact->run(1024) == WinStop::budget);
}

static void testSeries5PowerAndSound() {
    const auto board = psion5Board::options();
    std::vector<uint8_t> rom(board.romChipBytes + board.cs1Bytes());
    const uint8_t loop[] = {0xfe, 0xff, 0xff, 0xea};  // B .
    std::memcpy(rom.data(), loop, sizeof loop);
    std::string why;
    auto machine = WindermereMachine::create(board, rom, false, why);
    assert(machine);
    auto access = [&](uint32_t offset, uint32_t v, bool write, unsigned size = 4) {
        assert(memAccess(cpuGetMem(machine->cpu()), Eiger::base + offset, size, write, &v));
        return v;
    };
    auto read = [&](uint32_t offset, unsigned size = 4) { return access(offset, 0, false, size); };
    auto write = [&](uint32_t offset, uint32_t v, unsigned size = 4) { access(offset, v, true, size); };
    auto adc = [&](uint8_t command) {
        write(0x500, 0x7000 | command);
        return read(0x500);
    };
    auto run = [&](uint64_t clocks) { assert(machine->run(clocks) == WinStop::budget); };
    auto sleep = [&] {
        write(0x840, 0);
        run(1);
        assert(machine->inStandby());
    };
    auto setBattery = [&](unsigned level, bool dc) {
        machine->setPower(psion5Board::powerInputs({BatteryPower::Mode::level, level, dc}));
    };

    setBattery(25, false);
    assert(adc(0x91) == 2250 && adc(0xd1) == 3100 && adc(0xa1) == 1000);
    assert(adc(0xb1) == 0 && !(read(0x140) & 2));
    setBattery(0, true);
    assert(adc(0x91) == 2000 && adc(0xd1) == 3100 && adc(0xb1) == 3000 && (read(0x140) & 2));
    assert(!(read(0x240) & (1u << winIrq::batteryLow)));
    setBattery(0, false);
    assert(read(0x240) & (1u << winIrq::batteryLow));
    write(0x600, 0);
    sleep();
    machine->setKey(2, 6, true);
    assert(machine->inStandby());
    machine->setKey(2, 6, false);

    setBattery(100, false);
    for (const auto* name : {"esc", "record", "play", "stop"}) {
        const auto* key = psion5Board::findKey(name);
        if (!machine->inStandby()) sleep();
        machine->setKey(key->column, key->row, true);
        assert(!machine->inStandby() && (read(0x140) & 12) == 12);
        machine->setKey(key->column, key->row, false);
        assert((read(0x140) & 12) == 8);
    }
    write(0x100, 1u << 18);
    sleep();
    machine->setKey(2, 6, true);
    assert(machine->inStandby() && (read(0x140) & 12) == 4);
    machine->setKey(2, 6, false);

    write(0x380, 0);
    write(0x3c0, 1);
    write(0x280, 1u << winIrq::rtcMatch);
    run(machine->runHz() / 2);
    assert(machine->inStandby());
    run(machine->runHz());
    assert(!machine->inStandby() && (read(0x240) & (1u << winIrq::rtcMatch)));
    write(0x740, 0);
    write(0x100, 0);
    write(0x03, 0x80, 1);
    write(0x43, 0x80, 1);
    sleep();
    machine->setPen(true, 300, 100);
    assert(machine->inStandby());
    machine->setPen(false);
    write(0x43, 0, 1);
    machine->setPen(true, 300, 100);
    assert(!machine->inStandby() && (read(0x140) & 8));
    machine->setPen(false);

    machine->setCaseOpen(false);
    assert(read(1, 1) & 0x40);
    machine->setCaseOpen(true);
    assert(!(read(1, 1) & 0x40));
    write(0x100, 1u << 12);
    write(2, 0x10, 1);
    assert(machine->backlightOn());
    write(0x42, 0x10, 1);
    assert(!machine->backlightOn());

    unsigned captured = 0;
    machine->microphoneSample = [&] { ++captured; return 0x19; };
    write(0x100, 0x4000);
    run(machine->runHz() / 1000);
    assert(!captured && read(0x440, 1) == WinCodec::silence);
    write(0x100, 0);
    write(3, 1, 1);
    assert(machine->codecPowered() && !machine->codecGain());
    write(0x100, 0x4000);
    run(machine->runHz() / 1000);
    assert(captured == 8 && (read(0x240) & (1u << winIrq::codec)));
    assert(read(0x440, 1) == 0x19);
    write(3, 3, 1);
    assert(machine->codecGain() == 65536);
    write(0x100, 0x6000);
    for (unsigned i = 0; i < 16; ++i) write(0x440, i, 1);
    assert(read(0x140) & (1u << 25));
    machine->setCaseOpen(false);

    std::vector<uint8_t> saved;
    assert(machine->saveState(saved, why));
    auto restored = WindermereMachine::create(board, rom, true, why);
    assert(restored && restored->loadState(saved.data(), saved.size(), why));
    assert(!restored->caseOpen() && restored->soc.codec.count == 16 && restored->soc.codec.read() == 0x19);
    std::vector<uint8_t> played;
    restored->soc.codecSent = [&](uint8_t byte, uint64_t) { played.push_back(byte); };
    assert(restored->run(16 * restored->runHz() / 8000) == WinStop::budget);
    assert(played.size() == 16);
    for (unsigned i = 0; i < played.size(); ++i) assert(played[i] == i);

    RevoSpeaker speaker;
    unsigned loud = 0;
    speaker.out = [&](uint32_t frame) { if (frame) ++loud; };
    speaker.attach(machine->soc, {}, [&] { return !machine->inStandby(); });
    write(0x300, 255);
    write(0x100, 0x430);
    run(machine->runHz() / 100);
    speaker.advanceTo(machine->nanoseconds());
    assert(loud > 200);
    sleep();
    run(machine->runHz() / 10);
    speaker.advanceTo(machine->nanoseconds());
    loud = 0;
    run(machine->runHz() / 10);
    speaker.advanceTo(machine->nanoseconds());
    assert(loud == 0);
    machine->setKey(2, 6, true);
    run(machine->runHz() / 100);
    speaker.advanceTo(machine->nanoseconds());
    assert(loud > 200);

    WinCodec legacyCodec;
    legacyCodec.setConfig(1);
    WinIntc interrupts;
    auto discard = [](uint8_t, uint64_t) {};
    for (unsigned i = 0; i < 8; ++i) legacyCodec.write(i);
    legacyCodec.advance(6 * WinCodec::ticksPerSample, interrupts, discard);
    for (unsigned i = 8; i < 14; ++i) legacyCodec.write(i);
    legacyCodec.expandTransmitFifo();
    played.clear();
    legacyCodec.advance(8 * WinCodec::ticksPerSample, interrupts,
                        [&](uint8_t byte, uint64_t) { played.push_back(byte); });
    assert(played.size() == 8);
    for (unsigned i = 0; i < played.size(); ++i) assert(played[i] == i + 6);
}

static void testOsarisBoard() {
    const auto options = osarisBoard::options();
    // Read SYSFLG, INTSR and PB, then drive PE2 and turn on the LCD.
    auto machine = make({0xe3a00102, 0xe5901140, 0xe5902240, 0xe5d03001, 0xe3a04004,
                         0xe5c040c0, 0xe5c04080, 0xe3a04a01, 0xe5804100, 0xeafffffe}, options);
    assert(options.romChipBytes == 8u << 20 && !options.cs1Bytes() && machine->dramBytes() == 8u << 20);
    assert((options.cpuid & 0xff00fff0u) == 0x41007100u);
    revoPower::Inputs battery;
    battery.battery = 3000;
    battery.reference = 1000;
    battery.mains = true;
    machine->setPower(battery);
    machine->setKey(8, 0, true);
    machine->setKey(8, 2, true);
    machine->setCaseOpen(false);
    machine->setPen(true, -30, 20);
    assert(machine->run(1000) == WinStop::budget);
    const auto* regs = cpuGetRegisters(machine->cpu());
    assert((regs[1] & 2) && (regs[2] & (1u << winIrq::eint2)) && !(regs[2] & (1u << winIrq::eint1)));
    assert(regs[3] == 0xa0 && machine->keyDown(8, 2) && machine->backlightOn());
    assert(!machine->codecPowered() && machine->codecGain() == 0);
    machine->setPen(false);
    machine->setCaseOpen(true);
    machine->setKey(8, 0, false);
    machine->softReset();
    assert(machine->run(1000) == WinStop::budget);
    assert((regs[2] & (1u << winIrq::eint1)) && !(regs[2] & (1u << winIrq::eint2)));
    assert(regs[3] == 0xb0 && !machine->keyDown(8, 0) && machine->keyDown(8, 2));
}

static void testOsarisState() {
    const auto options = osarisBoard::options();
    auto exact = make({0xeafffffe}, options);
    auto fast = make({0xeafffffe}, options);
    assert(fast->setFastEngine(true));
    auto& store = sdCardStore(1);
    const std::string id(64, 'a'), other(64, 'b');
    store.initializeWithBytes(std::vector<uint8_t>(512), id.c_str());
    assert(exact->insertCompactFlash(false));
    exact->setCaseOpen(false);
    exact->setKey(8, 2, true);
    exact->setPen(true, 350, 20);
    assert(exact->run(1000) == WinStop::budget);
    std::vector<uint8_t> state, before, after;
    std::string why;
    assert(exact->saveState(state, why));
    assert(fast->insertCompactFlash(false));
    assert(fast->loadState(state.data(), state.size(), why));
    assert(!fast->caseOpen() && fast->keyDown(8, 2) && fast->penDown() && fast->compactFlashInserted());
    assert(fast->nanoseconds() == exact->nanoseconds());

    fast->ejectCompactFlash();
    store.initializeWithBytes(std::vector<uint8_t>(512), other.c_str());
    assert(fast->insertCompactFlash(true));
    assert(fast->saveState(before, why));
    assert(!fast->loadState(state.data(), state.size(), why));
    assert(fast->saveState(after, why) && before == after);
    fast->ejectCompactFlash();
    assert(!fast->loadState(state.data(), state.size(), why));
    fast->setCompactFlashSwapOnLoad(true);
    assert(fast->loadState(state.data(), state.size(), why) && !fast->compactFlashInserted());
    store.reset();
}

static void testGeofoxState() {
    const auto options = geofoxBoard::options(true, 4u << 20);
    auto exact = make({0xeafffffe}, options);
    auto fast = make({0xeafffffe}, geofoxBoard::options(false, 4u << 20));
    assert(fast->setFastEngine(true));
    auto& store = sdCardStore(1);
    const std::string id(64, 'c'), other(64, 'd');
    store.initializeWithBytes(std::vector<uint8_t>(512), id.c_str());
    assert(exact->insertCompactFlash(false) && fast->insertCompactFlash(false));
    auto packetWord = [](WindermereMachine& machine) {
        uint32_t command = 0x7080;
        auto* memory = cpuGetMem(machine.cpu());
        assert(memAccess(memory, Eiger::base + 0x500, 4, true, &command));
        assert(memAccess(memory, Eiger::base + 0x500, 4, false, &command));
        return command;
    };

    exact->setKey(7, 11, true);
    exact->setPowerKey(true);
    exact->setPen(true, 350, 190);
    assert(packetWord(*exact) == 0x211e);
    exact->setPointerMenu(true);
    assert(exact->run(1000) == WinStop::budget);
    std::vector<uint8_t> state, before, after;
    std::string why;
    assert(exact->saveState(state, why));
    assert(fast->loadState(state.data(), state.size(), why));
    assert(fast->geofoxUsKeyboard() && fast->keyDown(7, 11) && fast->powerKeyDown());
    assert(fast->penDown() && fast->pointerMenuDown() && fast->compactFlashInserted());
    assert(fast->nanoseconds() == exact->nanoseconds());
    assert(packetWord(*fast) == 0xe200);
    assert(packetWord(*fast) == 0x0300);

    fast->ejectCompactFlash();
    store.initializeWithBytes(std::vector<uint8_t>(512), other.c_str());
    assert(fast->insertCompactFlash(true));
    assert(fast->saveState(before, why));
    assert(!fast->loadState(state.data(), state.size(), why));
    assert(fast->saveState(after, why) && before == after);
    fast->ejectCompactFlash();
    store.reset();
}

static void testGeofoxBatteryReplacement() {
    const auto options = geofoxBoard::options(false, 4u << 20);
    auto machine = make({0xeafffffe}, options);
    auto readFlags = [](WindermereMachine& m) {
        uint32_t flags = 0;
        assert(memAccess(cpuGetMem(m.cpu()), Eiger::base + 0x140, 4, false, &flags));
        return flags;
    };
    const auto empty = geofoxBoard::powerInputs({BatteryPower::Mode::level, 0, false});
    machine->setPower(empty);
    assert(machine->soc.intc.raw & (1u << winIrq::batteryLow));
    assert(!(readFlags(*machine) & Eiger::newBatteryFlag));
    machine->setPower(geofoxBoard::powerInputs({BatteryPower::Mode::level, 0, true}));
    assert(!(readFlags(*machine) & Eiger::newBatteryFlag));

    const auto fresh = geofoxBoard::powerInputs({BatteryPower::Mode::level, 100, false});
    machine->setPower(empty);
    std::vector<uint8_t> depleted;
    std::string why;
    assert(machine->saveState(depleted, why));
    machine->setPower(fresh);
    assert(readFlags(*machine) & Eiger::newBatteryFlag);
    std::vector<uint8_t> state;
    assert(machine->saveState(state, why));
    auto restored = make({0xeafffffe}, options);
    assert(restored->loadState(state.data(), state.size(), why));
    assert(readFlags(*restored) & Eiger::newBatteryFlag);
    uint32_t clear = 0;
    assert(memAccess(cpuGetMem(restored->cpu()), Eiger::base + 0x5c0, 4, true, &clear));
    assert(!(readFlags(*restored) & Eiger::newBatteryFlag));

    restored->setPower(fresh);
    assert(restored->loadState(depleted.data(), depleted.size(), why));
    assert(!(readFlags(*restored) & Eiger::newBatteryFlag));
    restored->setPower(fresh);
    assert(readFlags(*restored) & Eiger::newBatteryFlag);
}

static void testGeofoxModem() {
    auto machine = make({0xeafffffe}, geofoxBoard::options(false, 4u << 20));
    constexpr uint32_t status = 0x30000000, attr = 0x70000000, uart = 0x780003f8;
    auto* memory = cpuGetMem(machine->cpu());
    auto read = [&](uint32_t address) {
        uint8_t value = 0;
        assert(memAccess(memory, address, 1, false, &value));
        return value;
    };
    auto write = [&](uint32_t address, uint8_t value) {
        assert(memAccess(memory, address, 1, true, &value));
    };
    std::vector<uint8_t> state, older;
    std::string error;
    assert(machine->saveState(older, error));
    assert(read(status) == 6);
    assert(machine->setGeofoxModem(true, error));
    assert(machine->geofoxModemState() == "modem idle" && read(status) == 0x18);
    auto& store = sdCardStore(1);
    const std::string id(64, 'c');
    store.initializeWithBytes(std::vector<uint8_t>(512), id.c_str());
    assert(!machine->insertCompactFlash(false) && read(attr) == 0xff);
    write(Eiger::base + 3, 0x88);
    assert(read(Eiger::base + 0x80) & 4);  // The 5 V rail is ready while PD7 holds reset.
    assert(read(attr) == 0xff);
    write(Eiger::base + 3, 8);
    assert(read(attr) == 1 && read(attr + 1) == 0xff && read(status) == 0xf8);
    assert(read(uart + 5) == 0xff);
    write(attr + 0x200, 0x41);
    write(attr + 0x202, 0x28);
    write(uart + 3, 3);
    write(uart + 4, 3);
    write(uart + 7, 0xaf);
    write(uart + 1, 2);
    assert(read(status) == 0x78 && read(attr + 0x202) == 0x2a);
    assert(machine->soc.intc.raw & (1u << winIrq::eint1));
    assert(read(uart + 2) == 2 && read(status) == 0xf8);
    assert(read(uart + 7) == 0xaf && read(uart + 5) == 0x60);
    assert(machine->saveState(state, error));
    assert(machine->setGeofoxModem(false, error) && read(status) == 6);
    assert(machine->loadState(state.data(), state.size(), error));
    assert(machine->geofoxModemInserted() && read(uart + 7) == 0xaf);
    write(Eiger::base + 3, 0);
    assert(read(status) == 0x18 && read(uart + 7) == 0xff);
    write(Eiger::base + 3, 8);
    assert(read(attr + 0x200) == 0);
    assert(machine->loadState(older.data(), older.size(), error));
    assert(!machine->geofoxModemInserted() && read(status) == 6);
    assert(machine->insertCompactFlash(false));
    assert(!machine->setGeofoxModem(true, error) && machine->compactFlashInserted());
    machine->ejectCompactFlash();
    store.reset();
}

int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--geofox") == 0) {
        testGeofoxState();
        testGeofoxBatteryReplacement();
        testGeofoxModem();
        std::puts("geofox-board: ok");
        return 0;
    }
    if (argc == 2 && std::strcmp(argv[1], "--osaris") == 0) {
        testOsarisBoard();
        testOsarisState();
        testEigerSerialAndInfrared(true);
        testEigerSerialAndInfrared(false);
        testEigerPollSkip(true);
        std::puts("osaris-board: ok");
        return 0;
    }
    if (argc != 1) return 2;
    testOsarisBoard();
    testOsarisState();
    testGeofoxState();
    testGeofoxBatteryReplacement();
    testSeries5State();
    testSeries5PowerAndSound();
    testEigerSerialAndInfrared(true);
    testEigerSerialAndInfrared(false);
    testFrame();
    testContrast();
    testKeyboard();
    testOnKey();
    testPen();
    testStandby();
    testRevoCase();
    testMaskedWake();
    testReset();
    testColdStartClock();
    testState();
    testCompactFlash(false);
    testCompactFlash(true);
    testFiveMxPeripherals();
    testMc218Rom();
    testFiveMxProBootBoard();
    testCodecState();
    testClockMultiplier();
    testPower();
    testGauge();
    testInfraredPhone();
    testInfraredLoad();
    testDockSerial();
    testDockModem();
    testDockPrinter();
    testSerialPrinterLimit();
    testCopySkip();
    testPollSkipInterrupt();
    testEigerPollSkip(false);
    testEigerPollSkip(true);
    std::puts("windermere-machine: ok");
    return 0;
}
