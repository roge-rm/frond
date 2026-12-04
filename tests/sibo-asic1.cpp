#include "sibo_machine.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace {
using sibo::Asic9;
using sibo::SerialSlave;

#define CHECK(expr) do { if (!(expr)) { \
    std::fprintf(stderr, "ASIC1/2 line %d: %s\n", __LINE__, #expr); \
    std::exit(1); \
} } while (false)

struct Pins : Asic9::Pins {
    uint8_t latch = 0;
    std::array<uint8_t, 10> keys{};
    std::vector<int16_t> samples;

    uint8_t keyboardColumn(unsigned index) override { return keys.at(index); }
    bool writeExpansionLatch(uint8_t value) override {
        latch = value;
        return true;
    }
    void tone(int16_t sample, uint64_t) override { samples.push_back(sample); }
};

struct Slave : SerialSlave {
    uint8_t reply = 0;
    unsigned frames = 0;
    bool clock = false;
    void transmit(Frame, uint8_t) override { ++frames; }
    uint8_t receive() override { return reply; }
    void setSerialClock(bool enabled, uint64_t) override { clock = enabled; }
};

void memoryAndDisplay() {
    std::vector<uint8_t> rom(0x80000), ram(0x20000);
    rom.front() = 0x43;
    rom.back() = 0x56;
    Asic9 chip(ram, rom, 0x20000, nullptr, true, Asic9::oscillatorHz, false, true);
    CHECK(chip.clockDivider() == 2);
    chip.out16(0x02, 0x3b);
    CHECK(chip.clockDivider() == 2);
    CHECK(chip.read8(0x80000) == 0x43 && chip.read8(0xfffff) == 0x56);
    CHECK(chip.romPage(0x80000) == rom.data());
    CHECK(chip.romPage(0x70000) == nullptr);
    chip.write8(0x10000, 0x61);
    chip.write16(0x20000, 0x5678);
    CHECK(chip.read8(0x10000) == 0x61 && chip.read16(0x20000) == 0xffff);
    chip.write8(0x80000, 0x99);
    CHECK(chip.read8(0x80000) == 0x43);

    chip.out16(0x04, 0x9cdf);
    CHECK(chip.lcdEnabled() && chip.lcdWidth() == 240 && chip.lcdHeight() == 80);
    chip.write8(0x400, 0x81);
    chip.write8(0x420, 0x04);
    CHECK(chip.pixel(0, 0) == Asic9::Shade::black && chip.pixel(7, 0) == Asic9::Shade::black);
    CHECK(chip.pixel(2, 1) == Asic9::Shade::black && chip.pixel(2, 0) == Asic9::Shade::white);
    chip.out8(0x02, 0x1b);
    chip.out8(0x00, 0xf0);
    chip.out8(0x100, 0x10);
    CHECK(chip.standbyArmed());
    chip.out8(0x100, 0x30);
    CHECK(!chip.standbyArmed());
    chip.out8(0x02, 0x1b);
    CHECK(!chip.lcdEnabled() && chip.pixel(0, 0) == Asic9::Shade::white);

    chip.out16(0x16, 0x01ff);
    chip.out16(0x18, 0x0100);
    chip.out16(0x14, 0);
    chip.write16(0x1000, 0x5555);
    CHECK(chip.read16(0x1000) == 0 && chip.takeNmi());
    CHECK((chip.in8(0x03) & 3) == 0);
    chip.in8(0x14);
    chip.write16(0x1000, 0x5555);
    CHECK(chip.read16(0x1000) == 0x5555);
}

