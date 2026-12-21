#ifndef FROND_NEWTON_KEYNES_H
#define FROND_NEWTON_KEYNES_H

#include <algorithm>
#include <array>
#include <cstdint>

#include "BatteryPower.h"

class NewtonKeynes {
  public:
    bool select(uint32_t offset) {
        if (offset < 0x050000 || offset >= 0x058000 || (offset & 0x3ff) != 0) return false;
        command = (offset - 0x050000) / 0x400;
        return true;
    }

    void write(uint32_t value, uint64_t clocks) {
        switch (command) {
            case 0:
                commands[0] = value & ~0x8000u;
                break;
            case 2:
                commands[2] = value & ~0x8008u;
                if (value & 0x8000) {
                    remaining = ((value >> 10) & 31) + 1;
                    // The CL-PS7020 ADC takes 19 microseconds per sample.
                    readyAt = clocks + 475;
                }
                break;
            case 0x10:
                commands[0xf] &= ~value;
                break;
            default:
                commands[command] = value;
                break;
        }
        refreshPen();
    }

    uint32_t audioRate() const {
        switch (commands[10] & 0xf000) {
            case 0x2000: return 14400;
            case 0: return 7200;
            default: return 21600;
        }
    }

    int16_t outputSample(int16_t sample) const {
        // The stock driver encodes 2.46 dB per step in the upper six bits.
        static constexpr auto gains = [] {
            std::array<uint32_t, 64> table{};
            table[0] = 65536;
            for (unsigned i = 1; i < table.size() - 1; ++i)
                table[i] = (table[i - 1] * 49376 + 32768) >> 16;
            return table;
        }();
        return int16_t(int32_t(sample) * int32_t(gains[(commands[6] >> 10) & 63]) / 65536);
    }

    const BatteryPower& powerSetting() const { return battery; }
    bool headphonesInserted() const { return headphones; }
    void setBattery(BatteryPower setting) { battery = setting; }
    void setChargingOutput(bool enabled) { charger = enabled; }
    void setHeadphones(bool inserted) {
        if (headphones != inserted) commands[0xf] |= headphonePin;
        headphones = inserted;
    }
    void setVolume(unsigned percent) { volume = std::min(percent, 100u); }
    unsigned volumeSetting() const { return volume; }

    uint32_t response() const {
        if (command == 0xe)
            return (commands[command] & ~headphonePin) | (headphones ? 0u : headphonePin);
        return commands[command];
    }
    uint32_t status(uint64_t clocks) const { return 0xb0u | (available(clocks) ? 0x801u : 0u); }

    bool available(uint64_t clocks) const { return remaining != 0 && clocks >= readyAt; }
    unsigned count() const { return remaining; }
    uint64_t nextSampleClock() const { return remaining ? readyAt : UINT64_MAX; }
    uint16_t sample(uint64_t clocks) {
        if (!available(clocks)) return 0;
        --remaining;
        return value();
    }

    void setPen(int x, int y, bool down) {
        penX = std::clamp(x, 0, 479);
        penY = std::clamp(y, 0, 319);
        if (!down) penLatched = false;
        penDown = down;
        refreshPen();
    }

    bool interrupt() const { return (commands[0xf] & commands[0x13]) != 0; }

    template <class A> void state(A& a) {
        uint32_t selected = command, samples = remaining, x = penX, y = penY;
        a.DoBuffer32(commands.data(), commands.size()).Do32(selected).Do32(samples).Do64(readyAt)
            .Do32(x).Do32(y).DoBool(penDown).DoBool(penLatched)
            .Require(selected < commands.size() && samples <= 32 && x < 480 && y < 320, "Keynes state");
        command = selected;
        remaining = samples;
        penX = int(x);
        penY = int(y);
    }

  private:
    void refreshPen() {
        if (penDown && !penLatched && (commands[0] & 0x2800) && (commands[0x13] & 0x200)) {
            commands[0xf] |= 0x200;
            penLatched = true;
        }
    }

    static constexpr uint32_t headphonePin = 0x1000;
    uint16_t value() const {
        const unsigned input = (commands[2] >> 5) & 15;
        // K Diags routes the ADC reference to MISCAIN, BATIN1 and BATIN2 for calibration.
        if ((commands[0xb] & 0x200) && !commands[0] && input >= 5 && input <= 7) return 0xe000;
        // The auxiliary mux can route the slider to ADC input 4.
        if (input == 11 || (input == 4 && (commands[1] & 0xf000) == 0x9000))
            return uint16_t((100u - volume) * 4095u / 100u * 16u);
        switch (input) {
            case 0:
            case 2:
                return penDown ? 0x1800 : 0xc000;
            case 6:
                // Guest voltage table uses 107 units of 16.16 volts per ADC count.
                return uint16_t((4'100u + 14u * battery.Percent()) * 65'536u / 107'000u * 16u);
            case 7:
                return charger && battery.ChargeInProgress() ? 0x0200 : 0;
            case 8:
                return battery.ExternalPower() ? 0xa9b0 : 0;
            case 9:
            case 10:
                // Both thermistors read 25 C at the centre of their ranges.
                return 0x8000;
            case 14:
                // Invert the ROM's nominal tablet calibration to get ADC counts from panel pixels.
                return uint16_t(16 * ((penX * 65536 + 0x16dfbf) / 0x20bf));
            case 15:
                return uint16_t(16 * ((penY * 65536 + 0x182900) / 0x16c6));
            default:
                return 0x9000;
        }
    }

    std::array<uint32_t, 32> commands{};
    unsigned command = 0, remaining = 0;
    uint64_t readyAt = 0;
    int penX = 0, penY = 0;
    bool penDown = false, penLatched = false;
    BatteryPower battery;
    bool charger = false, headphones = false;
    unsigned volume = 44;
};

#endif
