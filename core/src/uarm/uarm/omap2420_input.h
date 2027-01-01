#ifndef FROND_OMAP2420_INPUT_H
#define FROND_OMAP2420_INPUT_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>

#include "omap2420_peripherals.h"

struct Omap2420SnapshotCodec;

class NokiaE90CoverInput {
public:
    static constexpr unsigned lidGpio = 97;
    static constexpr std::array<unsigned, 7> rowGpios{28, 23, 69, 70, 27, 68, 58};
    static constexpr std::array<unsigned, 5> columnGpios{117, 94, 115, 96, 95};

    void setLidOpen(bool nowOpen) { open = nowOpen; }
    bool lidOpen() const { return open; }

    bool setKey(unsigned row, unsigned column, bool pressed) {
        if (row >= rowGpios.size() || column >= columnGpios.size()) return false;
        held[row][column] = pressed;
        return true;
    }

    void updateGpio(std::array<omap2420::Gpio, 4>& gpio) const {
        gpio[lidGpio / 32].set(lidGpio % 32, open);
        for (unsigned row = 0; row < rowGpios.size(); ++row) {
            bool high = true;
            for (unsigned column = 0; column < columnGpios.size(); ++column) {
                const auto pin = columnGpios[column];
                if (held[row][column] && !gpio[pin / 32].out(pin % 32)) high = false;
            }
            const auto pin = rowGpios[row];
            gpio[pin / 32].set(pin % 32, high);
        }
    }

private:
    friend struct Omap2420SnapshotCodec;
    std::array<std::array<bool, columnGpios.size()>, rowGpios.size()> held{};
    bool open = true;
};

class NokiaN810Keyboard {
public:
    static constexpr unsigned address = 0x45;

    void startWrite() { expectingCommand = true; }

    void startRead() {
        byteIndex = 0;
        if (command == 0x89) {
            lastFifo = fifo;
            fifo.fill(0);
            fifoSize = 0;
        }
    }

    void send(uint8_t value) {
        if (expectingCommand) {
            command = value;
            byteIndex = 0;
            expectingCommand = false;
            return;
        }

        switch (command) {
            case 0x81: config = value; interrupts &= ~noInit; break;
            case 0x83:
                if (value == 0xaa) *this = NokiaN810Keyboard{};
                else reportError(1);
                break;
            case 0x85: if (byteIndex < 2) portSelect[byteIndex] = value; break;
            case 0x86: if (byteIndex < 2) portState[byteIndex] = value; break;
            case 0x90: keySize = value; break;
            case 0x93: clock = value; break;
            case 0x96:
                if (const unsigned pwm = value & 3; pwm)
                    interrupts |= 0x10u << pwm;
                break;
            // Halt and debounce have no effect on input already debounced by the host.
            case 0x8b: case 0x8f: case 0x95: case 0x97: break;
            default: reportError(2); break;
        }
        ++byteIndex;
    }

    uint8_t receive() {
        const unsigned byte = byteIndex++;
        switch (command) {
            case 0x80: return byte == 0 ? 0x01 : byte == 1 ? 0x01 : 0;
            case 0x82: {
                const uint8_t result = interrupts;
                interrupts &= noInit;
                return result;
            }
            case 0x87: return byte < 2 ? portSelect[byte] : 0;
            case 0x88: return byte < 2 ? portState[byte] : 0;
            case 0x89: case 0x8a: return byte < lastFifo.size() ? lastFifo[byte] : 0;
            case 0x8c: {
                const uint8_t result = error;
                error = 0;
                return result;
            }
            case 0x8e: return 0;
            case 0x91: return keySize;
            case 0x92: return config;
            case 0x94: return clock;
            default: return 0;
        }
    }

    bool irq() const { return interrupts != 0; }

