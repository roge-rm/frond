#ifndef FROND_GEOFOX_BOARD_H
#define FROND_GEOFOX_BOARD_H

#include "revo_board.h"

namespace geofoxBoard {
constexpr int width = 640, height = 320;
constexpr uint32_t defaultRam = 16u << 20;

inline revoPower::Inputs powerInputs(const BatteryPower& battery) {
    revoPower::Inputs in{};
    in.mains = battery.ExternalPower();
    in.batteryLow = !in.mains && battery.Percent() == 0;
    return in;
}

inline WindermereOptions options(bool usKeyboard = false, uint32_t ram = defaultRam) {
    WindermereOptions board;
    board.asic = WindermereOptions::Asic::eigerGeofox;
    board.cpuModel = ArmCpuModel::arm7100;
    board.cpuid = arm7100CpuId;
    board.romChipBytes = 4u << 20;
    board.ramBytes = ram;
    board.pinLevels[WinGpio::d] = 0;
    board.keepClockOnColdStart = false;
    auto& words = board.series5Eeprom.words;
    words[2] = words[3] = usKeyboard;
    words[12] = 0xbeef;
    words[13] = 0xdead;
    words[15] = (0xbe ^ 0xef ^ 0xde ^ 0xad ^ 0x42) << 8;
    return board;
}
}

#endif
