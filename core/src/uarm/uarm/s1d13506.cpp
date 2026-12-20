#include "s1d13506.h"

#include "machine_state_archive.h"

#include <algorithm>

namespace {
// The Jornada panel is driven at a nominal 60 Hz.
constexpr uint64_t periodNs = 1'000'000'000 / 60;
constexpr uint64_t sleepDelayNs = 128 * periodNs, lcdOffDelayNs = 65 * periodNs;
constexpr unsigned lcdFormat = 0x40, powerConfig = 0x1f0, powerStatus = 0x1f1, displayMode = 0x1fc;
constexpr unsigned blitControl = 0x100;

uint16_t raster(unsigned rop, uint16_t s, uint16_t d) {
    uint16_t result = 0;
    if (rop & 1) result |= ~s & ~d;
    if (rop & 2) result |= ~s & d;
    if (rop & 4) result |= s & ~d;
    if (rop & 8) result |= s & d;
    return result;
}
}

S1d13506::S1d13506() : memory(memoryBytes) { reset(true); }

void S1d13506::reset(bool clearMemory) {
    registers.fill(0);
    registers[0] = 0x11; // S1D13506 product and revision code.
    palette.fill({});
    lutWrite.fill(0);
    lutChannel = 0;
    blit = {};
    frameNs = powerDownNs = 0;
    cursorX = cursorY = nextCursorX = nextCursorY = cursorStart = 0;
    cursorPending = false;
    if (clearMemory) std::fill(memory.begin(), memory.end(), 0);
}

bool S1d13506::access(uint32_t offset, unsigned bytes, bool write, uint32_t& value) {
    if (bytes != 1 && bytes != 2 && bytes != 4) return false;
    const uint64_t end = uint64_t(offset) + bytes;
    if (offset >= memoryBase && end <= memoryBase + memoryBytes) {
        const unsigned address = offset - memoryBase;
        if (!write) value = 0;
        for (unsigned i = 0; i < bytes; ++i) {
            if (write) memory[address + i] = uint8_t(value >> (8 * i));
            else value |= uint32_t(memory[address + i]) << (8 * i);
        }
        return true;
    }
    if (offset >= dataPort && end <= memoryBase && !(offset & 1) && bytes >= 2) {
        if (!write) value = 0;
        for (unsigned i = 0; i < bytes; i += 2) {
            if (write) writeData(uint16_t(value >> (8 * i)));
            else value |= uint32_t(readData()) << (8 * i);
        }
        return true;
    }
    if (end > registers.size()) return false;
    if (!write) value = 0;
    for (unsigned i = 0; i < bytes; ++i) {
        if (write) writeReg(offset + i, uint8_t(value >> (8 * i)));
        else value |= uint32_t(readReg(offset + i)) << (8 * i);
    }
    // A word write can set control and format together.
    if (write && offset <= blitControl && end > blitControl && (value >> (8 * (blitControl - offset)) & 0x80)) {
        startBlit();
    }
    return true;
}

uint32_t S1d13506::reg(unsigned offset, unsigned bytes) const {
    uint32_t data = 0;
    for (unsigned i = 0; i < bytes; ++i) data |= uint32_t(registers[offset + i]) << (8 * i);
    return data;
}

uint8_t S1d13506::readReg(unsigned offset) {
    if (offset == blitControl) {
        const unsigned ready = blit.active && blit.op == 1 ? wordsRemaining() : 0;
        return registers[offset] | (blit.active ? 0x80 : 0) |
               (ready ? 0x40 : 0) | (ready >= 7 ? 0x20 : 0) | (ready >= 15 ? 0x10 : 0);
    }
    if (offset == 0x3a) return registers[offset] | (frameNs >= displayTime() ? 0x80 : 0);
    if (offset == powerStatus) {
        return (registers[powerConfig] & 1 ? 1 : 0) |
               ((!powerDownNs && (!(registers[displayMode] & 1) || (registers[powerConfig] & 1))) ? 2 : 0);
    }
    if (offset == 0x1e4) {
        const uint8_t data = palette[registers[0x1e2]][lutChannel];
        if (++lutChannel == 3) {
            lutChannel = 0;
            ++registers[0x1e2];
        }
        return data;
    }
    return registers[offset];
}

