#include "storage/ZaurusLcFonts.h"

#include "zip/miniz.h"

#include <cstddef>
#include <stdexcept>

namespace frondZaurusLcFonts {

namespace {

#include "storage/ZaurusLcFontsData.inc"

static_assert(sizeof lcFontSizes / sizeof *lcFontSizes == sizeof heights / sizeof *heights);

int base64Value(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

}  // namespace

std::vector<std::vector<uint8_t>> qpfs() {
    std::vector<uint8_t> packed;
    packed.reserve(lcFontPackedBytes);
    uint32_t bits = 0;
    int count = 0;
    for (const char* at = lcFontPacked; *at && *at != '='; ++at) {
        const int value = base64Value(*at);
        if (value < 0) throw std::runtime_error("damaged LC Font data");
        bits = bits << 6 | uint32_t(value);
        count += 6;
        if (count >= 8) {
            count -= 8;
            packed.push_back(uint8_t(bits >> count));
        }
    }
    size_t total = 0;
    for (const auto size : lcFontSizes) total += size;
    std::vector<uint8_t> all(total);
    mz_ulong length = mz_ulong(total);
    if (packed.size() != lcFontPackedBytes ||
        mz_uncompress(all.data(), &length, packed.data(), mz_ulong(packed.size())) != MZ_OK || length != total)
        throw std::runtime_error("damaged LC Font data");

    std::vector<std::vector<uint8_t>> out;
    size_t at = 0;
    for (const auto size : lcFontSizes) {
        out.emplace_back(all.begin() + ptrdiff_t(at), all.begin() + ptrdiff_t(at + size));
        at += size;
    }
    return out;
}

}  // namespace frondZaurusLcFonts