void interrupts() {
    sibo::Machine board(std::vector<uint8_t>(0x80000), 0x40000,
                        Asic9::oscillatorHz, nullptr, false, false, true);
    auto& chip = board.hardware();
    chip.out8(0x08, 0x31);
    chip.out8(0x02, 0x06);
    chip.out16(0x12, 3);
    chip.advance(44);
    CHECK(chip.irqVector() < 0);
    chip.advance(1);
    CHECK(chip.irqVector() == 0x7d);
    chip.acknowledgeIrq(0x7d);
    chip.out8(0x0e, 0);
    chip.out8(0x0a, 0);
    chip.advance(Asic9::oscillatorHz / 32 - 45);
    CHECK(chip.irqVector() == 0x78);
    chip.acknowledgeIrq(0x78);
    chip.out8(0x0c, 0);
    chip.out8(0x0a, 0);

    chip.out8(0x80, 0);
    chip.out8(0x82, 0x43);
    chip.slaveInterrupt(true);
    CHECK(chip.irqVector() == 0x7c);
    chip.slaveInterrupt(false);
    chip.setKeyboard(true, true);
    CHECK(chip.irqVector() == 0x7c && (chip.in8(0x88) & 1));
    CHECK(!(chip.in8(0x88) & 1) && chip.irqVector() < 0);

    chip.out8(0x02, 0x02);
    chip.out16(0x12, 2);
    chip.advance(Asic9::oscillatorHz / 4);
    CHECK(chip.in16(0x12) == 1);

    chip.out8(0x88, 0x10);
    chip.setDoor(true);
    CHECK(chip.takeNmi() && (chip.in8(0x03) & 2) && (chip.in8(0x86) & 1));
    chip.out8(0x88, 0);
    CHECK(!(chip.in8(0x03) & 2));
    chip.out8(0x88, 0x10);
    chip.setDoor(false);
    CHECK(!chip.takeNmi() && !(chip.in8(0x03) & 2));
    chip.setDoor(true);
    CHECK(chip.takeNmi());
    chip.setDoor(false);
    CHECK(!chip.takeNmi() && !(chip.in8(0x86) & 1));
}

void keyboardAndSerial() {
    Pins pins;
    sibo::Machine board(std::vector<uint8_t>(0x80000), 0x40000,
                        Asic9::oscillatorHz, &pins, false, false, true);
    auto& chip = board.hardware();
    pins.keys[0] = 0x02;
    pins.keys[9] = 0x80;
    chip.out8(0x84, 1);
    CHECK(chip.in8(0x84) == 0x02);
    chip.out8(0x84, 10);
    CHECK(chip.in8(0x84) == 0x80);
    chip.out8(0x84, 15);
    CHECK(chip.in16(0x84) == 0xff82);
    chip.out8(0x100, 0xa3);
    CHECK(pins.latch == 0xa3 && chip.lcdBias() == 3);

    std::array<Slave, 8> slaves;
    for (unsigned channel = 0; channel < slaves.size(); ++channel) {
        slaves[channel].reply = 1 << channel;
        chip.connectSerial(channel, &slaves[channel]);
    }
    chip.out8(0x80, 1);
    chip.out8(0x82, 1);
    chip.out8(0x86, 0x80);
    CHECK(slaves[1].clock && slaves[7].clock && !slaves[2].clock);
    constexpr unsigned selects[] = {0x40, 1, 2, 4, 8, 0x50, 0x60, 0x70};
    for (unsigned channel = 0; channel < slaves.size(); ++channel) {
        chip.out8(0x8e, selects[channel]);
        chip.out8(0x8c, 0x43);
        CHECK(chip.busy());
        chip.advance(2 * 60 - 1);
        CHECK(chip.busy());
        chip.advance(1);
        CHECK(!chip.busy() && chip.in8(0x8a) == (1 << channel));
        CHECK(slaves[channel].frames == 1);
    }
    chip.out8(0x8e, 0x73);
    chip.out8(0x88, 1);
    CHECK(slaves[1].frames == 2 && slaves[2].frames == 2 && slaves[7].frames == 2);
    CHECK(slaves[0].frames == 1 && slaves[3].frames == 1);
}

void tones() {
    Pins pins;
    sibo::Machine board(std::vector<uint8_t>(0x80000), 0x40000,
                        Asic9::oscillatorHz, &pins, false, false, true);
    auto& chip = board.hardware();
    chip.out8(0x200, 0x15);
    chip.advance(Asic9::oscillatorHz / 10);
    CHECK(pins.samples.size() == 800);
    auto power = [&](double hz) {
        double sin = 0, cos = 0;
        for (size_t i = 0; i < pins.samples.size(); ++i) {
            const auto angle = 6.283185307179586 * hz * i / 8000;
            sin += pins.samples[i] * std::sin(angle);
            cos += pins.samples[i] * std::cos(angle);
        }
        return std::hypot(sin, cos);
    };
    CHECK(power(770.46) > 600000 && power(1341.66) > 750000 && power(500) < 30000);
    chip.out8(0x200, 1);
    CHECK(pins.samples.size() == 801 && pins.samples.back() == 0);
    chip.advance(Asic9::oscillatorHz / 10);
    CHECK(pins.samples.size() == 801);
}
}

int main() {
    memoryAndDisplay();
    interrupts();
    keyboardAndSerial();
    tones();
    std::puts("ASIC1/2: memory, LCD, interrupts, keyboard, eight serial channels and PCD3311 passed");
}
