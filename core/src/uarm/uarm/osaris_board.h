#ifndef FROND_OSARIS_BOARD_H
#define FROND_OSARIS_BOARD_H

#include <algorithm>
#include <string_view>

#include "revo_board.h"
#include "revo_power.h"
#include "soc_Windermere.h"

namespace osarisBoard {
constexpr int width = 320, height = 200;
constexpr int panelWidth = 440, panelHeight = 200, penLeft = -60;
constexpr unsigned modifierColumn = 8;
constexpr unsigned onColumn = 0, onRow = 2;

// Seven scanned columns on PA0–6 and four active-low modifier lines on PB4–7.
inline constexpr std::string_view keys[][7] = {
    {"1", "8", "esc", "u", "tab", "space", "z"},
    {"2", "9", "q", "j", "a", "comma", "x"},
    {"3", "0", "w", "i", "s", "m", "menu"},
    {"4", "p", "e", "k", "d", "dot", "c"},
    {"5", "quote", "r", "o", "f", "left", "v"},
    {"6", "enter", "t", "l", "g", "down", "b"},
    {"7", "del", "y", "up", "h", "right", "n"},
    {},
    {"lshift", "rshift", "ctrl", "fn"},
};
inline bool findKey(std::string_view name, int& column, int& row) {
    if (name.empty()) return false;
    for (unsigned c = 0; c < std::size(keys); ++c)
        for (unsigned r = 0; r < std::size(keys[c]); ++r)
            if (keys[c][r] == name) {
                column = c;
                row = r;
                return true;
            }
    return false;
}

inline void touchReading(int x, int y, uint16_t& rawX, uint16_t& rawY) {
    x = std::clamp(x, penLeft, penLeft + panelWidth - 1);
    const int panelY = std::clamp(y, 0, panelHeight - 1);
    // Invert the centre of each pixel through Exyin's factory calibration.
    const int64_t px = int64_t(x) * 65536 + 32768 + 6440782;
    const int64_t py = int64_t(panelY) * 65536 + 32768 + 3369451;
    constexpr int64_t determinant = 8220 * 4929 - 7 * 46;
    rawX = uint16_t((4929 * px + 46 * py) / determinant);
    rawY = uint16_t((7 * px + 8220 * py) / determinant);
}

struct PrintedIcon {
    std::string_view name;
    int x, y;
};

inline constexpr PrintedIcon printedIcons[] = {
    {"word", -30, 20}, {"sheet", -30, 60}, {"data", -30, 100},
    {"agenda", -30, 140}, {"extras", -30, 180}, {"system", 350, 20},
    {"menu", 350, 60}, {"clipboard", 350, 100}, {"zoom-in", 350, 140}, {"zoom-out", 350, 180},
};

constexpr uint32_t defaultRam = 8u << 20;

inline revoPower::Inputs powerInputs(const BatteryPower& battery) {
    revoPower::Inputs in;
    in.battery = uint16_t(2000 + 10 * battery.Percent());
    in.reference = 1000;
    in.mains = battery.ExternalPower();
    in.batteryLow = !in.mains && battery.Percent() == 0;
    return in;
}

inline WindermereOptions options(uint32_t ram = defaultRam) {
    WindermereOptions board;
    board.asic = WindermereOptions::Asic::eiger7111;
    board.cpuModel = ArmCpuModel::arm7100;
    board.cpuid = arm7100CpuId;
    board.romChipBytes = 8u << 20;
    board.ramBytes = ram;
    board.ramBankBytes = ram > (4u << 20) ? ram / 2 : 0;
    board.pinLevels[WinGpio::b] = 0xf0;
    board.pinLevels[WinGpio::d] = 0;
    board.adc[revoPower::batteryChannel] = 3000;
    board.adc[revoPower::referenceChannel] = 1000;
    auto& eeprom = board.series5Eeprom.words;
    eeprom[0xc] = 0xbeef;
    eeprom[0xd] = 0xdead;
    eeprom[0xf] = (0xbe ^ 0xef ^ 0xde ^ 0xad ^ 0x42) << 8;
    board.keepClockOnColdStart = false;
    return board;
}
}

#endif
