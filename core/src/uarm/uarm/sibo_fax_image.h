#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

#include "RawPrintFile.h"
#include "storage/Io.h"

namespace sibo {
namespace faxImage {

inline constexpr unsigned pageWidth = 1728;
inline constexpr unsigned maxRows = 20000;
inline constexpr size_t maxBytes = 8 << 20;
inline constexpr unsigned maxCodeBits = 13;

// T.4 terminating codes for runs 0–63, then make-up codes in 64-pixel steps.
// The leading one marks the code length.
inline constexpr uint16_t whiteCodes[] = {
    0x135, 0x47, 0x17, 0x18, 0x1b, 0x1c, 0x1e, 0x1f, 0x33, 0x34, 0x27, 0x28,
    0x48, 0x43, 0x74, 0x75, 0x6a, 0x6b, 0xa7, 0x8c, 0x88, 0x97, 0x83, 0x84,
    0xa8, 0xab, 0x93, 0xa4, 0x98, 0x102, 0x103, 0x11a, 0x11b, 0x112, 0x113, 0x114,
    0x115, 0x116, 0x117, 0x128, 0x129, 0x12a, 0x12b, 0x12c, 0x12d, 0x104, 0x105, 0x10a,
    0x10b, 0x152, 0x153, 0x154, 0x155, 0x124, 0x125, 0x158, 0x159, 0x15a, 0x15b, 0x14a,
    0x14b, 0x132, 0x133, 0x134, 0x3b, 0x32, 0x57, 0xb7, 0x136, 0x137, 0x164, 0x165,
    0x168, 0x167, 0x2cc, 0x2cd, 0x2d2, 0x2d3, 0x2d4, 0x2d5, 0x2d6, 0x2d7, 0x2d8, 0x2d9,
    0x2da, 0x2db, 0x298, 0x299, 0x29a, 0x58, 0x29b,
};
inline constexpr uint16_t blackCodes[] = {
    0x437, 0xa, 0x7, 0x6, 0xb, 0x13, 0x12, 0x23, 0x45, 0x44, 0x84, 0x85,
    0x87, 0x104, 0x107, 0x218, 0x417, 0x418, 0x408, 0x867, 0x868, 0x86c, 0x837, 0x828,
    0x817, 0x818, 0x10ca, 0x10cb, 0x10cc, 0x10cd, 0x1068, 0x1069, 0x106a, 0x106b, 0x10d2, 0x10d3,
    0x10d4, 0x10d5, 0x10d6, 0x10d7, 0x106c, 0x106d, 0x10da, 0x10db, 0x1054, 0x1055, 0x1056, 0x1057,
    0x1064, 0x1065, 0x1052, 0x1053, 0x1024, 0x1037, 0x1038, 0x1027, 0x1028, 0x1058, 0x1059, 0x102b,
    0x102c, 0x105a, 0x1066, 0x1067, 0x40f, 0x10c8, 0x10c9, 0x105b, 0x1033, 0x1034, 0x1035, 0x206c,
    0x206d, 0x204a, 0x204b, 0x204c, 0x204d, 0x2072, 0x2073, 0x2074, 0x2075, 0x2076, 0x2077, 0x2052,
    0x2053, 0x2054, 0x2055, 0x205a, 0x205b, 0x2064, 0x2065,
};

struct Run {
    uint16_t pels = 0;
    uint8_t bits = 0;
};

template<size_t Count>
constexpr auto makeRuns(const uint16_t (&codes)[Count]) {
    std::array<Run, 1 << maxCodeBits> table{};
    for (unsigned i = 0; i < Count; ++i) {
        unsigned bits = 0;
        for (unsigned code = codes[i] >> 1; code; code >>= 1) ++bits;
        const unsigned unused = maxCodeBits - bits;
        const unsigned base = (codes[i] ^ (1u << bits)) << unused;
        const Run run{uint16_t(i < 64 ? i : (i - 63) * 64), uint8_t(bits)};
        for (unsigned suffix = 0; suffix < (1u << unused); ++suffix)
            table[base + suffix] = run;
    }
    return table;
}

inline constexpr auto whiteRuns = makeRuns(whiteCodes);
inline constexpr auto blackRuns = makeRuns(blackCodes);

inline uint8_t reverseBits(uint8_t byte) {
    byte = uint8_t((byte >> 4) | (byte << 4));
    byte = uint8_t(((byte & 0xcc) >> 2) | ((byte & 0x33) << 2));
    return uint8_t(((byte & 0xaa) >> 1) | ((byte & 0x55) << 1));
}

class Scan {
public:
    enum class Marker { eol, end, invalid };

    Scan(const std::vector<uint8_t>& input, bool lowBitFirst) : bytes(input), lsb(lowBitFirst) {}
    size_t position() const { return bit; }

    uint16_t peek(unsigned count) const {
        const auto at = bit / 8;
        const auto word = (unsigned(byte(at)) << 16) | (unsigned(byte(at + 1)) << 8) | byte(at + 2);
        return uint16_t((word >> (24 - (bit & 7) - count)) & ((1u << count) - 1));
    }

    Marker marker() {
        const auto start = bit;
        while (bit < bytes.size() * 8 && !peek(1)) ++bit;
        if (bit == bytes.size() * 8) return Marker::end;
        return bit++ - start >= 11 ? Marker::eol : Marker::invalid;
    }

