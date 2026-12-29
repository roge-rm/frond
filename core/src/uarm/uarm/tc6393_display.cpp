#include "tc6393_display.h"

#include <algorithm>
#include <cstring>

namespace {
constexpr unsigned linePitch = 0x608;
constexpr unsigned fifoCount = 0x616;
constexpr unsigned fifoStatus = 0x618;
constexpr unsigned fifoLow = 0x61c;
constexpr unsigned fifoHigh = 0x61e;
constexpr unsigned fifoClear = 0x622;
constexpr unsigned displayPitch = 0x72a;
constexpr unsigned horizontalActive = 0x74c;
constexpr unsigned verticalTotal = 0x750;

uint16_t Raster(uint8_t rop, uint16_t pattern, uint16_t source, uint16_t destination) {
    switch (rop) {
        case 0x00: return 0;
        case 0x55: return ~destination;
        case 0xaa: return destination;
        case 0xcc: return source;
        case 0xf0: return pattern;
        case 0xff: return 0xffff;
        default: break;
    }
    uint16_t result = 0;
    for (unsigned i = 0; i < 8; ++i) {
        if (!(rop & (1u << i))) continue;
        result |= (i & 4 ? pattern : ~pattern) & (i & 2 ? source : ~source) &
                  (i & 1 ? destination : ~destination);
    }
    return result;
}
}

void Tc6393Display::Reset() {
    registers.fill(0);
    std::fill(vram.begin(), vram.end(), 0);
    destination = source = columns = rows = 0;
    colour = 0;
    rop = 0xcc;
    ResetPendingFrame();
    SetFramebufferDirty();
}

bool Tc6393Display::Access(uint32_t offset, uint_fast8_t size, bool write, void* data,
                           uint64_t nowNs) {
    if (!size) return false;
    if (offset >= vramBase && offset < vramBase + vramSize) {
        const unsigned address = offset - vramBase;
        if (size > vramSize - address) return false;
        if (write) {
            std::memcpy(vram.data() + address, data, size);
            MarkVram(address, size);
        } else {
            std::memcpy(data, vram.data() + address, size);
        }
        return true;
    }
    if (offset < configBase || offset >= 0x800 || size > 0x800 - offset ||
        (size != 1 && size != 2 && size != 4) || (size > 1 && (offset & 1)))
        return false;

    auto* bytes = static_cast<uint8_t*>(data);
    if (size == 1) {
        const unsigned shift = (offset & 1) * 8;
        if (write) WriteRegister(offset & ~1u, unsigned(*bytes) << shift, 0xffu << shift);
        else *bytes = ReadRegister(offset & ~1u, nowNs) >> shift;
        return true;
    }
    // A word containing both FIFO halves latches the high half before submitting.
    for (unsigned end = size; end != 0; end -= 2) {
        const unsigned i = end - 2;
        if (write) {
            WriteRegister(offset + i, bytes[i] | unsigned(bytes[i + 1]) << 8, 0xffff);
        } else {
            const uint16_t value = ReadRegister(offset + i, nowNs);
            bytes[i] = value;
            bytes[i + 1] = value >> 8;
        }
    }
    return true;
}

bool Tc6393Display::SmallMode() const {
    const unsigned active = Reg(horizontalActive);
    return active ? active == width / 2 : Reg(linePitch) == width;
}

unsigned Tc6393Display::DisplayPitch() const {
    const unsigned minimum = SmallMode() ? width : width * 2;
    const unsigned pitch = Reg(displayPitch);
    return pitch >= minimum && pitch * DisplayHeight() <= vramSize ? pitch : minimum;
}

bool Tc6393Display::LineSync(uint64_t nowNs) const {
    constexpr uint64_t frameNs = 16'666'667;
    const unsigned total = Reg(verticalTotal) & 0x3ff;
    const unsigned scanLines = total ? total + 1 : DisplayHeight() + 16;
    // GPIO27 carries the pulse at the start of the panel line.
    return ((nowNs % frameNs) * scanLines) % frameNs < frameNs / 8;
}

uint16_t Tc6393Display::ReadRegister(unsigned offset, uint64_t nowNs) const {
    if (offset == fifoCount || offset == fifoStatus) return 0;
    if (offset == scanLine) {
        const unsigned total = Reg(verticalTotal) & 0x3ff;
        const unsigned scanLines = total ? total + 1 : DisplayHeight() + 16;
        constexpr uint64_t frameNs = 16'666'667;
        return (nowNs % frameNs) * scanLines / frameNs;
    }
    return Reg(offset);
}

