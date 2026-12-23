#include "pxa3xx_gcu_2d.h"

#include "mem.h"

#include <algorithm>
#include <cstring>
#include <vector>

namespace pxa3xxGcu2d {
namespace {
enum class Top : uint8_t { none, transparency, alpha };
// Bits of blue, green and red from the bottom of a pixel, and what's above them.
struct Layout {
    uint8_t blue, green, red;
    Top top;
    uint8_t bytes;
};
constexpr std::array<Layout, lastFormat + 1> layouts{{
    {8, 0, 0, Top::none, 1},             // index
    {5, 5, 5, Top::none, 2},
    {5, 5, 5, Top::transparency, 2},
    {5, 6, 5, Top::none, 2},
    {6, 6, 6, Top::none, 3},
    {6, 6, 6, Top::transparency, 3},
    {8, 8, 8, Top::none, 3},
    {6, 6, 6, Top::alpha, 3},
    {8, 8, 8, Top::transparency, 4},
    {8, 8, 8, Top::alpha, 4},
    {16, 16, 16, Top::none, 8},
    {16, 16, 16, Top::alpha, 8},
}};

constexpr uint32_t validDefault = 0x10000;
constexpr unsigned lineFraction = 14, stretchFraction = 10;
constexpr uint8_t sourceCopy = 0xcc;

unsigned Known(unsigned format) { return std::min(format, lastFormat); }

// A channel of bits bits to 16, with its lowest bit repeated below.
uint64_t Widen(uint64_t value, unsigned bits) {
    if (!bits) return 0;
    const unsigned below = 16 - bits;
    value &= (1u << bits) - 1;
    return value << below | (value & 1 ? (1u << below) - 1 : 0);
}

uint32_t Channel(Pixel pixel, unsigned index) { return pixel >> (16 * index) & 0xffff; }
constexpr unsigned alphaChannel = 3;

// Works out blue, green and red with f and keeps pixel's alpha.
template <typename F>
Pixel EachColour(Pixel pixel, F f) {
    Pixel out = pixel & (uint64_t(0xffff) << 48);
    for (unsigned i = 0; i < 3; ++i) out |= uint64_t(std::clamp<int64_t>(f(i), 0, 0xffff)) << (16 * i);
    return out;
}

// Guest memory as the unit reaches it. The first address nothing answers at stops the drawing.
class Bus {
public:
    explicit Bus(ArmMem* memory) : memory(memory) {}
    ~Bus() { Flush(); }
    Bus(const Bus&) = delete;
    Bus& operator=(const Bus&) = delete;

    // Part of guest RAM and where the host has it.
    struct Window {
        uint32_t start = 0, size = 0;
        uint8_t* host = nullptr;
    };

    // The host address of a whole range of RAM, null if any of it isn't RAM.
    uint8_t* Ram(Window& window, uint32_t address, uint32_t bytes) {
        if (!Holds(window, address, bytes)) {
            Window found;
            found.host = memRamRegion(memory, address, &found.start, &found.size);
            if (!found.host || !Holds(found, address, bytes)) return nullptr;
            window = found;
        }
        return window.host + (address - window.start);
    }
    bool Read(Window& window, uint32_t address, unsigned bytes, void* data) {
        if (const auto* host = Ram(window, address, bytes)) {
            std::memcpy(data, host, bytes);
            return true;
        }
        return (InSram(address, bytes) || memIsMemory(memory, address, bytes)) ? Slow<false>(address, bytes, data)
                                                                               : Fail(address);
    }
    bool Write(Window& window, uint32_t address, unsigned bytes, const void* data) {
        if (auto* host = Ram(window, address, bytes)) {
            std::memcpy(host, data, bytes);
            Written(address, bytes);
            return true;
        }
        if (!InSram(address, bytes)) return Fail(address);
        wrote = true;
        return Slow<true>(address, bytes, const_cast<void*>(data));
    }
    // RAM was written through its host address. The marking waits until the run of addresses ends.
    void Written(uint32_t address, uint32_t bytes) {
        wrote = true;
        if (address == dirty + dirtyBytes) {
            dirtyBytes += bytes;
            return;
        }
        Flush();
        dirty = address;
        dirtyBytes = bytes;
    }
    void Flush() {
        if (dirtyBytes) memRamWritten(memory, dirty, dirtyBytes);
        dirtyBytes = 0;
    }

