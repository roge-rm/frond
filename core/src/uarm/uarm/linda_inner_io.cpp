#include "linda_inner_io.h"

#include <algorithm>
#include <utility>

namespace {
constexpr unsigned keyPress = 39;
constexpr unsigned keyDepress = 40;
constexpr unsigned keyColumn9 = 41;
constexpr unsigned lcdMatch = 45;
constexpr uint32_t lcdControl = 0x40;
constexpr uint32_t lcdStatus = 0x44;
constexpr uint32_t lcdComplete = 0x41;
constexpr uint32_t ramBase = 0x03000000;
constexpr uint32_t paletteBytes = 0x20;
constexpr uint16_t rowMask = 0x3ff;

// Symbian's key codes in column and row order. Zero denotes an unused inner key.
constexpr std::array<uint8_t, 100> scanCodes = {
    0, 0, 0, 0xa5, 0xa7, 0, 0, 0x05, 0x9f, 0x7b,
    0, 0, 0, 0xa4, 0xa6, 0, 0x5a, 0x12, 0x43, 0x42,
    0, 0, 0, 0, 0, 0, 0x18, 0x4e, 0x4d, 0x79,
    0, 0, 0, 0, 0, 0x94, 0x10, 0x0f, 0x11, 0x0e,
    0, 0, 0, 0, 0, 0x3a, 0x2b, 0x01, 0x7a, 0x03,
    0x04, 0xb4, 0xb5, 0xb6, 0xb7, 0xb9, 0xba, 0xbb, 0, 0,
    0, 0x16, 0x56, 0x58, 0x36, 0xb8, 0, 0, 0, 0,
    0x31, 0x32, 0x33, 0x34, 0x35, 0x37, 0x38, 0x39, 0x30, 0x50,
    0x02, 0x51, 0x57, 0x45, 0x52, 0x54, 0x59, 0x55, 0x49, 0x4f,
    0x1a, 0x41, 0x53, 0x44, 0x46, 0x47, 0x48, 0x4a, 0x4b, 0x4c,
};

uint32_t merge(uint32_t previous, uint32_t value, uint32_t mask) {
    return (previous & ~mask) | (value & mask);
}
}  // namespace

LindaInnerIo::LindaInnerIo(uint32_t cpuHz, Interrupt signal)
    // The LCD pixel clock source is unknown. Use a nominal 60 Hz guest refresh.
    : interrupt(std::move(signal)), frameClocks(std::max(1u, cpuHz / 60)) {
    lcd[(lcdStatus - 0x20) / 4] = 1;
}

uint32_t LindaInnerIo::readLcd(unsigned offset) const {
    if (offset < 0x20 || offset > 0x58 || (offset & 3)) return 0;
    return lcd[(offset - 0x20) / 4];
}

void LindaInnerIo::writeLcd(unsigned offset, uint32_t value, uint32_t mask) {
    if (offset < 0x20 || offset > 0x58 || (offset & 3)) return;
    auto& entry = lcd[(offset - 0x20) / 4];
    auto& status = lcd[(lcdStatus - 0x20) / 4];
    if (offset == lcdStatus) {
        status &= value | ~mask;
        if (!(status & lcdComplete)) interrupt(lcdMatch, false);
        return;
    }
    const uint32_t previous = entry;
    entry = merge(entry, value, mask);
    if (offset == lcdControl && ((previous ^ entry) & 1)) {
        const bool enabled = entry & 1;
        nextFrame = enabled ? clocks + frameClocks : UINT64_MAX;
        status = enabled ? 0 : 1;
        interrupt(lcdMatch, false);
    }
}

void LindaInnerIo::advance(uint64_t now) {
    clocks = now;
    if (nextFrame == UINT64_MAX || now < nextFrame) return;
    nextFrame = now + frameClocks - ((now - nextFrame) % frameClocks);
    lcd[(lcdStatus - 0x20) / 4] |= lcdComplete;
    interrupt(lcdMatch, true);
}

bool LindaInnerIo::copyFrame(const uint8_t* ram, size_t size, Frame& output) const {
    const uint32_t start = readLcd(0x20);
    const uint32_t end = readLcd(0x24);
    constexpr size_t bytes = paletteBytes + 2 * pixelCount;
    if (!ram || !(readLcd(lcdControl) & 1) || start < ramBase || end < start ||
        (start & 1) || (end & 1) || uint64_t(end - start) + 2 < bytes ||
        uint64_t(end - ramBase) + 2 > size)
        return false;
    const uint8_t* pixel = ram + (start - ramBase) + paletteBytes;
    for (auto& colour : output) {
        const unsigned rgb = unsigned(pixel[0]) | unsigned(pixel[1]) << 8;
        const unsigned r = (rgb >> 8) & 15, g = (rgb >> 4) & 15, b = rgb & 15;
        colour = uint16_t((r * 31 / 15 << 11) | (g * 63 / 15 << 5) | (b * 31 / 15));
        pixel += 2;
    }
    return true;
}

uint16_t LindaInnerIo::activeRows() const {
    uint16_t rows = 0;
    const uint32_t columns = keyboard[0x20 / 4] | keyboard[0x24 / 4];
    for (unsigned column = 0; column < heldKeys.size(); ++column) {
        if (!(columns & (1u << column))) rows |= heldKeys[column];
    }
    return rows;
}

uint32_t LindaInnerIo::readKeys(unsigned offset) const {
    if (offset > 0x28 || (offset & 3)) return 0;
    if (offset == 4) return rowMask & ~activeRows();
    if (offset == 0x1c) return column9Changed;
    return keyboard[offset / 4];
}

void LindaInnerIo::writeKeys(unsigned offset, uint32_t value, uint32_t mask) {
    if (offset > 0x28 || (offset & 3) || offset == 4) return;
    auto& entry = keyboard[offset / 4];
    entry = merge(entry, value, mask);
    // Pending row changes are cleared by writing back the row bits.
    switch (offset) {
        case 0x14: releaseRows &= ~(value & mask); break;
        case 0x18: pressRows &= ~(value & mask); break;
        case 0x28: column9Changed = false; break;
        default: return;
    }
    updateKeyInterrupts();
}

bool LindaInnerIo::setKey(unsigned column, unsigned row, bool pressed) {
    if (column >= heldKeys.size() || row >= 10) return false;
    const uint16_t bit = uint16_t(1u << row);
    auto& held = heldKeys[column];
    if (bool(held & bit) == pressed) return true;
    const uint16_t oldRows = activeRows();
    if (pressed) held |= bit;
    else held &= ~bit;
    const uint16_t newRows = activeRows();
    const uint16_t pressedRows = newRows & ~oldRows;
    const uint16_t releasedRows = oldRows & ~newRows;
    pressRows = (pressRows & ~releasedRows) | pressedRows;
    releaseRows = (releaseRows & ~pressedRows) | releasedRows;
    if (column == 9) column9Changed = true;
    updateKeyInterrupts();
    return true;
}

bool LindaInnerIo::setScanCode(uint8_t code, bool pressed) {
    if (!code) return false;
    const auto cell = std::find(scanCodes.begin(), scanCodes.end(), code);
    if (cell == scanCodes.end()) return false;
    const unsigned index = unsigned(cell - scanCodes.begin());
    return setKey(index / 10, index % 10, pressed);
}

void LindaInnerIo::updateKeyInterrupts() {
    interrupt(keyPress, pressRows != 0);
    interrupt(keyDepress, releaseRows != 0);
    interrupt(keyColumn9, column9Changed);
}