void S1d13506::writeReg(unsigned offset, uint8_t data) {
    switch (offset) {
        case 0:
        case powerStatus:
            return;
        case blitControl:
            data &= 3;
            break;
        case 0x3a:
            data &= 0x3f;
            break;
        case 0x71:
            cursorPending = true;
            break;
        case 0x75:
            nextCursorX = uint16_t(reg(0x72, 2));
            nextCursorY = uint16_t(unsigned(data) << 8 | registers[0x74]);
            cursorPending = true;
            break;
        case 0x1e2:
            lutChannel = 0;
            break;
        case 0x1e4:
            lutWrite[lutChannel] = data & 0xf0;
            if (++lutChannel == 3) {
                lutChannel = 0;
                if ((registers[0x1e0] & 3) < 2) palette[registers[0x1e2]] = lutWrite;
                ++registers[0x1e2];
            }
            return;
        case powerConfig:
            if ((data ^ registers[offset]) & 1) {
                powerDownNs = (data & 1) && (registers[displayMode] & 1) ? sleepDelayNs : 0;
            }
            break;
        case displayMode:
            if ((data ^ registers[offset]) & 1) {
                powerDownNs = (data & 1) ? 0 : lcdOffDelayNs;
                if (data & 1) frameNs = 0;
            }
            break;
    }
    registers[offset] = data;
}

void S1d13506::advance(uint64_t ns) {
    if (registers[displayMode] & 1 || powerDownNs) {
        if (cursorPending) {
            const uint64_t blank = displayTime();
            const uint64_t untilBlank = frameNs < blank ? blank - frameNs : periodNs - frameNs + blank;
            if (ns >= untilBlank) {
                cursorX = nextCursorX;
                cursorY = nextCursorY;
                cursorStart = registers[0x71];
                cursorPending = false;
            }
        }
        frameNs += ns;
        if (frameNs >= periodNs) frameNs %= periodNs;
    }
    powerDownNs -= std::min(ns, powerDownNs);
}

unsigned S1d13506::visibleLines() const { return (reg(0x38, 2) & 0x3ff) + 1; }
unsigned S1d13506::blankLines() const { return unsigned(registers[0x3a]) + 1; }

uint64_t S1d13506::displayTime() const {
    return periodNs * visibleLines() / (visibleLines() + blankLines());
}

uint16_t S1d13506::pixel(uint32_t address, unsigned bytes) const {
    uint16_t colour = memory[address & (memoryBytes - 1)];
    if (bytes == 2) colour |= uint16_t(memory[(address + 1) & (memoryBytes - 1)]) << 8;
    return colour;
}

void S1d13506::setPixel(uint32_t address, unsigned bytes, uint16_t colour) {
    memory[address & (memoryBytes - 1)] = uint8_t(colour);
    if (bytes == 2) memory[(address + 1) & (memoryBytes - 1)] = uint8_t(colour >> 8);
}

uint16_t S1d13506::cursorPixel(unsigned x, unsigned y, uint16_t background) const {
    const unsigned mode = registers[0x70] & 3;
    if (!mode || mode == 3) return background;
    unsigned pitch = 2 * ((registers[0x32] & 0x7f) + 1);
    if (mode == 1) {
        const auto position = [](unsigned raw) {
            return int(raw & 0x3ff) * ((raw & 0x8000) ? -1 : 1);
        };
        const int column = int(x) - position(cursorX), line = int(y) - position(cursorY);
        if (column < 0 || column >= 64 || line < 0 || line >= 64) return background;
        x = unsigned(column);
        y = unsigned(line);
        pitch = 16;
    }
    const unsigned base = memoryBytes - (cursorStart ? cursorStart * 8192u : 1024u);
    const unsigned code = pixel(base + y * pitch + x / 4, 1) >> (6 - 2 * (x & 3)) & 3;
    if (code == 2) return background;
    if (code == 3) return uint16_t(~background);
    const unsigned cs = code ? 0x7a : 0x76;
    return uint16_t((registers[cs + 2] & 31) << 11 | (registers[cs + 1] & 63) << 5 | (registers[cs] & 31));
}