    bool setKey(unsigned linuxKey, bool pressed) {
        for (const auto& key : keyMap) {
            if (key.linuxCode != linuxKey) continue;
            if (held[key.matrix] == pressed) return true;
            held[key.matrix] = pressed;
            if (!keySize) return true;
            if (fifoSize < fifo.size()) {
                fifo[fifoSize++] = key.matrix | (pressed ? 0x80 : 0);
                interrupts |= 1;
            } else {
                reportError(0x40);
            }
            return true;
        }
        return false;
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    static constexpr uint8_t noInit = 0x10;

    struct Key {
        uint8_t matrix;
        uint16_t linuxCode;
    };

    // RX-44 matrix positions and Linux input codes from the stock board file.
    static constexpr Key keyMap[] = {
        {0x01, 16}, {0x02, 37}, {0x03, 24}, {0x04, 25}, {0x05, 14}, {0x06, 30},
        {0x07, 31}, {0x08, 32}, {0x09, 33}, {0x0a, 34}, {0x0b, 35}, {0x0c, 36},
        {0x11, 17}, {0x12, 62}, {0x13, 38}, {0x14, 40}, {0x16, 44}, {0x17, 45},
        {0x18, 46}, {0x19, 47}, {0x1a, 48}, {0x1b, 49}, {0x1c, 42}, {0x1f, 65},
        {0x21, 18}, {0x22, 39}, {0x23, 12}, {0x24, 13}, {0x2b, 0x1d0}, {0x2c, 50},
        {0x2f, 66}, {0x31, 19}, {0x32, 97}, {0x34, 57}, {0x35, 51}, {0x37, 103},
        {0x3c, 127}, {0x3f, 64}, {0x41, 20}, {0x44, 52}, {0x46, 106}, {0x4f, 63},
        {0x51, 21}, {0x53, 108}, {0x55, 28}, {0x5f, 1}, {0x61, 22}, {0x64, 105},
        {0x71, 23}, {0x75, 96},
    };

    void reportError(uint8_t flags) {
        error |= flags;
        interrupts |= 8;
    }

    std::array<bool, 128> held{};
    std::array<uint8_t, 14> fifo{}, lastFifo{};
    std::array<uint8_t, 2> portSelect{}, portState{};
    unsigned fifoSize = 0, byteIndex = 0;
    uint8_t command = 0, interrupts = noInit, error = 0, config = 0x80, keySize = 0, clock = 0;
    bool expectingCommand = true;
};

class NokiaN8x0Input {
public:
    explicit NokiaN8x0Input(bool n810, uint32_t coreHz = 330000000)
        : n810(n810), sampleClocks(coreHz / (n810 ? 250 : 500)) { resetTouch(); }

    void spiSelect(bool active) {
        if (active != selected) hasSpiCommand = false;
        selected = active;
    }

    uint32_t spiTransfer(uint32_t word, unsigned bits) {
        if (!selected) return 0;
        return n810 ? tsc2005Transfer(word, bits) : tsc2301Transfer(word, bits);
    }

    void setTouchRaw(unsigned x, unsigned y, bool pressed, uint16_t contactZ1 = 256) {
        penX = std::clamp(x, 1u, 4094u);
        penY = std::min(y, 4094u);
        penDown = pressed;
        penZ1 = std::clamp<uint16_t>(contactZ1, 1, 4093);
        if (!pressed) nextSample = never;
        else scheduleSample();
    }

    bool setKey(unsigned linuxKey, bool pressed) {
        if (n810) return lm8323.setKey(linuxKey, pressed);
        // RX-34 TSC2301 keypad bits in stock Linux input-code order.
        static constexpr unsigned keyCodes[] = {0, 103, 63, 0, 105, 28, 106, 0, 1, 108, 62, 0, 66, 64, 65, 0};
        for (unsigned bit = 0; linuxKey && bit < std::size(keyCodes); ++bit) {
            if (linuxKey != keyCodes[bit]) continue;
            const uint16_t key = 1u << bit;
            if (pressed && !(heldKeys & key)) {
                heldKeys |= key;
                if (scannedKeys() & key) keypadIrq = true;
            } else if (!pressed) {
                heldKeys &= ~key;
                if (!scannedKeys()) keypadIrq = false;
            }
            return true;
        }
        return false;
    }

    void advance(uint64_t cycles) {
        now = cycles;
        if (nextSample == never || now < nextSample) return;
        nextSample = never;
        // Both stock drivers report a light contact as the primary pointer button.
        constexpr unsigned pressure = 32;
        const unsigned resistance = n810 ? 280 : 180;
        const unsigned z2 = std::min(4094u, penZ1 + std::min(3744u, pressure * 4096 * penZ1 / (std::max(penX, 1u) * resistance)));
        sample = {uint16_t(penX), uint16_t(penY), penZ1, uint16_t(z2)};
        pending = 0x0f;
    }