void Tc6393Display::WriteRegister(unsigned offset, uint16_t value, uint16_t mask) {
    if (offset == fifoCount || offset == fifoStatus || offset == scanLine) return;
    const uint16_t previous = Reg(offset);
    Reg(offset) = (previous & ~mask) | (value & mask);
    if (offset == fifoLow && (mask & 0xff00)) {
        Execute(uint32_t(Reg(fifoHigh)) << 16 | Reg(fifoLow));
    } else if (offset == fifoClear && (value & mask & 1)) {
        Reg(fifoLow) = Reg(fifoHigh) = 0;
        Reg(fifoClear) = 0;
    } else if ((offset == displayControl || offset == linePitch ||
                offset == displayPitch || offset == horizontalActive) && Reg(offset) != previous) {
        SetFramebufferDirty();
    }
}

void Tc6393Display::Execute(uint32_t command) {
    constexpr unsigned dimensionMask = 0x3ff;
    switch (command >> 24) {
        case 0x09: rop = command; break;
        case 0x0b: colour = command; break;
        case 0x0c: destination = command & vramMask & ~1u; break;
        case 0x0d: source = command & vramMask & ~1u; break;
        case 0x0e: columns = (command & dimensionMask) + 1; break;
        case 0x0f: rows = (command & dimensionMask) + 1; break;
        case 0x21: Draw(true, command); break;
        case 0x23: Draw(false, command); break;
        default: break;
    }
}

void Tc6393Display::Draw(bool copy, uint32_t flags) {
    const int pitch = Reg(linePitch) ? Reg(linePitch) : DisplayPitch();
    const int destinationRowStep = copy && (flags & 0x10) ? -pitch : pitch;
    const int destinationPixelStep = copy && (flags & 0x20) ? -2 : 2;
    const int sourceRowStep = flags & 0x40 ? -pitch : pitch;
    const int sourcePixelStep = flags & 0x80 ? -2 : 2;
    const bool useRop = flags & 4;
    unsigned destinationRow = destination;
    unsigned sourceRow = source;
    const unsigned drawColumns = std::min(columns, 1024u);
    const unsigned drawRows = std::min(rows, 1024u);
    for (unsigned y = 0; y < drawRows; ++y) {
        unsigned to = destinationRow;
        unsigned from = sourceRow;
        for (unsigned x = 0; x < drawColumns; ++x) {
            const auto pixel = copy ? ReadPixel(from) : colour;
            WritePixel(to, useRop ? Raster(rop, colour, pixel, ReadPixel(to)) : pixel);
            to += destinationPixelStep;
            from += sourcePixelStep;
        }
        if (drawColumns) {
            const unsigned start = destinationPixelStep < 0 ? to + 2 : destinationRow;
            MarkVram(start & vramMask, drawColumns * 2);
        }
        destinationRow += destinationRowStep;
        sourceRow += sourceRowStep;
    }
}

uint16_t Tc6393Display::ReadPixel(unsigned address) const {
    return vram[address & vramMask] | unsigned(vram[(address + 1) & vramMask]) << 8;
}

void Tc6393Display::WritePixel(unsigned address, uint16_t value) {
    vram[address & vramMask] = value;
    vram[(address + 1) & vramMask] = value >> 8;
}

void Tc6393Display::MarkVram(unsigned address, unsigned size) {
    const unsigned pitch = DisplayPitch();
    const unsigned lines = DisplayHeight();
    const unsigned scale = height / lines;
    const unsigned end = std::min(address + size, vramSize);
    for (unsigned y = address / pitch; y < lines && y < (end + pitch - 1) / pitch; ++y) {
        for (unsigned i = 0; i < scale; ++i) dirtyRows.set(y * scale + i);
    }
    if (size > vramSize - address) MarkVram(0, size - (vramSize - address));
}

void Tc6393Display::SetBacklight(uint8_t value) {
    if (backlight == value) return;
    backlight = value;
    SetFramebufferDirty();
}

void Tc6393Display::Render() {
    if (dirtyRows.none()) return;
    const bool visible = (Reg(displayControl) & 1u) && backlight;
    const unsigned pitch = DisplayPitch();
    const unsigned scale = height / DisplayHeight();
    for (unsigned y = 0; y < height; ++y) {
        if (!dirtyRows.test(y)) continue;
        auto* output = frame.data() + y * width;
        if (visible) {
            const unsigned origin = y / scale * pitch;
            for (unsigned x = 0; x < width; ++x) {
                const auto value = ReadPixel(origin + x / scale * 2);
                const unsigned red = ((value >> 11) & 31) * backlight / 31;
                const unsigned green = ((value >> 5) & 63) * backlight / 63;
                const unsigned blue = (value & 31) * backlight / 31;
                output[x] = 0xff000000 | blue << 16 | green << 8 | red;
            }
        } else {
            std::fill_n(output, width, 0xff000000);
        }
        firstPending = std::min(firstPending, y);
        lastPending = std::max(lastPending, y);
    }
    dirtyRows.reset();
}

uint32_t* Tc6393Display::GetPendingFrame(uint32_t& first, uint32_t& last) {
    Render();
    if (firstPending == height) return nullptr;
    first = firstPending;
    last = lastPending;
    return frame.data();
}

void Tc6393Display::ResetPendingFrame() {
    firstPending = height;
    lastPending = 0;
}
