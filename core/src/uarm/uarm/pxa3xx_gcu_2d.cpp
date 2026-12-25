#include "pxa3xx_gcu_2d.h"

#include "mem.h"

#include <algorithm>
#include <cstring>
#include <utility>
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

enum Opcode { fill, chromaKey, line, smoothLine, stretch = 5, blend = 7, scale, bias, rotate, raster, pattern };
// Words before the colour or the other optional word.
constexpr std::array<uint8_t, 13> fixedWords{{4, 7, 5, 6, 0, 9, 0, 8, 6, 6, 6, 8, 7}};

unsigned Known(unsigned format) { return std::min(format, lastFormat); }

// A channel of bits bits to 16, with its lowest bit repeated below.
constexpr uint64_t Widen(uint64_t value, unsigned bits) {
    if (!bits) return 0;
    const unsigned below = 16 - bits;
    value &= (1u << bits) - 1;
    return value << below | (value & 1 ? (1u << below) - 1 : 0);
}

uint32_t Channel(Pixel pixel, unsigned index) { return pixel >> (16 * index) & 0xffff; }
constexpr unsigned alphaChannel = 3;

template <unsigned format>
inline Pixel ExpandAs(uint64_t raw, const Defaults& defaults) {
    constexpr Layout layout = layouts[format];
    constexpr unsigned green = layout.blue, red = green + layout.green, top = red + layout.red;
    uint64_t alpha = defaults.alpha & 0xffff;
    if (layout.top == Top::alpha) alpha = Widen(raw >> top, layout.red);
    else if (!(defaults.alpha & validDefault)) alpha = layout.top == Top::transparency && !(raw >> top & 1) ? 0xffff : 0;
    return Widen(raw, layout.blue) | Widen(raw >> green, layout.green) << 16 | Widen(raw >> red, layout.red) << 32 |
           alpha << 48;
}

template <unsigned format>
inline uint64_t ReduceAs(Pixel pixel, const Defaults& defaults) {
    constexpr Layout layout = layouts[format];
    const auto cut = [&](unsigned channel, unsigned bits) { return uint64_t(Channel(pixel, channel) >> (16 - bits)); };
    constexpr unsigned green = layout.blue, red = green + layout.green, top = red + layout.red;
    uint64_t raw = cut(0, layout.blue) | cut(1, layout.green) << green | cut(2, layout.red) << red;
    if (layout.top == Top::alpha) raw |= cut(alphaChannel, layout.red) << top;
    else if (layout.top == Top::transparency)
        raw |= uint64_t(defaults.transparency & validDefault ? defaults.transparency & 1
                                                             : Channel(pixel, alphaChannel) < 0x8000) << top;
    return raw;
}

// One copy of the conversion for each format, as every pixel goes through it.
inline Pixel ExpandPixel(unsigned format, uint64_t raw, const Defaults& defaults) {
    switch (format) {
        case 0: return ExpandAs<0>(raw, defaults);
        case 1: return ExpandAs<1>(raw, defaults);
        case 2: return ExpandAs<2>(raw, defaults);
        case 3: return ExpandAs<3>(raw, defaults);
        case 4: return ExpandAs<4>(raw, defaults);
        case 5: return ExpandAs<5>(raw, defaults);
        case 6: return ExpandAs<6>(raw, defaults);
        case 7: return ExpandAs<7>(raw, defaults);
        case 8: return ExpandAs<8>(raw, defaults);
        case 9: return ExpandAs<9>(raw, defaults);
        case 10: return ExpandAs<10>(raw, defaults);
        default: return ExpandAs<11>(raw, defaults);
    }
}
inline uint64_t ReducePixel(unsigned format, Pixel pixel, const Defaults& defaults) {
    switch (format) {
        case 0: return ReduceAs<0>(pixel, defaults);
        case 1: return ReduceAs<1>(pixel, defaults);
        case 2: return ReduceAs<2>(pixel, defaults);
        case 3: return ReduceAs<3>(pixel, defaults);
        case 4: return ReduceAs<4>(pixel, defaults);
        case 5: return ReduceAs<5>(pixel, defaults);
        case 6: return ReduceAs<6>(pixel, defaults);
        case 7: return ReduceAs<7>(pixel, defaults);
        case 8: return ReduceAs<8>(pixel, defaults);
        case 9: return ReduceAs<9>(pixel, defaults);
        case 10: return ReduceAs<10>(pixel, defaults);
        default: return ReduceAs<11>(pixel, defaults);
    }
}

// Works out blue, green and red with f and keeps pixel's alpha.
template <typename F>
Pixel EachColour(Pixel pixel, F f) {
    Pixel out = pixel & (uint64_t(0xffff) << 48);
    for (unsigned i = 0; i < 3; ++i) out |= uint64_t(std::clamp<int64_t>(f(i), 0, 0xffff)) << (16 * i);
    return out;
}