    uint64_t deadline() const { return nextSample; }
    bool touchIrq() const { return pending != 0; }
    bool keyIrq() const { return n810 ? lm8323.irq() : keypadIrq; }
    NokiaN810Keyboard* keyboard() { return n810 ? &lm8323 : nullptr; }

    void resetTouch() {
        registers.fill(0);
        if (n810) {
            registers[7] = 0x0004;
            registers[12] = 0x4000;
        } else {
            registers[0x20] = registers[0x21] = 0x4000;
            registers[0x22] = registers[0x26] = 0x8000;
            registers[0x45] = 0xaf00; // Audio blocks powered down.
        }
        scanning = keypadIrq = hasSpiCommand = false;
        pending = 0;
        sample.fill(0);
        nextSample = never;
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    static constexpr uint64_t never = UINT64_MAX;

    void scheduleSample() {
        if (scanning && penDown && !pending && nextSample == never)
            nextSample = now + sampleClocks;
    }

    void setScanning(bool active) {
        scanning = active;
        if (active) {
            scheduleSample();
        } else {
            nextSample = never;
            pending = 0;
        }
    }

    uint16_t readSample(unsigned index) {
        pending &= ~(1u << index);
        scheduleSample();
        return sample[index];
    }

    uint16_t scannedKeys() const {
        return (registers[0x21] & 0x4000) ? 0 : heldKeys & ~registers[0x30];
    }

    uint32_t tsc2301Transfer(uint16_t word, unsigned bits) {
        if (bits != 16) return 0;
        if (!hasSpiCommand) {
            hasSpiCommand = true;
            spiRead = word & 0x8000;
            spiReg = ((word >> 6) & 0x60) | ((word >> 5) & 0x1f);
            return 0;
        }
        const unsigned reg = spiReg;
        spiReg = (spiReg & 0x60) | ((spiReg + 1) & 0x1f);
        if (spiRead) {
            if (reg < 4) return readSample(reg);
            if (reg == 4) {
                keypadIrq = false;
                return scannedKeys();
            }
            if (reg == 0x21) return registers[reg] | (scannedKeys() ? 0x8000 : 0);
            if (reg == 0x26) return (registers[reg] & 0x7fff) | (pending ? 0 : 0x8000);
            if (reg == 0x45) return (registers[reg] & ~0x0004) | 0x0080; // Powered state settled.
            return registers[reg];
        }

        registers[reg] = word;
        if (reg == 0x20) setScanning(!(word & 0x4000) && (word & 0x3c00));
        if (reg == 0x21 || reg == 0x30) keypadIrq = scannedKeys() != 0;
        if (reg == 0x24 && word == 0xbb00) resetTouch();
        return 0;
    }

    uint32_t tsc2005Transfer(uint32_t word, unsigned bits) {
        if (bits == 8) {
            if (word & 0x80) {
                if (word & 2) resetTouch();
                else setScanning(!(word & 1));
            }
            return 0;
        }
        if (bits != 24) return 0;
        const unsigned reg = (word >> 19) & 0x0f;
        if (word & 0x010000) {
            if (reg < 4) return readSample(reg);
            if (reg == 7) {
                uint16_t status = registers[reg];
                for (unsigned i = 0; i < sample.size(); ++i)
                    if (pending & (1u << i)) status |= 1u << (15 - i);
                registers[reg] |= 0x0080; // Acknowledge the reset flag.
                return status;
            }
            return registers[reg];
        }
        if (reg >= 8 && reg < 15) registers[reg] = word;
        return 0;
    }

    const bool n810;
    const uint32_t sampleClocks;
    NokiaN810Keyboard lm8323;
    std::array<uint16_t, 128> registers{};
    std::array<uint16_t, 4> sample{};
    uint64_t now = 0, nextSample = never;
    unsigned penX = 0, penY = 0, pending = 0, spiReg = 0;
    uint16_t heldKeys = 0, penZ1 = 256;
    bool penDown = false, scanning = false, selected = false;
    bool spiRead = false, hasSpiCommand = false, keypadIrq = false;
};

#endif