void S1d13506::frame(std::vector<uint16_t>& rgb565) const {
    rgb565.assign(width * height, 0);
    const unsigned format = registers[lcdFormat] & 7;
    if (!(registers[displayMode] & 1) || (registers[powerConfig] & 1) || (registers[lcdFormat] & 0x80) ||
        format < 2 || format > 5) return;

    const unsigned columns = std::min(width, ((registers[0x32] & 0x7fu) + 1) * 8);
    const unsigned rows = std::min(height, visibleLines());
    const uint32_t start = (reg(0x42, 3) & 0xfffff) * 2;
    const unsigned stride = (reg(0x46, 2) & 0x7ff) * 2;
    const unsigned pan = registers[0x48] & (format == 2 ? 3 : format == 3 ? 1 : 0);
    for (unsigned y = 0; y < rows; ++y) {
        const uint32_t line = start + y * stride;
        for (unsigned x = 0; x < columns; ++x) {
            const unsigned sourceX = x + pan;
            uint16_t colour = 0;
            if (format >= 4) {
                colour = pixel(line + sourceX * 2, 2);
                if (format == 4) colour = uint16_t((colour & 0x7fe0) << 1 | (colour & 0x200) >> 4 | (colour & 31));
            } else {
                const unsigned byte = pixel(line + (format == 2 ? sourceX / 2 : sourceX), 1);
                const unsigned index = format == 2 ? (byte >> ((sourceX & 1) ? 0 : 4)) & 15 : byte;
                const auto& p = palette[index];
                colour = uint16_t(((p[0] >> 3 | p[0] >> 7) << 11) |
                                  ((p[1] >> 2 | p[1] >> 6) << 5) | (p[2] >> 3 | p[2] >> 7));
            }
            rgb565[y * width + x] = cursorPixel(x, y, colour);
        }
    }
}

uint32_t S1d13506::blitAddress(bool source) const {
    const unsigned pitch = blit.control & (source ? 1 : 2) ? blit.width * blit.pixelBytes : blit.pitch;
    const unsigned offset = blit.y * pitch + blit.x * blit.pixelBytes;
    const uint32_t base = source ? blit.src : blit.dst;
    return blit.op == 3 ? base - offset : base + offset;
}

void S1d13506::stepPixel() {
    if (++blit.x == blit.width) {
        blit.x = 0;
        if (++blit.y == blit.height) blit.active = false;
    }
}

void S1d13506::emit(uint16_t source) {
    const uint32_t dest = blitAddress(false);
    switch (blit.op) {
        case 0: case 2: case 3: case 6:
            source = raster(blit.rop, source, pixel(dest, blit.pixelBytes));
            break;
        case 4: case 5: case 7:
            if (source == blit.bg) return;
            break;
    }
    setPixel(dest, blit.pixelBytes, source);
}

void S1d13506::expand(bool bit) {
    if (bit || !(blit.op & 1)) emit(bit ? blit.fg : blit.bg);
}

void S1d13506::startBlit() {
    const unsigned pixelBytes = (registers[0x101] & 1) + 1;
    const unsigned mask = pixelBytes == 2 ? 0xffff : 0xff;
    blit = {unsigned(registers[0x103] & 15), registers[blitControl], pixelBytes, unsigned(registers[0x102] & 15),
            (reg(0x110, 2) & 0x3ff) + 1, (reg(0x112, 2) & 0x3ff) + 1, (reg(0x10c, 2) & 0x7ff) * 2,
            reg(0x104, 3) & 0x1fffff, reg(0x108, 3) & 0x1fffff,
            uint16_t(reg(0x114, 2) & mask), uint16_t(reg(0x118, 2) & mask), 0, 0, true};
    if (blit.op > 12) {
        blit.active = false;
        return;
    }
    if (blit.op <= 1 || blit.op == 4 || blit.op == 8 || blit.op == 9) return;
    const unsigned patternPitch = 8 * pixelBytes;
    const unsigned patternBase = blit.src & ~(patternPitch * 8 - 1);
    const unsigned patternX = (blit.src / pixelBytes) & 7, patternY = (blit.src / patternPitch) & 7;
    while (blit.active) {
        switch (blit.op) {
            case 6: case 7: {
                const unsigned x = (patternX + blit.x) & 7, y = (patternY + blit.y) & 7;
                emit(pixel(patternBase + y * patternPitch + x * pixelBytes, pixelBytes));
                break;
            }
            case 10: case 11: {
                const unsigned pitch = blit.control & 1 ? (blit.width + 7) / 8 : blit.pitch;
                expand(pixel(blit.src + blit.y * pitch + blit.x / 8, 1) & (0x80 >> (blit.x & 7)));
                break;
            }
            case 12:
                emit(blit.fg);
                break;
            default:
                emit(pixel(blitAddress(true), pixelBytes));
                break;
        }
        stepPixel();
    }
}