// memcpy with the sizes of a pixel built in.
inline void CopyPixel(void* to, const void* from, unsigned bytes) {
    switch (bytes) {
        case 1: std::memcpy(to, from, 1); break;
        case 2: std::memcpy(to, from, 2); break;
        case 3: std::memcpy(to, from, 3); break;
        case 4: std::memcpy(to, from, 4); break;
        default: std::memcpy(to, from, 8); break;
    }
}

template <typename T>
inline T Load(const uint8_t* from) {
    T value;
    std::memcpy(&value, from, sizeof(T));
    return value;
}
inline uint64_t LoadPixel(const uint8_t* from, unsigned bytes) {
    switch (bytes) {
        case 1: return *from;
        case 2: return Load<uint16_t>(from);
        case 3: return Load<uint16_t>(from) | uint32_t(from[2]) << 16;
        case 4: return Load<uint32_t>(from);
        default: return Load<uint64_t>(from);
    }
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
            CopyPixel(data, host, bytes);
            return true;
        }
        return (InSram(address, bytes) || memIsMemory(memory, address, bytes)) ? Slow<false>(address, bytes, data)
                                                                               : Fail(address);
    }
    bool Write(Window& window, uint32_t address, unsigned bytes, const void* data) {
        if (auto* host = Ram(window, address, bytes)) {
            CopyPixel(host, data, bytes);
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
    // Whole aligned words where it can.
    template <bool write>
    bool Slow(uint32_t address, unsigned bytes, void* data) {
        auto* at = static_cast<uint8_t*>(data);
        while (bytes) {
            const unsigned part = !(address & 7) && bytes >= 8 ? 8 : !(address & 3) && bytes >= 4 ? 4 : !(address & 1) && bytes >= 2 ? 2 : 1;
            const bool done = part == 8   ? memAccess<8, write>(memory, address, at)
                              : part == 4 ? memAccess<4, write>(memory, address, at)
                              : part == 2 ? memAccess<2, write>(memory, address, at)
                                          : memAccess<1, write>(memory, address, at);
            if (!done) return Fail(address);
            address += part;
            at += part;
            bytes -= part;
        }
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
        const uint32_t address = Address(x, y);
        uint64_t raw = 0;
        if (const uint8_t* const host = bus.Ram(window, address, bytes)) raw = LoadPixel(host, bytes);
        else if (!bus.Read(window, address, bytes, &raw)) return false;
        pixel = ExpandPixel(format, raw, defaults);
        return true;
    }
    bool Put(int x, int y, Pixel pixel) { return PutRaw(x, y, Raw(pixel)); }
    uint64_t Raw(Pixel pixel) const { return ReducePixel(format, pixel, defaults); }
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

// The eight bits of a raster code as masks.
struct RasterCode {
    explicit RasterCode(uint8_t op) {
        for (unsigned i = 0; i < 8; ++i) bits[i] = op >> i & 1 ? ~Pixel(0) : 0;
    }
    Pixel operator()(Pixel dest, Pixel source0, Pixel source1) const {
        const auto pick = [](Pixel by, Pixel one, Pixel zero) { return (by & one) | (~by & zero); };
        return pick(source1, pick(source0, pick(dest, bits[7], bits[6]), pick(dest, bits[5], bits[4])),
                    pick(source0, pick(dest, bits[3], bits[2]), pick(dest, bits[1], bits[0])));
    }
    std::array<Pixel, 8> bits;
};

void Fill(View& dest, Point to, Size size, Pixel colour) {
    const uint64_t raw = dest.Raw(colour);
    for (int y = 0; y < size.height; ++y) {
        if (uint8_t* const row = dest.Row(to.x, to.y + y, size.width)) {
            for (int x = 0; x < size.width; ++x) CopyPixel(row + x * dest.bytes, &raw, dest.bytes);
            if (size.width) dest.bus.Written(dest.Address(to.x, to.y + y), size.width * dest.bytes);
            continue;
        }
        for (int x = 0; x < size.width; ++x)
            if (!dest.PutRaw(to.x + x, to.y + y, raw)) return;
    }
}

// ASSUMPTION: only the inputs the operation depends on are read.
struct RasterInputs {
    explicit RasterInputs(uint8_t op)
        : dest((op ^ op >> 1) & 0x55), source0((op ^ op >> 2) & 0x33), source1((op ^ op >> 4) & 0x0f) {}
    const bool dest, source0, source1;
};

void Raster(uint8_t op, View& dest, View& source0, View& source1, Point to, Point from0, Point from1, Size size) {
    const RasterInputs needs(op);
    const bool plain = op == sourceCopy && dest.SameLayout(source0);
    const RasterCode code(op);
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
            if ((needs.source0 && !source0.Get(from0.x + x, from0.y + y, s0)) ||
                (needs.source1 && !source1.Get(from1.x + x, from1.y + y, s1)) ||
                (needs.dest && !dest.Get(to.x + x, to.y + y, d)) || !dest.Put(to.x + x, to.y + y, code(d, s0, s1)))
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

Pixel Expand(unsigned format, uint64_t raw, const Defaults& defaults) { return ExpandPixel(Known(format), raw, defaults); }
uint64_t Reduce(unsigned format, Pixel pixel, const Defaults& defaults) { return ReducePixel(Known(format), pixel, defaults); }

bool Access(ArmMem* memory, uint32_t address, unsigned bytes, bool write, void* data) {
    Bus bus(memory);
    Bus::Window window;
    return write ? bus.Write(window, address, bytes, data) : bus.Read(window, address, bytes, data);
}

Work Estimate(const Surface& destination, const std::array<Surface, 2>& sources, const uint32_t* packet, unsigned words) {
    const uint32_t word = packet[0];
    const unsigned opcode = word >> 24 & 0x1f;
    if (opcode >= fixedWords.size() || !fixedWords[opcode] || words < fixedWords[opcode]) return {0, 0};
    // Lines of a surface, in 32 byte bursts of 12 memory clocks (8 of data on the 16 bit DDR), and one more to open each.
    constexpr uint64_t burst = 12;
    const auto lines = [](const Surface& surface, uint64_t width, uint64_t height) {
        return height * (burst + (width * surface.step * burst + 31) / 32);
    };
    const auto area = [](uint32_t size) { return std::pair<uint64_t, uint64_t>(size & 0x7ff, size >> 16 & 0x7ff); };
    // Bus clocks for a pixel and a line of the destination.
    const auto unit = [](uint64_t width, uint64_t height, unsigned pixel) { return height * (8 + width * pixel); };
    const Surface& source = sources[0];
    switch (opcode) {
        case fill: {
            const auto [w, h] = area(packet[3]);
            return {unit(w, h, 1), lines(destination, w, h)};
        }
        case line:
        case smoothLine: {
            const bool smooth = opcode == smoothLine;
            const uint64_t length = packet[4] & 0x7ff, across = ((packet[4] >> 16 & 0xff) | 1) + (smooth ? 8 : 0);
            // Along X each pixel across is on a line of its own.
            const bool alongX = packet[3] >> 30 & 1;
            return {unit(across, length, 2), (alongX ? lines(destination, 1, across * length) : lines(destination, across, length)) +
                                                 (smooth ? 2 * burst : 0)};
        }
        case stretch: {
            const auto [w, h] = area(packet[6]);
            // Two source lines for each destination line, as wide as its steps reach.
            const uint64_t reach = (w * (packet[7] >> 16 & 0x3ff) + (w * (packet[7] & 0x3ff) >> stretchFraction)) + 2;
            const uint64_t read = std::min<uint64_t>(reach, (packet[5] & 0x1ff) + 1);
            return {unit(w, h, 8), lines(destination, w, h) + 2 * lines(source, read, h)};
        }
        case pattern: {
            const auto [w, h] = area(packet[6]);
            const auto [tileW, tileH] = area(packet[5]);
            if (!w || !h || !tileW || !tileH) return {0, 0};
            return {unit(tileW, tileH, 2) + unit(w, h, 2), lines(source, tileW, tileH) + lines(destination, w, h)};
        }
        case blend: {
            const auto [w, h] = area(packet[7]);
            return {unit(w, h, 4), lines(destination, w, h) + lines(source, w, h) + lines(sources[1], w, h)};
        }
        case raster: {
            const auto [w, h] = area(packet[7]);
            const uint8_t op = word >> 16;
            const RasterInputs needs(op);
            return {unit(w, h, op == sourceCopy ? 1 : 3), lines(destination, w, h) * (needs.dest ? 2 : 1) +
                                                              (needs.source0 ? lines(source, w, h) : 0) +
                                                              (needs.source1 ? lines(sources[1], w, h) : 0)};
        }
        case rotate: {
            const auto [w, h] = area(packet[5]);
            const bool turned = word & 0x10;
            return {unit(w, h, word & 0x30 ? 4 : 1), lines(source, w, h) + lines(destination, turned ? h : w, turned ? w : h)};
        }
        default: {  // chroma key, which reads the destination, scale and bias
            const auto [w, h] = area(packet[5]);
            return {unit(w, h, 3), lines(source, w, h) + lines(destination, w, h) * (opcode == chromaKey ? 2 : 1)};
        }
    }
}

Outcome Draw(ArmMem* memory, const Surface& destination, const std::array<Surface, 2>& sources, const Defaults& defaults,
             const uint32_t* packet, unsigned words, const uint32_t* scratch) {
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
