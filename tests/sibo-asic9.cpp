#include "sibo_machine.h"
#include "sibo_charger.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <utility>

namespace {
using sibo::Asic9;
using sibo::SerialSlave;

#define CHECK(expr) do { if (!(expr)) {     std::fprintf(stderr, "ASIC9 line %d: %s\n", __LINE__, #expr);     std::abort(); } } while (false)

struct Pins : Asic9::Pins {
    uint8_t columns = 0;
    uint16_t outputsAB = 0, outputsCD = 0;
    bool level = false;
    unsigned played = 0;
    uint8_t sample = 0;
    uint64_t sampleClock = 0;
    std::vector<uint64_t> audioEvents;

    uint16_t portAB(uint8_t select) override { columns = select; return 0x005a; }
    uint16_t portCD() override { return 0xaa00; }
    void driveAB(uint16_t value, uint16_t) override { outputsAB = value; }
    void driveCD(uint16_t value, uint16_t) override { outputsCD = value; }
    void buzzer(bool value, uint64_t clocks) override {
        level = value;
        audioEvents.push_back(clocks);
    }
    uint8_t record() override { return 0x37; }
    void play(uint8_t value, uint64_t clocks) override {
        ++played;
        sample = value;
        sampleClock = clocks;
        audioEvents.push_back(clocks);
    }
};

struct Slave : SerialSlave {
    std::vector<std::pair<Frame, uint8_t>> frames;
    uint8_t next = 0x61;