unsigned S1d13506::hostPhase() const {
    return blit.pixelBytes == 1 ? (blit.op == 1 ? blit.dst : blit.src) & 1 : 0;
}

unsigned S1d13506::wordsRemaining() const {
    const unsigned pixelsPerWord = 2 / blit.pixelBytes;
    const unsigned wordsPerLine = (hostPhase() + blit.width + pixelsPerWord - 1) / pixelsPerWord;
    return (blit.height - blit.y) * wordsPerLine - (blit.x ? (hostPhase() + blit.x) / pixelsPerWord : 0);
}

void S1d13506::writeData(uint16_t data) {
    if (!blit.active) return;
    if (blit.op == 0 || blit.op == 4) {
        const unsigned start = blit.x ? 0 : hostPhase();
        const unsigned line = blit.y;
        for (unsigned byte = start; byte < 2 && blit.active && line == blit.y; byte += blit.pixelBytes) {
            emit(blit.pixelBytes == 2 ? data : uint8_t(data >> (8 * byte)));
            stepPixel();
        }
    } else if (blit.op == 8 || blit.op == 9) {
        const unsigned start = blit.x ? 0 : (blit.src & 1) * 8 + 7 - (blit.rop & 7);
        const unsigned line = blit.y;
        for (unsigned bit = start; bit < 16 && blit.active && line == blit.y; ++bit) {
            expand(data & (0x80u << (bit & 8) >> (bit & 7)));
            stepPixel();
        }
    }
}

uint16_t S1d13506::readData() {
    if (!blit.active || blit.op != 1) return 0;
    uint16_t data = 0;
    const unsigned start = blit.x ? 0 : hostPhase();
    const unsigned line = blit.y;
    for (unsigned byte = start; byte < 2 && blit.active && line == blit.y; byte += blit.pixelBytes) {
        data |= uint16_t(pixel(blitAddress(true), blit.pixelBytes) << (8 * byte));
        stepPixel();
    }
    return data;
}

template <class A> void S1d13506::visitState(A& a) {
    a.DoBuffer(registers.data(), registers.size());
    for (auto& colour : palette) a.DoBuffer(colour.data(), colour.size());
    a.DoBuffer(lutWrite.data(), lutWrite.size()).Do32(lutChannel).DoBuffer(memory.data(), memory.size());
    a.Do32(blit.op).Do32(blit.control).Do32(blit.pixelBytes).Do32(blit.rop)
        .Do32(blit.width).Do32(blit.height).Do32(blit.pitch).Do32(blit.src).Do32(blit.dst)
        .Do16(blit.bg).Do16(blit.fg).Do32(blit.x).Do32(blit.y).DoBool(blit.active);
    a.Do64(frameNs).Do64(powerDownNs).Do16(cursorX).Do16(cursorY).Do16(nextCursorX).Do16(nextCursorY)
        .Do8(cursorStart).DoBool(cursorPending);
    a.Require(lutChannel < 3 && frameNs < periodNs && powerDownNs <= sleepDelayNs, "Epson panel state");
    a.Require(!blit.active || ((blit.op <= 1 || blit.op == 4 || blit.op == 8 || blit.op == 9) &&
        (blit.pixelBytes == 1 || blit.pixelBytes == 2) && blit.x < blit.width && blit.y < blit.height &&
        blit.width <= 1024 && blit.height <= 1024 && blit.rop < 16 && blit.control < 4), "Epson BitBLT state");
}

void S1d13506::state(StateWriter& a) { visitState(a); }
void S1d13506::state(StateReader& a) { visitState(a); }