    bool failed = false, wrote = false;
    uint32_t badAddress = 0;

private:
    static bool Holds(const Window& window, uint32_t address, uint32_t bytes) {
        return bytes <= window.size && address - window.start <= window.size - bytes;
    }
    static bool InSram(uint32_t address, uint32_t bytes) {
        return bytes <= sramSize && address - sramBase <= sramSize - bytes;
    }
    template <bool write>
    bool Slow(uint32_t address, unsigned bytes, void* data) {
        for (unsigned i = 0; i < bytes; ++i)
            if (!memAccess<1, write>(memory, address + i, static_cast<uint8_t*>(data) + i)) return Fail(address);
        return true;
    }
    bool Fail(uint32_t address) {
        failed = true;
        badAddress = address;
        return false;
    }

    ArmMem* const memory;
    uint32_t dirty = 0, dirtyBytes = 0;
};

// A surface's pixels. Coordinates aren't clipped: past an edge they run on in memory, as the unit's do.
class View {
public:
    View(Bus& bus, const Surface& surface, const Defaults& defaults)
        : bus(bus), surface(surface), defaults(defaults), format(Known(surface.format)),
          bytes(layouts[format].bytes == 3 && surface.step == 4 ? 4 : layouts[format].bytes) {}

    uint32_t Address(int x, int y) const {
        return surface.base + uint32_t(y) * surface.stride + uint32_t(x) * surface.step;
    }
    bool Get(int x, int y, Pixel& pixel) {
        uint64_t raw = 0;
        if (!bus.Read(window, Address(x, y), bytes, &raw)) return false;
        pixel = Expand(format, raw, defaults);
        return true;
    }
    bool Put(int x, int y, Pixel pixel) { return PutRaw(x, y, Raw(pixel)); }
    uint64_t Raw(Pixel pixel) const { return Reduce(format, pixel, defaults); }
    bool PutRaw(int x, int y, uint64_t raw) { return bus.Write(window, Address(x, y), bytes, &raw); }

    // A row of pixels with nothing between them, all in RAM. Null if it isn't so.
    uint8_t* Row(int x, int y, unsigned width) {
        return surface.step == bytes ? bus.Ram(window, Address(x, y), width * bytes) : nullptr;
    }
    // Whether pixels can go from one to the other as they are: no bits the conversion would clear or set.
    bool SameLayout(const View& other) const {
        const Layout& layout = layouts[format];
        const unsigned bits = layout.blue + layout.green + layout.red + (layout.top == Top::alpha ? layout.red : 0);
        return format == other.format && bytes == other.bytes && bits == 8 * bytes;
    }

