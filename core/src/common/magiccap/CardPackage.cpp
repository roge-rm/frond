#include "CardPackage.h"

#include "CPCrc.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <string_view>
#include <utility>

namespace MagicCap {
namespace {

constexpr uint32_t cardSize = 4u << 20;
constexpr uint32_t packageOffset = 0x124;
constexpr uint32_t cardRecordsSize = 0x4120;
constexpr uint32_t recordAddress = 0x80000000;
constexpr uint32_t headerStart = 0x20;
constexpr uint32_t headerCrc = 0x3c;

uint32_t ReadWord(const std::vector<uint8_t>& bytes, uint32_t at) {
    return uint32_t(bytes[at]) << 24 | uint32_t(bytes[at + 1]) << 16 |
           uint32_t(bytes[at + 2]) << 8 | bytes[at + 3];
}

void WriteWords(std::vector<uint8_t>& bytes, uint32_t at, std::initializer_list<uint32_t> words) {
    auto next = bytes.begin() + at;
    for (const auto word : words) {
        *next++ = word >> 24;
        *next++ = word >> 16;
        *next++ = word >> 8;
        *next++ = word;
    }
}

}  // namespace

bool WrapPackage(const std::vector<uint8_t>& package, std::vector<uint8_t>& card) {
    if (package.size() < 0x40 || package.size() > 0x1f0000 || package.size() % 4 ||
        ReadWord(package, 0x10) != package.size() || ReadWord(package, 0x14) >= package.size() ||
        !std::all_of(package.begin(), package.begin() + 16, [](uint8_t byte) { return byte == 0; }))
        return false;

    const uint32_t length = package.size();
    const uint32_t records = packageOffset + length;
    const uint32_t end = records + cardRecordsSize;
    const uint32_t freeBytes = cardSize - (2 * end - 0x110);
    // Give different package images distinct creation times in the Mac epoch.
    const uint32_t creationTime = 0xe7000000 | (crc::CRC32(package.data(), length) & 0x00ffffff);

    // The CIS points at the metacluster at 0x70. The package is kept in its original form as cluster 7.
    std::vector<uint8_t> output(cardSize, 0xff);
    std::fill(output.begin(), output.begin() + end, 0);
    WriteWords(output, 0x00, {0x12ffffff, 0x0cff00ff, 0x00ff00ff, 0x13034349, 0x53010200,
                              0xff150704, 0x01000000, 0x00ffa020, 0x474d4d43, 0x00010001,
                              0x52414d43, 0x70, creationTime, 2, 1, 0, 0x402d0000,
                              0, 0x00000100});
    // Magic Cap uses the reflected CRC with zero initial and final masks.
    constexpr std::array<uint8_t, headerCrc - headerStart> zeroHeader{};
    WriteWords(output, headerCrc, {crc::CRC32(output.data() + headerStart, zeroHeader.size()) ^
                                   crc::CRC32(zeroHeader.data(), zeroHeader.size())});
    constexpr std::string_view identity{"Frond\0Magic Cap PC Card\0", 24};
    std::copy(identity.begin(), identity.end(), output.begin() + 0x4b);
    output[0x6f] = 0xff;
    WriteWords(output, 0x70, {cardSize - end + 0x94, 0x00060088, 0x70, 0, 0, freeBytes,
                              end - 0x88, cardSize - end + 0x88, end - 0xd0, 0,
                              0xfffff, 0x01000003, 0x00070000, 0, 0x0100000d, 0xffff, 0x0d});
    WriteWords(output, 0xc0, {0x1c, 0x001a0080, 0x01000003, 0, 0, 0, 0x8000});
    WriteWords(output, 0xdc, {0x14, 0x001b0080, 0x01000004, 0, 0});
    WriteWords(output, 0xf0, {0x14, 0x00170080, 0x01000005, 0, 0});
    WriteWords(output, 0x104, {0x14, 0x001d0080, 0x01000006, 1, 0xb0000005});
    WriteWords(output, 0x118, {length + 12, 0x00030088, 0x01000007});
    std::copy(package.begin(), package.end(), output.begin() + packageOffset);

    // Card record, persistent and transient allocation blocks, label, and metacluster index.
    WriteWords(output, records, {0x34, 0x00710082, 10, 0, 0xefd1, 0, 0xefd1, 0,
                                  0x40000000, 0, creationTime, 8, 9});
    WriteWords(output, records + 0x34, {0x280c, 0x002f0080, 8});
    WriteWords(output, records + 0x2840, {0x180c, 0x002f0080, 9});
    WriteWords(output, records + 0x404c, {0x2c, 0x000a0080, 1});
    WriteWords(output, records + 0x4074, {0x1c, 0x1c, 0x00a20080, 0x0100000d, 1, 11,
                                          1, 10, 0x38, 0x000a0380, 11, 1});
    WriteWords(output, records + 0x40b8, {9, 0x1c});
    constexpr std::string_view label{"\x05" "Frond"};
    std::copy(label.begin(), label.end(), output.begin() + records + 0x40c0);
    WriteWords(output, records + 0x40cc,
               {0x48, 0xffff0080, 0, 0x30, 8, recordAddress | (records + 0x3fd0), 0,
                recordAddress | 0x44, recordAddress | 0x60, recordAddress | 0x74,
                recordAddress | 0x88, recordAddress | 0x9c, recordAddress | (records - 0x48),
                recordAddress | (records + 0x27c4), recordAddress | (records - 0x7c),
                recordAddress | (records + 0x4018), 8, recordAddress | (records + 0x3ffc),
                recordAddress | freeBytes});

    card = std::move(output);
    return true;
}

}  // namespace MagicCap
