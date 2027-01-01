#include "linda_cmt.h"

#include <algorithm>

namespace {
constexpr uint64_t coreHz = 52'000'000;
constexpr uint64_t slowClockHz = 32768;

uint64_t ticks(uint64_t clocks, uint64_t hz) {
    return clocks / coreHz * hz + (clocks % coreHz) * hz / coreHz;
}

uint32_t ticksToCompare(uint64_t previous, uint16_t compare) {
    // The compare repeats when the free-running 16-bit counter wraps.
    const auto distance = uint16_t(compare - uint16_t(previous));
    return distance ? distance : 0x10000;
}
}  // namespace

void LindaCmt::advance(uint64_t clocks) {
    if (serialResetExpires && clocks >= serialResetExpires) {
        registers[0x60 / 4] &= ~0x80u;
        serialResetExpires = 0;
    }
    const auto previous = ticks(lastCompareClocks, slowClockHz);
    const auto now = ticks(clocks, slowClockHz);
    const auto nosCompare = uint16_t(registers[0x18 / 4] << 8 | registers[0x1c / 4]);
    const auto progCompare = uint16_t(registers[0x48 / 4] << 8 | registers[0x4c / 4]);
    if (now - previous >= ticksToCompare(previous, nosCompare)) registers[0x20 / 4] |= 0x20;
    if (now / 2 - previous / 2 >= ticksToCompare(previous / 2, progCompare)) registers[0x20 / 4] |= 0x10;
    lastCompareClocks = clocks;
}

uint64_t LindaCmt::nextEvent() const {
    const auto now = ticks(lastCompareClocks, slowClockHz);
    const auto nosCompare = uint16_t(registers[0x18 / 4] << 8 | registers[0x1c / 4]);
    const auto progCompare = uint16_t(registers[0x48 / 4] << 8 | registers[0x4c / 4]);
    // The programmable counter advances on even ticks of the NOS counter.
    const auto nos = now + ticksToCompare(now, nosCompare);
    const auto prog = 2 * (now / 2 + ticksToCompare(now / 2, progCompare));
    const auto next = std::min(nos, prog);
    const auto deadline = next / slowClockHz * coreHz +
                          (next % slowClockHz * coreHz + slowClockHz - 1) / slowClockHz;
    return serialResetExpires ? std::min(deadline, serialResetExpires) : deadline;
}

uint32_t LindaCmt::read(uint32_t offset, uint64_t clocks) {
    switch (offset) {
        case 0x04: return registers[offset / 4] | 1;
        case 0x10: return uint8_t(ticks(clocks, slowClockHz) >> 8);
        case 0x14: return uint8_t(ticks(clocks, slowClockHz));
        case 0x30: return softwareIrq ? 0x20 : 0;
        case 0x3c: return uint8_t(clocks / 4);
        case 0x40: return uint8_t(ticks(clocks, slowClockHz / 2) >> 8);
        case 0x44: return uint8_t(ticks(clocks, slowClockHz / 2));
        case 0x1b0:
            ccontReadReady = false;
            return ccontReply;
        case 0x1b4: return 3 | (ccontReadReady ? 4 : 0);
        default: return registers[offset / 4];
    }
}

void LindaCmt::write(uint32_t offset, uint32_t value, uint32_t mask, uint64_t clocks) {
    advance(clocks);
    auto& reg = registers[offset / 4];
    if (offset == 0x20 || offset == 0x24) {
        reg &= ~value;
        return;
    }
    reg = (reg & ~mask) | value;
    if (!(mask & 0xff)) return;

    const auto chipSelect = uint8_t(registers[0xb4 / 4]);
    switch (offset) {
        case 0x30:
            if (value & 0x40) softwareIrq = false;
            else if (value & 0x20) softwareIrq = true;
            break;
        case 0x60:
            // The serial start strobe clears on the 13 MHz peripheral clock.
            if (value & 0x80) serialResetExpires = clocks + 4;
            break;
        case 0xb0:
            if (chipSelect == 0x22) writeCcont(uint8_t(value), clocks);
            break;
        case 0xb4:
            ccontWriting = false;
            ccontReadReady = false;
            break;
        case 0xb8:
            if (chipSelect == 0x21) writeCoverData(uint8_t(value));
            break;
        case 0x1b8:
            if (chipSelect == 0x21) writeCoverCommand(uint8_t(value));
            break;
    }
}

void LindaCmt::writeCcont(uint8_t data, uint64_t clocks) {
    const uint64_t seconds = clocks / coreHz;
    if (ccontWriting) {
        ccontWriting = false;
        if (ccontRegister == 10) dayOffset = (data - seconds / 86400) & 0x3f;
        ccont[ccontRegister] = data;
        if (ccontRegister == 0 && (data & 8)) {
            const std::array<uint16_t, 8> inputs{0, 0, power.battery, power.batteryType,
                                                  power.temperature, power.chargerVoltage, 0,
                                                  power.chargerCurrent};
            adc = std::min<uint16_t>(inputs[(data >> 4) & 7], 1023);
            registers[0x24 / 4] |= 4;
        }
        return;
    }
    ccontRegister = data >> 3;
    if (!(data & 4)) {
        ccontWriting = true;
        return;
    }
    ccontReadReady = true;
    switch (ccontRegister) {
        case 2: ccontReply = uint8_t(adc); break;
        case 3: ccontReply = uint8_t(adc >> 8); break;
        // Logical clock registers 9..12 read at wire addresses 7..10.
        // Only the day counter has a corresponding clock write.
        case 7: ccontReply = 0x80 | (seconds % 60); break;
        case 8: ccontReply = (seconds / 60) % 60; break;
        case 9: ccontReply = (seconds / 3600) % 24; break;
        case 10: ccontReply = (dayOffset + seconds / 86400) & 0x3f; break;
        case 0x0e: ccontReply = 4; break;
        default: ccontReply = ccont[ccontRegister]; break;
    }
}

void LindaCmt::writeCoverCommand(uint8_t command) {
    if ((command & 0xf8) == 0x20) {
        displayFunction = command & 7;
    } else if (!(displayFunction & 1)) {
        if ((command & 0xf8) == 0x08)
            displayControl = command & 5;
        else if (command & 0x80)
            displayX = (command & 0x7f) % coverWidth;
        else if ((command & 0xf8) == 0x40)
            displayBank = (command & 7) % (coverHeight / 8);
    }
}

void LindaCmt::writeCoverData(uint8_t data) {
    displayRam[displayBank * coverWidth + displayX] = data;
    if (displayFunction & 2) {
        if (++displayBank == coverHeight / 8) {
            displayBank = 0;
            displayX = (displayX + 1) % coverWidth;
        }
    } else if (++displayX == coverWidth) {
        displayX = 0;
        displayBank = (displayBank + 1) % (coverHeight / 8);
    }
}

bool LindaCmt::copyCoverFrame(CoverFrame& output) const {
    if (!coverEnabled()) return false;
    // Each LCD bank holds eight rows, with the top pixel in bit zero.
    for (unsigned y = 0; y < coverHeight; ++y) {
        for (unsigned x = 0; x < coverWidth; ++x) {
            const auto bits = displayRam[y / 8 * coverWidth + x];
            const bool pixel = (bits >> (y % 8)) & 1;
            const bool dark = displayControl == 1 || (pixel != (displayControl == 5));
            output[y * coverWidth + x] = dark ? 0 : 0xffff;
        }
    }
    return true;
}