    Bus& bus;
    const Surface surface;
    const Defaults defaults;
    const unsigned format, bytes;

private:
    Bus::Window window;
};

struct Size {
    int width, height;
};
Size SizeOf(uint32_t word) { return {int(word & 0x7ff), int(word >> 16 & 0x7ff)}; }
struct Point {
    int x, y;
};
Point PointOf(const uint32_t* words) { return {int(words[0] & 0x7ff), int(words[1] & 0x7ff)}; }

// Left to right, top to bottom, until something fails.
template <typename F>
bool EachPixel(Size size, F f) {
    for (int y = 0; y < size.height; ++y)
        for (int x = 0; x < size.width; ++x)
            if (!f(x, y)) return false;
    return true;
}

Pixel RasterOp(uint8_t op, Pixel dest, Pixel source0, Pixel source1) {
    if (op == sourceCopy) return source0;
    Pixel result = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (op >> i & 1) result |= (i & 1 ? dest : ~dest) & (i & 2 ? source0 : ~source0) & (i & 4 ? source1 : ~source1);
    return result;
}

void Fill(View& dest, Point to, Size size, Pixel colour) {
    const uint64_t raw = dest.Raw(colour);
    for (int y = 0; y < size.height; ++y) {
        if (uint8_t* const row = dest.Row(to.x, to.y + y, size.width)) {
            for (int x = 0; x < size.width; ++x) std::memcpy(row + x * dest.bytes, &raw, dest.bytes);
            if (size.width) dest.bus.Written(dest.Address(to.x, to.y + y), size.width * dest.bytes);
            continue;
        }
        for (int x = 0; x < size.width; ++x)
            if (!dest.PutRaw(to.x + x, to.y + y, raw)) return;
    }
}

void Raster(uint8_t op, View& dest, View& source0, View& source1, Point to, Point from0, Point from1, Size size) {
    // ASSUMPTION: only the inputs the operation depends on are read.
    const bool needsDest = (op ^ op >> 1) & 0x55, needs0 = (op ^ op >> 2) & 0x33, needs1 = (op ^ op >> 4) & 0x0f;
    const bool plain = op == sourceCopy && dest.SameLayout(source0);
    for (int y = 0; y < size.height; ++y) {
        const uint32_t length = size.width * dest.bytes;
        if (plain && length) {
            const auto* const in = source0.Row(from0.x, from0.y + y, size.width);
            auto* const out = in ? dest.Row(to.x, to.y + y, size.width) : nullptr;
            // A row that lands on itself further right repeats its start, so it's left to the loop below.
            if (out && !(out > in && out < in + length)) {
                std::memmove(out, in, length);
                dest.bus.Written(dest.Address(to.x, to.y + y), length);
                continue;
            }
        }
        for (int x = 0; x < size.width; ++x) {
            Pixel d = 0, s0 = 0, s1 = 0;
            if ((needs0 && !source0.Get(from0.x + x, from0.y + y, s0)) ||
                (needs1 && !source1.Get(from1.x + x, from1.y + y, s1)) ||
                (needsDest && !dest.Get(to.x + x, to.y + y, d)) || !dest.Put(to.x + x, to.y + y, RasterOp(op, d, s0, s1)))
                return;
        }
    }
}

void ChromaKey(View& dest, View& source, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from = PointOf(packet + 3);
    const bool invert = packet[0] & 0x10;
    const unsigned field = packet[6] >> 17 & 3, key = field == 3 ? 0 : field;
    const int threshold = packet[6] & 0x1ffff;
    EachPixel(SizeOf(packet[5]), [&](int x, int y) {
        Pixel d, s;
        if (!dest.Get(to.x + x, to.y + y, d)) return false;
        int distance = 3 * int(Channel(d, key));
        for (unsigned i = 0; i < 3; ++i) distance -= Channel(d, i);
        if ((distance > threshold) == invert) return true;
        return source.Get(from.x + x, from.y + y, s) && dest.Put(to.x + x, to.y + y, s);
    });
}

// Lines, with four pixels faded by mask on each side of a smooth one.
void Line(View& dest, const uint32_t* packet, Pixel colour, const uint8_t* mask) {
    const auto start = [](uint32_t word) { return int64_t(word & 0x7ff) << lineFraction | (word >> 16 & 0x3fff); };
    const uint32_t slope = packet[3];
    const bool alongX = slope >> 30 & 1, alongY = slope >> 14 & 1;
    constexpr int64_t whole = 1 << lineFraction;
    const int64_t stepX = (alongX ? whole : slope >> 16 & 0x3fff) * (slope >> 31 ? 1 : -1);
    const int64_t stepY = (alongY ? whole : slope & 0x3fff) * (slope >> 15 & 1 ? -1 : 1);
    const int length = packet[4] & 0x7ff, half = (packet[4] >> 16 & 0xff) / 2, edge = mask ? 4 : 0;
    int64_t x = start(packet[1]), y = start(packet[2]);
    std::array<uint64_t, 8> faded{};
    for (unsigned i = 0; mask && i < faded.size(); ++i)
        faded[i] = dest.Raw(EachColour(colour, [&](unsigned c) { return (Channel(colour, c) * mask[7 - i] + 0x80) >> 8; }));
    const uint64_t solid = dest.Raw(colour);
    // A line that isn't along X has its first step added before its first pixel, which the manual's workaround of
    // starting a step early makes up for.
    if (!alongX) x += stepX;
    for (int i = 0; i < length; ++i, x += stepX, y += stepY) {
        const int atX = int(x >> lineFraction), atY = int(y >> lineFraction);
        // The unit drops the last pixel of a line along X at the left edge.
        if (alongX && i == length - 1 && atX == 0) return;
        for (int side = -half - edge; side <= half + edge; ++side) {
            const uint64_t raw = side < -half ? faded[side + half + 4] : side > half ? faded[side - half + 3] : solid;
            if (!dest.PutRaw(alongX ? atX : atX + side, alongX ? atY + side : atY, raw)) return;
        }
    }
}

// False when the source runs out first.
bool Stretch(View& dest, View& source, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from = PointOf(packet + 3);
    const int width = packet[5] & 0x1ff, height = SizeOf(packet[5]).height;
    const auto factor = [](uint32_t word) { return int64_t(word >> 16 & 0x3ff) << stretchFraction | (word & 0x3ff); };
    const int64_t stepX = factor(packet[7]), stepY = factor(packet[8]);
    constexpr uint32_t whole = 1 << stretchFraction;
    if (!width || !height) return true;
    bool enough = true;
    EachPixel(SizeOf(packet[6]), [&](int x, int y) {
        const int64_t atX = x * stepX, atY = y * stepY;
        const int64_t column = atX >> stretchFraction, row = atY >> stretchFraction;
        // One pixel past each line and one line past the block are read too.
        if (column >= width || row >= height) return enough = false;
        const uint64_t right = atX & (whole - 1), below = atY & (whole - 1);
        Pixel p[4];
        for (int i = 0; i < 4; ++i)
            if (!source.Get(from.x + int(column) + (i & 1), from.y + int(row) + (i >> 1), p[i])) return false;
        Pixel out = 0;
        for (unsigned c = 0; c < 4; ++c) {
            const uint64_t sum = (Channel(p[0], c) * (whole - right) + Channel(p[1], c) * right) * (whole - below) +
                                 (Channel(p[2], c) * (whole - right) + Channel(p[3], c) * right) * below;
            out |= (sum + whole * whole / 2) >> (2 * stretchFraction) << (16 * c);
        }
        return dest.Put(to.x + x, to.y + y, out);
    });
    return enough;
}

void Blend(View& dest, View& source0, View& source1, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from0 = PointOf(packet + 3), from1 = PointOf(packet + 5);
    const bool single = packet[0] & 0x100, given0 = packet[0] & 0x10, given1 = packet[0] & 0x20;
    const unsigned op = packet[0] >> 6 & 3;
    EachPixel(SizeOf(packet[7]), [&](int x, int y) {
        Pixel s0, s1;
        if (!source0.Get(from0.x + x, from0.y + y, s0) || !source1.Get(from1.x + x, from1.y + y, s1)) return false;
        const int64_t alpha0 = given0 ? packet[8] >> 16 : Channel(s0, alphaChannel);
        const int64_t alpha1 = single ? 0xffff - alpha0 : given1 ? packet[8] & 0xffff : Channel(s1, alphaChannel);
        return dest.Put(to.x + x, to.y + y, EachColour(s0, [&](unsigned c) {
            const int64_t a = alpha0 * Channel(s0, c), b = alpha1 * Channel(s1, c);
            const int64_t sum = op == 0 ? a + b : op == 1 ? a - b : b - a;
            // 0xffff is an alpha of 1.
            return sum <= 0 ? 0 : (sum + 0x7fff) / 0xffff;
        }));
    });
}

void Scale(View& dest, View& source, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from = PointOf(packet + 3);
    EachPixel(SizeOf(packet[5]), [&](int x, int y) {
        Pixel s;
        if (!source.Get(from.x + x, from.y + y, s)) return false;
        const int64_t factor = packet[0] & 0x10 ? packet[6] & 0xffff : Channel(s, alphaChannel);
        return dest.Put(to.x + x, to.y + y,
                        EachColour(s, [&](unsigned c) { return (factor * Channel(s, c) + 0x80) >> 8; }));
    });
}

void Bias(View& dest, View& source, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from = PointOf(packet + 3);
    EachPixel(SizeOf(packet[5]), [&](int x, int y) {
        Pixel s;
        if (!source.Get(from.x + x, from.y + y, s)) return false;
        const int64_t bias = packet[0] & 0x10 ? packet[6] & 0xffff : Channel(s, alphaChannel);
        return dest.Put(to.x + x, to.y + y, EachColour(s, [&](unsigned c) {
            return packet[0] & 0x20 ? Channel(s, c) - bias : Channel(s, c) + bias;
        }));
    });
}

void Rotate(View& dest, View& source, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from = PointOf(packet + 3);
    const Size size = SizeOf(packet[5]);
    const int right = size.width - 1, bottom = size.height - 1;
    const unsigned turns = packet[0] >> 4 & 3;
    EachPixel(turns & 1 ? Size{size.height, size.width} : size, [&](int x, int y) {
        const Point at = turns == 1 ? Point{y, bottom - x} : turns == 2 ? Point{right - x, bottom - y} : Point{right - y, x};
        Pixel s;
        return source.Get(from.x + at.x, from.y + at.y, s) && dest.Put(to.x + x, to.y + y, s);
    });
}

void Pattern(View& dest, View& source, const uint32_t* packet) {
    const Point to = PointOf(packet + 1), from = PointOf(packet + 3);
    const Size tile = SizeOf(packet[5]), size = SizeOf(packet[6]);
    if (!tile.width || !tile.height || !size.width || !size.height) return;
    // The unit reads all of the pattern before it draws.
    std::vector<uint64_t> pixels;
    pixels.reserve(size_t(tile.width) * tile.height);
    if (!EachPixel(tile, [&](int x, int y) {
            Pixel s;
            if (!source.Get(from.x + x, from.y + y, s)) return false;
            pixels.push_back(dest.Raw(s));
            return true;
        })) return;
    const bool stream = packet[0] & 0x10;
    size_t next = 0;
    EachPixel(size, [&](int x, int y) {
        // Tiles line up with the destination's corner whatever the rectangle, a stream starts at the rectangle.
        const size_t at = stream ? next : size_t((to.y + y) % tile.height) * tile.width + (to.x + x) % tile.width;
        if (++next == pixels.size()) next = 0;
        return dest.PutRaw(to.x + x, to.y + y, pixels[at]);
    });
}
}

unsigned PackedBytes(unsigned format) { return layouts[Known(format)].bytes; }

Pixel Expand(unsigned format, uint64_t raw, const Defaults& defaults) {
    const Layout& layout = layouts[Known(format)];
    const unsigned green = layout.blue, red = green + layout.green, top = red + layout.red;
    uint64_t alpha = defaults.alpha & 0xffff;
    if (layout.top == Top::alpha) alpha = Widen(raw >> top, layout.red);
    else if (!(defaults.alpha & validDefault)) alpha = layout.top == Top::transparency && !(raw >> top & 1) ? 0xffff : 0;
    return Widen(raw, layout.blue) | Widen(raw >> green, layout.green) << 16 | Widen(raw >> red, layout.red) << 32 |
           alpha << 48;
}

uint64_t Reduce(unsigned format, Pixel pixel, const Defaults& defaults) {
    const Layout& layout = layouts[Known(format)];
    const auto cut = [&](unsigned channel, unsigned bits) { return uint64_t(Channel(pixel, channel) >> (16 - bits)); };
    const unsigned green = layout.blue, red = green + layout.green, top = red + layout.red;
    uint64_t raw = cut(0, layout.blue) | cut(1, layout.green) << green | cut(2, layout.red) << red;
    if (layout.top == Top::alpha) raw |= cut(alphaChannel, layout.red) << top;
    else if (layout.top == Top::transparency)
        raw |= uint64_t(defaults.transparency & validDefault ? defaults.transparency & 1
                                                             : Channel(pixel, alphaChannel) < 0x8000) << top;
    return raw;
}

bool Access(ArmMem* memory, uint32_t address, unsigned bytes, bool write, void* data) {
    Bus bus(memory);
    Bus::Window window;
    return write ? bus.Write(window, address, bytes, data) : bus.Read(window, address, bytes, data);
}

Outcome Draw(ArmMem* memory, const Surface& destination, const std::array<Surface, 2>& sources, const Defaults& defaults,
             const uint32_t* packet, unsigned words, const uint32_t* scratch) {
    enum Opcode { fill, chromaKey, line, smoothLine, stretch = 5, blend = 7, scale, bias, rotate, raster, pattern };
    // Words before the colour or the other optional word.
    constexpr std::array<uint8_t, 13> fixedWords{{4, 7, 5, 6, 0, 9, 0, 8, 6, 6, 6, 8, 7}};
    const uint32_t word = packet[0];
    const unsigned opcode = word >> 24 & 0x1f;
    if (opcode >= fixedWords.size() || !fixedWords[opcode]) return {Result::unknown, 0, false};
    const unsigned fixed = fixedWords[opcode];
    const bool given = word & 0x10;
    if (words < fixed) return {Result::malformed, 0, false};

    Pixel colour = 0;
    if (opcode == fill || opcode == line || opcode == smoothLine) {
        const unsigned format = Known(word >> 8 & 0xf);
        if (given) {
            const bool wide = PackedBytes(format) == 8;
            if (words < fixed + 1 + wide) return {Result::malformed, 0, false};
            colour = Expand(format, packet[fixed] | (wide ? uint64_t(packet[fixed + 1]) << 32 : 0), defaults);
        } else {
            if (word >> 23 & 1) return {Result::malformed, 0, false};
            const uint32_t* const pair = scratch + 2 * (word >> 20 & 7);
            colour = pair[0] | uint64_t(pair[1]) << 32;
        }
    } else if (opcode == blend) {
        if ((word >> 6 & 3) == 3 || ((word & 0x30) && words <= fixed)) return {Result::malformed, 0, false};
    } else if ((opcode == scale || opcode == bias) && given && words <= fixed) {
        return {Result::malformed, 0, false};
    }

    Bus bus(memory);
    View dest(bus, destination, defaults), source0(bus, sources[0], defaults), source1(bus, sources[1], defaults);
    bool enough = true;
    switch (opcode) {
        case fill: Fill(dest, PointOf(packet + 1), SizeOf(packet[3]), colour); break;
        case chromaKey: ChromaKey(dest, source0, packet); break;
        case line: Line(dest, packet, colour, nullptr); break;
        case smoothLine: {
            uint8_t mask[8];
            Bus::Window window;
            if (bus.Read(window, packet[5] & ~7u, sizeof(mask), mask)) Line(dest, packet, colour, mask);
            break;
        }
        case stretch: enough = Stretch(dest, source0, packet); break;
        case blend: Blend(dest, source0, source1, packet); break;
        case scale: Scale(dest, source0, packet); break;
        case bias: Bias(dest, source0, packet); break;
        case rotate:
            if (word & 0x30) Rotate(dest, source0, packet);
            else Raster(sourceCopy, dest, source0, source1, PointOf(packet + 1), PointOf(packet + 3), {}, SizeOf(packet[5]));
            break;
        case raster:
            Raster(word >> 16, dest, source0, source1, PointOf(packet + 1), PointOf(packet + 3), PointOf(packet + 5),
                   SizeOf(packet[7]));
            break;
        case pattern: Pattern(dest, source0, packet); break;
    }
    return {bus.failed ? Result::badAddress : enough ? Result::drawn : Result::sourceShort, bus.badAddress, bus.wrote};
}
}
