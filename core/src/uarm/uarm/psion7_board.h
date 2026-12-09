#ifndef FROND_PSION7_BOARD_H
#define FROND_PSION7_BOARD_H

#include <algorithm>

#include "revo_board.h"
#include "revo_power.h"

namespace psion7Board {
constexpr uint32_t imageBytes = 12u << 20;
constexpr uint32_t flashBytes = 16u << 20;
constexpr uint32_t ramBytes = 16u << 20;
constexpr uint32_t netBookFlashBytes = 2u << 20;
constexpr uint32_t netBookRamBytes = 32u << 20;
// A standalone ADS7843 conversion takes 24 clocks. The netBook divisor of four is assumed.
constexpr uint64_t netBookAdcConversionNs = (24 * 1'000'000'000ull + 921'599) / 921'600;
constexpr uint32_t romHeaderOffset = imageBytes - 0x80;

inline constexpr int width = 640, height = 480, panelWidth = 783, panelLeft = -81;

// Invert Exyin's LCD-relative factory calibration with the default EEPROM trims.
inline void touchReading(int x, int y, unsigned& rawX, unsigned& rawY) {
    const int panelX = std::clamp(x, panelLeft, panelLeft + panelWidth - 1);
    const int panelY = std::clamp(y, 0, height - 1);
    constexpr int xScale = 13528, yScale = 8924;
    rawX = std::min(4095, (panelX * 65536 + 5684764 + xScale - 1) / xScale);
    rawY = std::min(4095, (panelY * 65536 + 1868548 + yScale - 1) / yScale);
}

inline std::string checkRom(const std::vector<uint8_t>& rom) {
    if (rom.size() != imageBytes && rom.size() != flashBytes) return "expected a 12 or 16 MiB Series 7 image";
    using revoBoard::word;
    if (word(rom, 0) != 0xea00003e || word(rom, 0xc) != romHeaderOffset)
        return "missing Series 7 reset branch or ROM header pointer";
    if (word(rom, romHeaderOffset + 12) != revoBoard::romBase ||
        word(rom, romHeaderOffset + 16) != imageBytes) return "invalid Series 7 ROM header";
    return {};
}

inline revoPower::Inputs powerInputs(const BatteryPower& battery) {
    revoPower::Inputs in;
    in.mains = battery.ExternalPower();
    in.charger = battery.ChargeInProgress();
    in.chargeLight = in.charger;
    in.batteryLow = !in.mains && battery.Percent() == 0;
    // A nominal 9–12.6 V pack. EKern converts the raw count with (count + 1) * 1000 / 207.
    const unsigned mv = 9000 + 36 * battery.Percent();
    in.battery = battery.Percent() == 100 ? 3100 : (mv * 207 + 999) / 1000 - 1;
    in.reference = 3100;
    return in;
}

inline WindermereOptions options(uint32_t ram = ramBytes) {
    WindermereOptions o;
    o.asic = WindermereOptions::Asic::sa1100;
    o.thera = true;
    o.cpuModel = ArmCpuModel::sa1100;
    o.cpuid = sa1100CpuId;
    o.romChipBytes = flashBytes;
    o.ramBytes = ram;
    if (ram == 2 * ramBytes) o.ramBankBytes = ramBytes;
    o.eeprom = revoEeprom::theraContents("Series 7");
    o.adc[revoPower::batteryChannel] = o.adc[revoPower::referenceChannel] = 3100;
    return o;
}

inline WindermereOptions netBookOptions(uint32_t ram = netBookRamBytes) {
    auto o = options(ram);
    o.netBook = true;
    o.romChipBytes = netBookFlashBytes;
    o.ramBankBytes = ramBytes;
    o.eeprom = revoEeprom::theraContents("netBook");
    return o;
}
}

#endif
