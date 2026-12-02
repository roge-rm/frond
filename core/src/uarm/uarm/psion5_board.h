#ifndef FROND_PSION5_BOARD_H
#define FROND_PSION5_BOARD_H

#include <algorithm>
#include <iterator>
#include <vector>

#include "revo_board.h"
#include "revo_power.h"

namespace psion5Board {
constexpr int width = 640, height = 240;
constexpr int panelWidth = 695, panelHeight = 280;
// ECust reports the LCD origin at (45, 5) in the wider pen panel.
constexpr int penLeft = -45, penTop = -5;

constexpr uint16_t mainBatteryCount(unsigned percent) { return uint16_t(2000 + 10 * percent); }

inline revoPower::Inputs powerInputs(const BatteryPower& battery) {
    revoPower::Inputs in;
    in.battery = mainBatteryCount(battery.Percent());
    in.reference = 1000;
    in.mains = battery.ExternalPower();
    in.batteryLow = !in.mains && battery.Percent() == 0;
    return in;
}

inline void touchReading(int x, int y, uint16_t& rawX, uint16_t& rawY) {
    // The left and bottom strips of the panel carry the printed icons.
    const int panelX = std::clamp(x, penLeft, penLeft + panelWidth - 1) - penLeft;
    const int panelY = std::clamp(y, penTop, penTop + panelHeight - 1) - penTop;
    rawX = uint16_t(4079 - panelX * 57 / 10);
    rawY = uint16_t(3834 - panelY * 529 / 40);
}

inline unsigned contrast(unsigned pump, uint8_t portB, uint8_t direction) {
    // Fit the boost converter's feedback response to VArmP2's 59 ordered settings.
    // The four pins contribute only while driven. The stock pump duty is 11/16.
    constexpr int numeratorChange[2][4] = {{1160, 3000, 6540, 12400}, {-2240, -4200, -8200, -20700}};
    constexpr int denominatorChange[2][4] = {{-17, -3, 1, -25}, {4, 31, 78, -1}};
    int numerator = 34000, denominator = 1000;
    for (unsigned pin = 0; pin < 4; ++pin) {
        if (!(direction & (4u << pin))) continue;
        const unsigned high = portB >> (pin + 2) & 1;
        numerator += numeratorChange[high][pin];
        denominator += denominatorChange[high][pin];
    }
    return std::min(31u, std::max(0, numerator) * pump * 31 / (denominator * 58 * 11));
}

// EKeyb reads the 56 scancodes at 0x5007b0c0 via the pointer at 0x5007abd0.
// They match the Revo matrix, including the three recorder switches.
inline const revoBoard::RevoKey* findKey(const std::string& name) {
    if (name == "record") return revoBoard::findKey("sc9e");
    if (name == "play") return revoBoard::findKey("sc9c");
    if (name == "stop") return revoBoard::findKey("sc9d");
    if (name == "apostrophe") return revoBoard::findKey("sc7e");
    if (name == "period") return revoBoard::findKey("sc7a");
    if (name == "comma") return revoBoard::findKey("sc79");
    return revoBoard::findKey(name);
}

struct PrintedIcon {
    std::string_view name;
    int x, y;
};

// Centres in LCD coordinates. The guest maps the ADC readings to its input regions.
inline constexpr PrintedIcon printedIcons[] = {
    {"menu", -27, 30}, {"clipboard", -27, 84}, {"infrared", -27, 135},
    {"zoom-in", -27, 187}, {"zoom-out", -27, 224},
    {"system", -16, 260}, {"word", 62, 260}, {"sheet", 139, 260},
    {"data", 216, 260}, {"agenda", 293, 260}, {"time", 370, 260},
    {"calc", 447, 260}, {"sketch", 524, 260}, {"extras", 601, 260},
};

// The known build 113 dump has two jumps into missing RAM overlays.
inline bool repairBuild113(std::vector<uint8_t>& rom) {
    struct Overlay {
        size_t offset;
        uint8_t jump[8];
        uint8_t code[8];
    };
    constexpr Overlay overlays[] = {
        // Save LR and load the kernel's existing literal at 0x19000.
        {0x18f90, {0x04, 0xf0, 0x1f, 0xe5, 0x6c, 0x02, 0xe0, 0xff},
                  {0x00, 0x40, 0x2d, 0xe9, 0x64, 0x30, 0x9f, 0xe5}},
        // Restore the loader's stack and registers as in build 145.
        {0x53e1c, {0x04, 0xf0, 0x1f, 0xe5, 0xa8, 0x02, 0xd0, 0xff},
                  {0x78, 0xd0, 0x8d, 0xe2, 0xf0, 0x81, 0xbd, 0xe8}},
    };
    for (const auto& overlay : overlays) {
        if (rom.size() < overlay.offset + sizeof overlay.jump ||
            !std::equal(std::begin(overlay.jump), std::end(overlay.jump), rom.begin() + overlay.offset))
            return false;
    }
    for (const auto& overlay : overlays)
        std::copy(std::begin(overlay.code), std::end(overlay.code), rom.begin() + overlay.offset);
    return true;
}

inline constexpr uint32_t defaultRam = 8u << 20;

inline WindermereOptions options(uint8_t languageIndex = 0, uint8_t keyboardIndex = 0,
                                 uint32_t ram = defaultRam) {
    WindermereOptions board;
    board.asic = WindermereOptions::Asic::eiger7110;
    board.cpuModel = ArmCpuModel::arm7100;
    board.cpuid = arm7100CpuId;
    board.romChipBytes = 4u << 20;
    board.romChip1Bytes = 2u << 20;
    board.ramBytes = ram;
    board.ramBankBytes = ram == defaultRam ? 4u << 20 : 0;
    board.pinLevels[WinGpio::d] = 0;
    board.adc[revoPower::batteryChannel] = mainBatteryCount(100);
    board.adc[revoPower::referenceChannel] = 1000;
    board.keepClockOnColdStart = false;
    board.series5Eeprom = psion5Eeprom::defaults(languageIndex, keyboardIndex);
    return board;
}
}

#endif