    void transmit(Frame frame, uint8_t value) override { frames.emplace_back(frame, value); }
    uint8_t receive() override { return next++; }
};

void memoryAndLcd() {
    std::vector<uint8_t> ram(0x200000), rom(0x200000);
    rom[0x1a0000] = 0x11;
    rom[0x1fffff] = 0x22;
    rom[0x180000] = 0x33;
    rom[0x190000] = 0x44;
    Asic9 chip(ram, rom, 0x100000);

    CHECK(chip.read8(0xa0000) == 0x11 && chip.read8(0xfffff) == 0x22);
    CHECK(chip.read8(0x80000) == 0xff);
    chip.out8(0x2a, 0xf8);
    chip.out8(0x2b, 0xf9);
    CHECK(chip.in16(0x2a) == 0xf9f8);
    CHECK(chip.read8(0x80000) == 0x33 && chip.read8(0x90000) == 0x44);
    chip.write8(0x90000, 0x10);
    CHECK(chip.read8(0x90000) == 0x44);

    chip.out16(0x02, 0x10);
    chip.out16(0x28, 0x1101);
    chip.write16(0x6ffff, 0x1234);
    CHECK(ram[0x1ffff] == 0x34 && ram[0x110000] == 0x12);
    CHECK(chip.read16(0x6ffff) == 0x1234);
    chip.out8(0x29, 0x21);
    CHECK(chip.read8(0x70000) == 0xff);
    chip.out8(0x29, 0x41);
    CHECK(chip.read8(0x70000) == ram[0x10000]);

    chip.out16(0x16, 0x01ff);
    chip.out16(0x18, 0x0100);
    chip.out8(0x14, 0);
    chip.write8(0x1200, 0x77);
    chip.write8(0x2000, 0xff);
    CHECK(chip.read8(0x1200) == 0x77 && chip.read8(0x2000) == 0);
    CHECK(chip.takeNmi() && !chip.takeNmi());
    CHECK(chip.in8(0x04) & 2);
    chip.out8(0x09, 0);
    CHECK(!(chip.in8(0x04) & 2));
    chip.out8(0x15, 0);
    chip.write8(0x2000, 0xff);
    CHECK(chip.read8(0x2000) == 0xff);

    chip.out16(0x04, 0x7257);
    CHECK(chip.lcdWidth() == 480 && chip.lcdHeight() == 160);
    ram[0x400] = 0x01;
    ram[0x400 + 9600] = 0x02;
    CHECK(chip.pixel(0, 0) == Asic9::Shade::white);
    chip.out8(0x03, 0x04);
    CHECK(chip.pixel(0, 0) == Asic9::Shade::black);
    CHECK(chip.pixel(1, 0) == Asic9::Shade::grey);
    CHECK(chip.pixel(2, 0) == Asic9::Shade::white);
    chip.out8(0x02, 0x90);
    CHECK(chip.pixel(1, 0) == Asic9::Shade::white);
    chip.out16(0x04, 0x393f);
    CHECK(chip.lcdWidth() == 256 && chip.lcdHeight() == 160);
}

void timersAndPins() {
    std::vector<uint8_t> ram(0x40000), rom(0x100000);
    Pins pins;
    Asic9 chip(ram, rom, 0x40000, &pins);
    CHECK(chip.in16(0x04) == 0xe020);
    CHECK(chip.in16(0x04) == 0xc020);
    chip.out8(0x0b, 0);
    CHECK(chip.in16(0x04) == 0x0020);

    chip.out8(0x08, 0xff);
    chip.advance(239999);
    CHECK(chip.irqVector() == -1);
    chip.advance(1);
    CHECK(chip.irqVector() == 0x79 && chip.in16(0x06) == 2);
    // The V30 acknowledges the vector and blocks equal or lower priorities until EOI.
    v30::Cpu cpu(chip);
    cpu.s[v30::CS] = 0;
    cpu.r[v30::SP] = 0x400;
    cpu.flags |= v30::IF;
    chip.write16(0x79 * 4, 0x1234);
    cpu.irq(chip.irqVector());
    CHECK(cpu.step() == v30::Result::ok && cpu.ip == 0x1234);
    CHECK(chip.irqVector() == -1);
    chip.out8(0x0c, 0);
    chip.setKeyboard(true);
    CHECK(chip.irqVector() == -1);
    chip.out8(0x0a, 0);
    chip.externalInterrupt(2, true);
    CHECK(chip.irqVector() == 0x7b && (chip.in8(4) & 0x80));
    chip.setKeyboard(true, false);
    CHECK(chip.irqVector() == 0x7d && (chip.in8(4) & 0x80));
    chip.setKeyboard(false);
    CHECK(chip.irqVector() == 0x7d && !(chip.in8(4) & 0x80));
    chip.externalInterrupt(2, false);
    chip.slaveInterrupt(true);
    CHECK(chip.irqVector() == -1);
    chip.out8(0x2d, 0x80);
    CHECK(chip.irqVector() == 0x7a);
    chip.out8(0x0d, 0);
    CHECK(chip.irqVector() == -1);

    chip.out16(0x02, 0xb000);
    chip.out8(0x2c, 0x2a);
    chip.out16(0x12, 2);
    chip.out16(0x1e, 3);
    chip.advance(29);
    CHECK(chip.in16(0x12) == 1 && chip.irqVector() == -1);
    chip.advance(1);
    CHECK(chip.in16(0x12) == 0 && chip.irqVector() == 0x7e && pins.level);
    chip.advance(15);
    CHECK(chip.in16(0x12) == 2 && chip.in16(0x1e) == 0);
    chip.out8(0x0e, 0);
    CHECK(chip.irqVector() == 0x7f);
    chip.out8(0x0f, 0);
    CHECK(chip.irqVector() == -1);
    chip.advance(30);
    CHECK(!pins.level && chip.irqVector() == 0x7e);

    chip.out16(0x22, 0x00f0);
    chip.out8(0x20, 0xc0);
    CHECK(chip.in16(0x20) == 0x00ca && pins.outputsAB == 0x00c0 && pins.columns == 4);
    chip.out16(0x26, 0xff00);
    chip.out16(0x24, 0x1234);
    CHECK(chip.in16(0x24) == 0xaa34 && pins.outputsCD == 0x0034);

    chip.out16(0x80, 0xffff);
    chip.out16(0x82, 0x1234);
    chip.out16(0x10, 0);
    chip.advance(Asic9::oscillatorHz / 2);
    CHECK(!chip.takeNmi());
    chip.advance(Asic9::oscillatorHz / 2);
    CHECK(chip.in16(0x80) == 0 && chip.in16(0x82) == 0x1235);
    CHECK(chip.takeNmi() && (chip.in8(4) & 1));
    chip.out8(0x09, 0);
    chip.out8(0x10, 0);

    chip.out16(0x02, 0x0300);
    chip.setMains(false);
    chip.setDoor(true);
    chip.setBattery(false, true);
    CHECK(chip.takeNmi() && !chip.takeNmi());
    CHECK((chip.in16(0x04) & 0x103c) == 0x101c);
}

void powerInputs() {
    std::vector<uint8_t> ram(0x10000), rom(0x100000);
    Asic9 chip(ram, rom, 0x10000);
    chip.setDoor(true);
    CHECK((chip.in8(0x04) & 0x14) == 0x10 && !chip.takeNmi());
    chip.setDoor(false);
    chip.out16(0x02, 0x0300);
    chip.setDoor(true);
    CHECK((chip.in8(0x04) & 0x14) == 0x14 && chip.takeNmi());
    chip.out8(0x09, 0);
    chip.setDoor(true);
    CHECK(!chip.takeNmi() && (chip.in8(0x04) & 0x14) == 0x10);
    chip.setDoor(false);
    CHECK((chip.in8(0x04) & 0x14) == 0x04 && chip.takeNmi());
    chip.out8(0x09, 0);

    chip.out16(0x02, 0x0100);
    chip.setMains(false);
    chip.setBattery(false, true);
    CHECK((chip.in16(0x04) & 0x1028) == 0x1000 && !chip.takeNmi());
    chip.out16(0x02, 0x0300);
    CHECK((chip.in16(0x04) & 0x1028) == 0x1008 && chip.takeNmi());
    chip.out8(0x09, 0);
    chip.out8(0x0b, 0);
    CHECK(chip.in16(0x04) & 0x1000);
    chip.setBattery(false, true);
    chip.out16(0x02, 0x0100);
    chip.out16(0x02, 0x0300);
    CHECK(!chip.takeNmi());
    chip.setMains(true);
    chip.setBattery(true, false);
    CHECK((chip.in16(0x04) & 0x1028) == 0x1020);
    chip.out8(0x0b, 0);
    CHECK((chip.in16(0x04) & 0x1028) == 0x20);
}

void standby(bool fast, bool alarm) {
    std::vector<uint8_t> rom(0x100000);
    const uint8_t sleepCode[] = {0xfb, 0xf4, 0xe4, 0x02, 0x24, 0xbf, 0xe6, 0x02};
    std::copy(std::begin(sleepCode), std::end(sleepCode), rom.end() - 16);
    sibo::Machine machine(std::move(rom), 0x40000, Asic9::oscillatorHz, nullptr, fast);
    auto& chip = machine.hardware();
    const uint8_t vector = alarm ? 0x7e : 0x7b;
    chip.write16(vector * 4, 0x200);
    chip.write8(0x200, 0xcf); // IRET
    chip.out8(0x08, alarm ? 0x40 : 0x08);
    chip.out16(0x12, 3);

    machine.step();
    CHECK(!machine.sleeping());
    chip.out8(0x02, 0x40);
    CHECK(!machine.sleeping());
    machine.step();
    CHECK(machine.sleeping() && machine.wakes() == 0);
    while (machine.clocks() < 2 * Asic9::oscillatorHz) machine.step();
    CHECK(machine.sleeping() && !chip.takeNmi() && chip.in16(0x80) == 2);
    if (!alarm) {
        chip.setKeyboard(true, false);
        machine.step();
        CHECK(machine.sleeping());
        chip.setKeyboard(true, true);
    }
    const auto timeout = 4 * Asic9::oscillatorHz;
    while (machine.sleeping() && machine.clocks() < timeout) machine.step();
    CHECK(!machine.sleeping() && machine.wakes() == 1);
    CHECK(machine.processor().ip == sizeof(sleepCode));
    CHECK(chip.in16(0x80) == (alarm ? 3 : 2));
}

void mixedAudioClocks() {
    std::vector<uint8_t> ram(0x10000), rom(0x100000);
    Pins pins;
    Asic9 chip(ram, rom, 0x10000, &pins);
    chip.out16(0x02, 0x3800);
    chip.out8(0x2c, 0xa0);
    chip.out16(0x12, 65);
    chip.out16(0x1a, 0xd5);
    chip.out16(0x1a, 0x55);
    chip.advance(2000);
    const std::vector<uint64_t> expected{960, 975, 1920, 1965};
    CHECK(pins.audioEvents == expected);
}

void codecAndSerial() {
    std::vector<uint8_t> ram(0x10000), rom(0x100000);
    Pins pins;
    Slave first, second;
    Asic9 chip(ram, rom, 0x10000, &pins);
    chip.out16(0x02, 0x0800);
    CHECK(chip.recording() && (chip.in16(4) & 0x0800));
    chip.out8(0x08, 1);
    chip.advance(16 * 960);
    CHECK(chip.irqVector() == 0x78 && !(chip.in16(4) & 0x0800));
    CHECK(chip.in8(0x1b) == 0 && !(chip.in16(4) & 0x0800));
    for (unsigned i = 0; i < 16; ++i)
        CHECK(chip.in8(0x1a) == 0x37);
    CHECK(chip.in16(4) & 0x0800);
    chip.out8(0x1c, 0);
    CHECK(chip.irqVector() == -1);
    chip.out8(0x2c, 0x80);
    CHECK(!chip.recording());
    CHECK(!(chip.in16(4) & 0x0800));
    chip.out16(0x1a, 0x99ab);
    for (unsigned i = 1; i < 16; ++i)
        chip.out8(0x1a, 0xd5);
    CHECK(chip.in16(4) & 0x0800);
    chip.advance(1000);
    CHECK(!(chip.in16(4) & 0x0800));
    CHECK(pins.played == 1 && pins.sample == 0xab && chip.irqVector() == 0x78);
    CHECK(pins.sampleClock == 17 * 960);

    chip.connectSerial(0, &first);
    chip.connectSerial(1, &second);
    chip.out8(0x8e, 1);
    chip.out16(0x84, 0);
    CHECK(chip.busy() && first.frames.back().first == SerialSlave::Frame::null);
    CHECK(second.frames.empty());
    chip.advance(23);
    CHECK(chip.busy());
    chip.advance(1);
    CHECK(!chip.busy());
    chip.out8(0x8c, 0x46);
    CHECK(first.frames.back().second == 0x46 && first.next == 0x62);
    chip.advance(47);
    CHECK(chip.busy());
    chip.advance(1);
    CHECK(!chip.busy() && chip.in8(0x8a) == 0x61);
    chip.out8(0x8c, 0x00);
    CHECK(first.frames.back().second == 0x00 && first.next == 0x62);
    chip.out8(0x8c, 0x80);
    chip.out8(0x8a, 0xcd);
    chip.out8(0x8a, 0xee);
    CHECK(first.frames.back() == std::make_pair(SerialSlave::Frame::data, uint8_t(0xee)));
    chip.out8(0x8c, 0x90);
    chip.out8(0x8a, 0x01);
    chip.out8(0x8a, 0x02);
    CHECK(first.frames.back() == std::make_pair(SerialSlave::Frame::data, uint8_t(2)));
    chip.out8(0x8c, 0xc0);
    CHECK(chip.in8(0x8a) == 0x62 && chip.in8(0x8a) == 0x62);
    chip.out8(0x8c, 0xd0);
    CHECK(chip.in8(0x8a) == 0x63 && chip.in8(0x8a) == 0x64);

    // POLL stays suspended across repeated CPU steps until the frame ends.
    ram[0] = 0x9b;
    ram[1] = 0x90;
    v30::Cpu cpu(chip);
    cpu.s[v30::CS] = 0;
    CHECK(cpu.step() == v30::Result::poll);
    CHECK(cpu.step() == v30::Result::poll);
    chip.advance(24);
    CHECK(cpu.step() == v30::Result::ok && cpu.ip == 1);
    CHECK(cpu.step() == v30::Result::ok && cpu.ip == 2);

    ram[2] = 0xe4; // IN AL,0x91
    ram[3] = 0x91;
    cpu.flush();
    try {
        cpu.step();
        CHECK(false);
    } catch (const sibo::UnmappedAsic9Port& error) {
        CHECK(error.port == 0x91 && !error.write);
    }
    try {
        chip.out16(0xfffe, 0);
        CHECK(false);
    } catch (const sibo::UnmappedAsic9Port& error) {
        CHECK(error.port == 0xfffe && error.write);
    }
}
void workaboutCharging() {
    for (const uint32_t hz : {7680000u, 27648000u}) {
        const uint64_t hour = uint64_t(hz) * 3600;
        sibo::WorkaboutCharger charger;
        BatteryPower battery;
        const BatteryPower empty{BatteryPower::Mode::level, 0, true};
        battery = charger.configure(empty, battery);
        CHECK(charger.advance(battery, 12 * hour - 1, hz));
        CHECK(battery.Percent() == 89);
        auto off = empty;
        off.charging = false;
        battery = charger.configure(off, battery);
        CHECK(battery.Percent() == 89 && !battery.ExternalPower());
        CHECK(!charger.advance(battery, 100 * hour, hz));
        battery = charger.configure(empty, battery);
        CHECK(charger.advance(battery, 1, hz) && battery.Percent() == 90);
        CHECK(!charger.advance(battery, 720 * uint64_t(hz) - 1, hz));
        CHECK(charger.advance(battery, 1, hz) && battery.Percent() == 91);
        CHECK(charger.advance(battery, 2 * hour, hz) && battery.Percent() == 100);
        CHECK(!charger.advance(battery, hour, hz));
        battery = charger.configure({BatteryPower::Mode::host, 50, true}, battery);
        CHECK(!charger.advance(battery, hour, hz) && battery.Percent() == 50);
        battery = charger.configure({BatteryPower::Mode::level, 20, true}, battery);
        CHECK(!charger.advance(battery, 480 * uint64_t(hz) - 1, hz));
        CHECK(charger.advance(battery, 1, hz) && battery.Percent() == 21);
    }
}

void boardResets() {
    for (const size_t ramBytes : {256u << 10, 512u << 10, 1u << 20, 2u << 20}) {
        sibo::Machine machine(std::vector<uint8_t>(2u << 20), ramBytes);
        auto* ram = machine.memory();
        std::fill_n(ram, ramBytes, 0x5a);
        machine.reset(false);
        CHECK(std::all_of(ram, ram + ramBytes, [](uint8_t value) { return value == 0x5a; }));
        CHECK(machine.hardware().in16(0x04) == 0x2020);
        CHECK(machine.processor().s[v30::CS] == 0xffff && machine.processor().ip == 0);
        machine.reset(true);
        CHECK(std::all_of(ram, ram + ramBytes, [](uint8_t value) { return value == 0; }));
        CHECK(machine.hardware().in16(0x04) == 0xe020);
    }
}
}

int main() {
    boardResets();
    memoryAndLcd();
    timersAndPins();
    powerInputs();
    workaboutCharging();
    for (bool fast : {false, true}) {
        standby(fast, false);
        standby(fast, true);
    }
    mixedAudioClocks();
    codecAndSerial();
    std::puts("ASIC9 checks passed");
}