    bool row() {
        unsigned pels = 0;
        bool black = false;
        for (unsigned code = 0; code <= pageWidth + 1; ++code) {
            const auto run = (black ? blackRuns : whiteRuns)[peek(maxCodeBits)];
            if (!run.bits || bit + run.bits > bytes.size() * 8 || pels + run.pels > pageWidth)
                return false;
            bit += run.bits;
            pels += run.pels;
            if (run.pels < 64) {
                if (pels == pageWidth) return true;
                black = !black;
            }
        }
        return false;
    }

private:
    const std::vector<uint8_t>& bytes;
    const bool lsb;
    size_t bit = 0;

    uint8_t byte(size_t index) const {
        if (index >= bytes.size()) return 0;
        return lsb ? reverseBits(bytes[index]) : bytes[index];
    }
};

struct Page {
    unsigned rows = 0;
    size_t endBit = 0;
    bool lsb = false;
};

inline Page scanPage(const std::vector<uint8_t>& input, bool lsb) {
    Scan scan(input, lsb);
    if (scan.marker() != Scan::Marker::eol) return {};
    Page page{0, 0, lsb};
    while (scan.peek(11)) {
        if (page.rows == maxRows || !scan.row()) return {};
        ++page.rows;
        page.endBit = scan.position();
        const auto next = scan.marker();
        if (next == Scan::Marker::invalid) return {};
        if (next == Scan::Marker::end) return page;
    }
    // Ignore the return-to-control EOLs and clear any fill beyond the last row.
    for (unsigned marker = 0; marker <= 6; ++marker) {
        const auto next = scan.marker();
        if (next == Scan::Marker::end) return page;
        if (next == Scan::Marker::invalid) return {};
    }
    return {};
}

inline std::vector<uint8_t> makeTiff(const std::vector<uint8_t>& input, bool fine, const Page& page) {
    constexpr unsigned entries = 16;
    constexpr uint32_t resolution = 8 + 2 + 12 * entries + 4;
    constexpr uint32_t stripOffset = resolution + 16;
    const uint32_t stripBytes = uint32_t((page.endBit + 7) / 8);
    std::vector<uint8_t> tiff;
    tiff.reserve(stripOffset + stripBytes);
    const auto put16 = [&](uint16_t value) {
        tiff.push_back(uint8_t(value));
        tiff.push_back(uint8_t(value >> 8));
    };
    const auto put32 = [&](uint32_t value) {
        put16(uint16_t(value));
        put16(uint16_t(value >> 16));
    };
    const auto tag = [&](uint16_t id, uint16_t type, uint32_t value, uint32_t count = 1) {
        put16(id);
        put16(type);
        put32(count);
        put32(value);
    };

    put16(0x4949);
    put16(42);
    put32(8);
    put16(entries);
    tag(254, 4, 2);                 // NewSubfileType: page
    tag(256, 4, pageWidth);
    tag(257, 4, page.rows);
    tag(258, 3, 1);                 // BitsPerSample
    tag(259, 3, 3);                 // Compression: CCITT Group 3
    tag(262, 3, 0);                 // PhotometricInterpretation: white is zero
    tag(266, 3, 1);                 // FillOrder: most significant bit first
    tag(273, 4, stripOffset);
    tag(277, 3, 1);                 // SamplesPerPixel
    tag(278, 4, page.rows);
    tag(279, 4, stripBytes);
    tag(282, 5, resolution);
    tag(283, 5, resolution + 8);
    tag(292, 4, 0);                 // T4Options: one-dimensional, no byte alignment
    tag(296, 3, 2);                 // ResolutionUnit: inches
    tag(297, 3, 0x00010000, 2);     // PageNumber: first of one
    put32(0);
    put32(204);
    put32(1);
    put32(fine ? 196 : 98);
    put32(1);
    for (uint32_t i = 0; i < stripBytes; ++i)
        tiff.push_back(page.lsb ? reverseBits(input[i]) : input[i]);
    if (const auto used = page.endBit & 7) tiff.back() &= uint8_t(0xffu << (8 - used));
    return tiff;
}

}  // namespace faxImage

inline bool saveFaxPage(const std::filesystem::path& folder, const std::vector<uint8_t>& data, bool fine,
                        std::filesystem::path& saved) {
    namespace fs = std::filesystem;
    saved.clear();
    if (data.empty() || data.size() > faxImage::maxBytes) return false;
    auto page = faxImage::scanPage(data, true);
    if (!page.rows) page = faxImage::scanPage(data, false);
    if (!page.rows) return false;

    std::error_code ec;
    fs::create_directories(folder, ec);
    if (ec) return false;
    fs::path temp;
    constexpr char prefix[] = ".frond-fax-";
    if (!frondStorage::createTemp(folder, prefix, temp)) return false;
    const auto name = "fax-" + temp.filename().string().substr(sizeof(prefix) - 1) + ".tif";
    frondStorage::removePath(temp);
    const auto directory = fs::canonical(folder, ec);
    if (ec) return false;
    const auto target = directory / name;
    const auto tiff = faxImage::makeTiff(data, fine, page);
    RawPrintFile file(target.string());
    if (RawPrintFile::Output(&file, tiff.data(), tiff.size()) != RawPrintJob::Publication::published)
        return false;
    saved = folder / name;
    return true;
}

}  // namespace sibo
