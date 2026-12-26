#include "baseline_jpeg.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "camera_input.h"

namespace {
constexpr uint8_t zigzag[64] = {0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,  12, 19, 26, 33, 40, 48,
                                41, 34, 27, 20, 13, 6,  7,  14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23,
                                30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};
constexpr uint8_t lumaQuant[64] = {16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
                                   14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
                                   18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
                                   49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
constexpr uint8_t chromaQuant[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
                                     24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                                     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
                                     99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};
// The standard Huffman tables (ITU T.81 annex K): sixteen counts, then the symbols.
constexpr uint8_t dcLuma[] = {0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr uint8_t dcChroma[] = {0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
constexpr uint8_t acLuma[] = {
    0,    2,    1,    3,    3,    2,    4,    3,    5,    5,    4,    4,    0,    0,    1,    0x7d, 0x01, 0x02, 0x03,
    0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91,
    0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92,
    0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3,
    0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4,
    0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3,
    0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};
constexpr uint8_t acChroma[] = {
    0,    2,    1,    2,    4,    4,    3,    4,    7,    5,    4,    4,    0,    1,    2,    0x77, 0x00, 0x01, 0x02,
    0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14,
    0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1,
    0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67,
    0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa,
    0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2,
    0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3,
    0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa};

// cos(k * pi / 16) / 2 in 1/8192 steps, k = 0 stands for the DC row's 1 / sqrt(8).
constexpr int cosines[8] = {2896, 4017, 3784, 3406, 2896, 2276, 1567, 799};
int basis(int u, int x) {
    if (!u) return cosines[0];
    int k = (2 * x + 1) * u % 32;
    int sign = 1;
    if (k > 16) k = 32 - k;
    if (k > 8) { k = 16 - k; sign = -1; }
    return k == 8 ? 0 : sign * cosines[k];
}

struct Huffman {
    std::array<uint16_t, 256> code{};
    std::array<uint8_t, 256> length{};
    explicit Huffman(const uint8_t* table) {
        uint16_t next = 0;
        const uint8_t* symbol = table + 16;
        for (unsigned bits = 1; bits <= 16; ++bits, next = uint16_t(next << 1))
            for (unsigned i = 0; i < table[bits - 1]; ++i, ++symbol) {
                code[*symbol] = next++;
                length[*symbol] = uint8_t(bits);
            }
    }
};

struct Encoder {
    std::vector<uint8_t> out;
    uint32_t bits = 0;
    unsigned count = 0;
    uint8_t quant[2][64]{};
    int cosine[8][8]{};

    void Put(uint32_t value, unsigned length) {
        for (unsigned i = length; i--;) {
            bits = bits << 1 | (value >> i & 1);
            if (++count == 8) {
                out.push_back(uint8_t(bits));
                if (uint8_t(bits) == 0xff) out.push_back(0);
                bits = count = 0;
            }
        }
    }
    void Word(unsigned value) {
        out.push_back(uint8_t(value >> 8));
        out.push_back(uint8_t(value));
    }
    void Segment(uint8_t marker, unsigned length) {
        out.push_back(0xff);
        out.push_back(marker);
        Word(length + 2);
    }
    void Block(const int* samples, unsigned table, int& previous, const Huffman& dc, const Huffman& ac) {
        int64_t rows[64];
        int levels[64];
        for (int y = 0; y < 8; ++y)
            for (int u = 0; u < 8; ++u) {
                int64_t sum = 0;
                for (int x = 0; x < 8; ++x) sum += int64_t(samples[y * 8 + x]) * cosine[u][x];
                rows[y * 8 + u] = sum;
            }
        for (int v = 0; v < 8; ++v)
            for (int u = 0; u < 8; ++u) {
                int64_t sum = 0;
                for (int y = 0; y < 8; ++y) sum += rows[y * 8 + u] * cosine[v][y];
                const int64_t step = int64_t(quant[table][v * 8 + u]) << 26;
                levels[v * 8 + u] = int((sum + (sum < 0 ? -step / 2 : step / 2)) / step);
            }
        const auto emit = [&](int value, unsigned run, const Huffman& codes) {
            unsigned size = 0;
            for (int left = value < 0 ? -value : value; left; left >>= 1) ++size;
            const unsigned symbol = run << 4 | size;
            Put(codes.code[symbol], codes.length[symbol]);
            Put(uint32_t(value < 0 ? value - 1 : value) & ((1u << size) - 1), size);
        };
        emit(levels[0] - previous, 0, dc);
        previous = levels[0];
        unsigned run = 0;
        for (int i = 1; i < 64; ++i) {
            const int value = levels[zigzag[i]];
            if (!value) { ++run; continue; }
            for (; run > 15; run -= 16) Put(ac.code[0xf0], ac.length[0xf0]);
            emit(value, run, ac);
            run = 0;
        }
        if (run) Put(ac.code[0], ac.length[0]);
    }
};

// An Exif block with a small picture: a first directory with nothing but the orientation, then the thumbnail's.
void putExif(Encoder& e, const std::vector<uint8_t>& thumb) {
    std::vector<uint8_t> tiff;
    const auto put16 = [&](unsigned v) { tiff.push_back(uint8_t(v)); tiff.push_back(uint8_t(v >> 8)); };
    const auto put32 = [&](uint32_t v) { put16(v & 0xffff); put16(v >> 16); };
    const auto entry = [&](unsigned tag, unsigned type, uint32_t value) {
        put16(tag);
        put16(type);
        put32(1);
        put32(value);
    };
    put16(0x4949);
    put16(42);
    put32(8);
    put16(1);
    entry(0x112, 3, 1);
    put32(26);
    put16(3);
    entry(0x103, 3, 6);
    entry(0x201, 4, 68);
    entry(0x202, 4, uint32_t(thumb.size()));
    put32(0);
    tiff.insert(tiff.end(), thumb.begin(), thumb.end());
    e.Segment(0xe1, unsigned(6 + tiff.size()));
    for (char c : {'E', 'x', 'i', 'f', '\0', '\0'}) e.out.push_back(uint8_t(c));
    e.out.insert(e.out.end(), tiff.begin(), tiff.end());
}
}  // namespace

std::vector<uint8_t> baselineJpeg(const uint8_t* rgb, uint32_t width, uint32_t height, uint32_t scale,
                                  const uint8_t* thumb) {
    static const Huffman dcY(dcLuma), acY(acLuma), dcC(dcChroma), acC(acChroma);
    Encoder e;
    for (int u = 0; u < 8; ++u)
        for (int x = 0; x < 8; ++x) e.cosine[u][x] = basis(u, x);
    for (unsigned i = 0; i < 64; ++i) {
        e.quant[0][i] = uint8_t(std::clamp<uint32_t>((lumaQuant[i] * scale + 50) / 100, 1, 255));
        e.quant[1][i] = uint8_t(std::clamp<uint32_t>((chromaQuant[i] * scale + 50) / 100, 1, 255));
    }
    e.Word(0xffd8);
    if (thumb) putExif(e, baselineJpeg(thumb, 160, 120, 100));
    for (unsigned table = 0; table < 2; ++table) {
        e.Segment(0xdb, 65);
        e.out.push_back(uint8_t(table));
        for (unsigned i = 0; i < 64; ++i) e.out.push_back(e.quant[table][zigzag[i]]);
    }
    e.Segment(0xc0, 15);
    e.out.push_back(8);
    e.Word(height);
    e.Word(width);
    e.out.push_back(3);
    for (unsigned c = 0; c < 3; ++c) {
        e.out.push_back(uint8_t(c + 1));
        e.out.push_back(c ? 0x11 : 0x21);
        e.out.push_back(c ? 1 : 0);
    }
    const auto huffman = [&](uint8_t id, const uint8_t* table, unsigned size) {
        e.Segment(0xc4, size + 1);
        e.out.push_back(id);
        e.out.insert(e.out.end(), table, table + size);
    };
    huffman(0x00, dcLuma, sizeof(dcLuma));
    huffman(0x10, acLuma, sizeof(acLuma));
    huffman(0x01, dcChroma, sizeof(dcChroma));
    huffman(0x11, acChroma, sizeof(acChroma));
    e.Segment(0xda, 10);
    for (uint8_t b : {3, 1, 0x00, 2, 0x11, 3, 0x11, 0, 63, 0}) e.out.push_back(b);
    int previous[3]{};
    for (uint32_t top = 0; top < height; top += 8)
        for (uint32_t left = 0; left < width; left += 16) {
            int y[2][64], cb[64]{}, cr[64]{};
            for (uint32_t row = 0; row < 8; ++row)
                for (uint32_t column = 0; column < 16; ++column) {
                    int luma, blue, red;
                    const uint32_t line = std::min(top + row, height - 1);
                    cameraRgbToYcc(rgb + (size_t(line) * width + left + column) * 3, luma, blue, red);
                    y[column / 8][row * 8 + column % 8] = luma - 128;
                    cb[row * 8 + column / 2] += blue - 128;
                    cr[row * 8 + column / 2] += red - 128;
                }
            for (int& v : cb) v /= 2;
            for (int& v : cr) v /= 2;
            e.Block(y[0], 0, previous[0], dcY, acY);
            e.Block(y[1], 0, previous[0], dcY, acY);
            e.Block(cb, 1, previous[1], dcC, acC);
            e.Block(cr, 1, previous[2], dcC, acC);
        }
    if (e.count) e.Put(0x7f, 8 - e.count);
    e.Word(0xffd9);
    return std::move(e.out);
}
