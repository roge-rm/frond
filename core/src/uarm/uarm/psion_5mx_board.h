#ifndef FROND_PSION_5MX_BOARD_H
#define FROND_PSION_5MX_BOARD_H

#include <algorithm>
#include <string_view>

#include "revo_power.h"
#include "revo_board.h"

namespace psion5mxBoard {
constexpr int penLeft = -45, penTop = -5, penRight = 649, penBottom = 274;
constexpr uint32_t etnaBase = 0x20000000, etnaSize = 0x1000;
constexpr uint16_t backupBattery = 3100;
enum class Model { series5mx, mc218, series5mxPro };

inline revoPower::Inputs powerInputs(const BatteryPower& battery) {
    revoPower::Inputs in;
    in.mains = battery.ExternalPower();
    in.batteryLow = !in.mains && battery.Percent() == 0;
    // Model an alkaline pair from 2.0 to 3.1 V. The backup cell is independent.
    in.battery = uint16_t(2000 + 11 * battery.Percent());
    in.reference = backupBattery;
    return in;
}

inline WindermereOptions options(uint32_t rtcStart, Model model = Model::series5mx) {
    WindermereOptions o;
    o.series5mx = true;
    o.romChipBytes = 8u << 20;
    if (model == Model::mc218) o.romChip1Bytes = 4u << 20;
    o.ramBytes = 16u << 20;
    if (model == Model::series5mxPro) {
        o.bootFlash = true;
        o.romChipBytes = 128u << 10;
        o.ramBytes = 32u << 20;
    }
    o.rtcStart = rtcStart;
    o.pinLevels[WinGpio::d] = 0;
    o.adc[2] = 3100;
    o.adc[6] = backupBattery;
    auto& e = o.eeprom.bytes;
    e.fill(0);
    e[0x0a] = e[0x0b] = e[0x0c] = 20;
    e[0x0d] = 30;
    const std::string_view name = model == Model::mc218 ? "Ericsson MC 218" : "SERIES5mx";
    constexpr std::string_view key = "PSIONPSIONPSION";
    e[0x28] = uint8_t(name.size());
    for (size_t i = 0; i < key.size(); ++i)
        e[0x29 + i] = uint8_t(key[i] ^ (i < name.size() ? name[i] : 0));
    // The MC218 and the Pro bootloader read these language bytes.
    if (model == Model::mc218) e[0x38] = e[0x39] = 1;
    if (model == Model::series5mxPro) e[0x38] = e[0x39] = 3;
    e[0] = revoEeprom::checksum;
    for (unsigned i = 1; i < e.size(); ++i) e[0] ^= e[i];
    return o;
}

inline void touchReading(int x, int y, uint16_t& rawX, uint16_t& rawY) {
    // The ADC covers the printed controls around the LCD as well as the LCD itself.
    rawX = uint16_t(std::clamp(50 + (x - penLeft) * 57 / 10, 0, 4095));
    rawY = uint16_t(std::clamp(3834 - (y - penTop) * 529 / 40, 0, 4095));
}
}

#endif
