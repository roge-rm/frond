#pragma once

#include <array>
#include <cstdint>
#include <cstring>

// The register side of a Cypress CY7C68001 (EZ-USB SX2), a USB device controller on the bus. No USB host is
// ever connected here, so its FIFOs stay empty and the descriptor it is given is never sent.
class CypressSx2 {
public:
    static constexpr uint8_t ready = 0x01, readBit = 0x40, addressBit = 0x80;

    CypressSx2() { Reset(); }

    // The chip reports READY once its clock runs after a reset.
    void Reset() {
        registers = {};
        registers[0x01] = 0xc9;
        registers[0x05] = 0x02;
        registers[0x06] = 0xa2;
        registers[0x07] = 0xa0;
        registers[0x08] = 0xe2;
        registers[0x09] = 0xe0;
        registers[0x0a] = registers[0x0c] = registers[0x0e] = registers[0x10] = 0x02;
        registers[0x1e] = 0x22;
        registers[0x1f] = 0x66;
        registers[0x2e] = 0xff;
        interrupts = ready;
        address = value = 0;
        nibbles = 0;
        reading = false;
    }

    // INT# is low while an interrupt or the value of a register waits to be read.
    bool InterruptPending() const { return reading || (interrupts & registers[0x2e]); }

    uint8_t ReadCommand() {
        if (reading) {
            reading = false;
            return registers[address];
        }
        for (uint8_t bit = 0x80; bit; bit >>= 1)
            if (interrupts & registers[0x2e] & bit) {
                interrupts &= uint8_t(~bit);
                return bit;
            }
        return 0;
    }

    // An address byte, then for a write the value's high and low nibbles. The descriptor RAM and the endpoint 0
    // buffer take more bytes than one.
    void WriteCommand(uint8_t byte) {
        if (byte & addressBit) {
            address = byte & 0x3f;
            reading = byte & readBit;
            nibbles = 0;
            return;
        }
        value = uint8_t(value << 4 | (byte & 0x0f));
        if (++nibbles != 2) return;
        nibbles = 0;
        if (Writable(address)) registers[address] = value;
    }

    template <typename T>
    void SaveLoad(T& helper) {
        helper.DoBuffer(registers.data(), registers.size());
        helper.Do8(interrupts).Do8(address).Do8(value).Do8(nibbles).DoBool(reading);
    }

    bool StateValid() const { return address < registers.size() && nibbles < 2; }

private:
    static bool Writable(uint8_t reg) {
        switch (reg) {
            case 0x05: case 0x1e: case 0x1f: case 0x20: case 0x2a: case 0x2b: case 0x2c: case 0x2d:
            case 0x30: case 0x31: case 0x32: return false;
            default: return true;
        }
    }

    std::array<uint8_t, 64> registers{};
    uint8_t interrupts = 0, address = 0, value = 0, nibbles = 0;
    bool reading = false;
};
