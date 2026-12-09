#ifndef FROND_NETPAD_BOARD_H
#define FROND_NETPAD_BOARD_H

#include <algorithm>
#include <utility>

#include "revo_board.h"

namespace netpadBoard {
constexpr uint32_t flashBytes = 16u << 20;
constexpr uint32_t ramBytes = 16u << 20;
constexpr uint32_t originalHz = 206'438'400;
constexpr int width = 640, height = 240;
constexpr int touchMinX = -20, touchMaxX = 682;

constexpr unsigned keyIrq = 1, fpgaIrq = 10, speakerEnable = 11, penSelect = 13, penIrq = 14;
constexpr unsigned scl = 15, sda = 16, picBusy = 17;
constexpr unsigned fpgaInit = 23, fpgaDone = 24, fpgaProgram = 25;

inline std::string checkRom(const std::vector<uint8_t>& rom) {
    if (rom.size() != flashBytes) return "expected a 16 MiB netPad image";
    using revoBoard::word;
    if (word(rom, 0) != 0xea00003e || word(rom, 0xc) != 0x80 ||
        word(rom, 0x80) != 0x00ae2801 || word(rom, 0x8c) != revoBoard::romBase ||
        word(rom, 0x90) != 0x00b00000) return "invalid netPad 1.40(174) ROM header";
    return {};
}

inline WindermereOptions options(uint32_t ram = ramBytes, bool transflective = false, bool portrait = false) {
    WindermereOptions o;
    o.asic = WindermereOptions::Asic::sa1110;
    o.netPad = true;
    o.netPadTransflective = transflective;
    o.netPadPortrait = portrait;
    o.cpuModel = ArmCpuModel::sa1100;
    o.cpuid = sa1110CpuId;
    o.romChipBytes = flashBytes;
    o.ramBytes = ram;
    o.ramBankBytes = ramBytes;
    return o;
}

// Exyin's uncalibrated affine transform at 0x500a8c68 and 0x500a8e9c.
inline unsigned touchAxis(int pixel, int scale, int shift) {
    const int inverse = ((pixel * 65536 + shift) + scale - 1) / scale;
    return 4095 - std::clamp(inverse, 122, 3973);
}

inline std::pair<int, int> landscapePoint(int x, int y, bool portrait) {
    return portrait ? std::make_pair(width - 1 - std::clamp(y, width - 1 - touchMaxX, width - 1 - touchMinX), x) : std::make_pair(x, y);
}

inline void touchReading(int x, int y, unsigned& rawX, unsigned& rawY) {
    rawX = touchAxis(std::clamp(x, touchMinX, touchMaxX), 0x2e4f, 0x2aca4b);
    rawY = touchAxis(std::clamp(y, -20, 239), 0x14f2, 0x2b0e21);
}
}

#endif
