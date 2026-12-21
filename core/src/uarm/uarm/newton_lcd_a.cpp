#include "newton_lcd_a.h"

bool NewtonLcdA::access(uint32_t offset, bool write, uint8_t& value) {
    if (squirt) return accessSquirt(offset, write, value);
    if (offset == 0x04 && !write) {
        value = (registers[0xb8 / 4] & 1) ? 2 : 0;
        return true;
    }
    if (offset == 0x38 && !write) {
        value = registers[0xb8 / 4];
        return true;
    }
    switch (offset) {
        case 0x80: case 0x88: case 0x8c: case 0x94: case 0x98: case 0x9c: case 0xa0: case 0xa4: case 0xac:
        case 0xb0: case 0xb4: case 0xb8: case 0xc0: case 0xc4: case 0xc8: case 0xcc:
        case 0xe0: case 0xe4: case 0xe8: case 0xec: case 0xf0: case 0xf4: case 0xf8: case 0xfc:
            break;
        default:
            return false;
    }
    auto& state = registers[offset / 4];
    if (!write) {
        value = state;
        return true;
    }
    state = value;
    const unsigned x = registers[0xc0 / 4] | (registers[0xc4 / 4] << 8);
    const unsigned y = registers[0xc8 / 4] | (registers[0xcc / 4] << 8);
    if (offset == 0x88) {
        // The two stream modes walk the panel in opposite directions.
        const unsigned row = rowOffset++;
        writePixels(value, x, registers[0x94 / 4] == 6 ? y - row : y + row);
    }
    if (offset == 0x80) {
        const unsigned count = registers[0x98 / 4] | (registers[0x9c / 4] << 8);
        for (unsigned i = 0; i < count && x + i * 8 < height; ++i) writePixels(value, x + i * 8, y);
    }
    if (offset >= 0xc0 && offset <= 0xcc) rowOffset = 0;
    return true;
}

void NewtonLcdA::writePixels(uint8_t value, unsigned x, unsigned y) {
    const auto mode = registers[0xa0 / 4];
    const bool maskWrite = registers[0x94 / 4] == 0x90 && mode != 0;
    if (y >= width) return;
    const unsigned column = width - 1 - y;
    for (unsigned bit = 0; bit < 8 && x + bit < height; ++bit) {
        const uint8_t sourceMask = uint8_t(0x80u >> bit);
        if (maskWrite && !(value & sourceMask)) continue;
        auto& dest = pixels[(x + bit) * (width / 8) + column / 8];
        const uint8_t mask = uint8_t(0x80u >> (column % 8));
        if (mode == 3) dest |= mask;
        else if (mode == 2) dest &= ~mask;
        else if (mode == 1) dest ^= mask;
        else if (value & sourceMask) dest |= mask;
        else dest &= ~mask;
    }
}

bool NewtonLcdA::accessSquirt(uint32_t offset, bool write, uint8_t& value) {
    if ((offset & 3) || offset >= 0x80) return false;
    if (!write && offset == 0) {
        value = 0x20;  // Reset complete, data port ready.
        return true;
    }
    auto& reg = registers[offset / 4];
    if (offset == (write ? 0x48 : 0x08)) {
        auto* pixel = rowOffset < frameBytes() ? &pixels[rowOffset] : nullptr;
        if (write) {
            if (pixel) *pixel = value;
            // The signed stride supports both linear fills and rotated blits.
            const uint8_t stride = registers[0x54 / 4];
            rowOffset = uint16_t(rowOffset + stride - (stride & 0x80 ? 256 : 0));
        } else {
            // Reading the port loads the byte for the next read.
            value = reg;
            reg = pixel ? *pixel : 0;
        }
        return true;
    }
    if (write) {
        if (offset < 0x44) return false;
        reg = value;
        if (offset == 0x4c || offset == 0x50)
            rowOffset = registers[0x50 / 4] | (registers[0x4c / 4] << 8);
    } else {
        value = offset < 0x40 ? registers[(offset + 0x40) / 4] : reg;
    }
    return true;
}
