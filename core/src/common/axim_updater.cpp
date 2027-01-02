#include "axim_updater.h"

#include <algorithm>
#include <array>
#include <map>
#include <utility>

namespace aximUpdater {
namespace {

// Both the bootloader section and the OS are XORed with a key that repeats every
// 128 bytes from their start. The OS, and the X51's bootloader, then have every
// even byte of their first half traded with its mirror in the second.
constexpr size_t keyBytes = 128;
constexpr size_t tableCount = 4;

using Key = std::array<uint8_t, keyBytes>;

struct Section {
    size_t offset, bytes;
    bool swapped;
};

void transform(uint8_t* data, size_t size, const Key& key, bool swapped) {
    for (size_t i = 0; i < size; ++i) data[i] ^= key[i % keyBytes];
    if (swapped)
        for (size_t i = 0; i < size / 2; i += 2) std::swap(data[i], data[size - 1 - i]);
}

// The bootloader's padding shows its key. Swapping moves every even byte to the
// other end of the image, so the even and odd bytes of a block can come from
// different runs of padding. Each half of the key is the commonest one that
// repeats from one 128-byte block to the next. It is right or inverted, for 00 or FF.
bool paddingKey(const uint8_t* data, size_t size, Key& key) {
    for (size_t lane = 0; lane < 2; ++lane) {
        std::map<std::array<uint8_t, keyBytes / 2>, unsigned> runs;
        std::array<uint8_t, keyBytes / 2> previous{}, block{};
        for (size_t at = 0; at + keyBytes <= size; at += keyBytes) {
            for (size_t i = 0; i < block.size(); ++i) block[i] = data[at + 2 * i + lane];
            if (at && block == previous) ++runs[block];
            previous = block;
        }
        if (runs.empty()) return false;
        const auto& common = std::max_element(runs.begin(), runs.end(), [](const auto& a, const auto& b) {
                                 return a.second < b.second;
                             })->first;
        for (size_t i = 0; i < common.size(); ++i) key[2 * i + lane] = common[i];
    }
    return true;
}

// The OS key takes each of its 32 words from one of four tables, which sit
// together in the bootloader. The commonest byte of each OS column is its key
// byte, right or inverted, which is enough to find the tables and pick from them.
bool osKey(const std::vector<uint8_t>& loader, const uint8_t* os, Key& key) {
    std::vector<std::array<uint32_t, 256>> count(keyBytes);
    for (size_t at = 0; at < diskBytes; at += keyBytes)
        for (size_t i = 0; i < keyBytes; ++i) ++count[i][os[at + i]];
    Key common;
    for (size_t i = 0; i < keyBytes; ++i)
        common[i] = std::max_element(count[i].begin(), count[i].end()) - count[i].begin();

    const auto fits = [&](size_t entry, size_t word) {
        for (size_t i = word; i < word + 4; ++i) {
            const uint8_t differs = loader[entry + i] ^ common[i];
            if (differs != 0 && differs != 0xff) return false;
        }
        return true;
    };
    for (size_t tables = 0; tables + tableCount * keyBytes <= loader.size(); tables += 4) {
        size_t word = 0;
        for (; word < keyBytes; word += 4) {
            size_t table = 0;
            while (table < tableCount && !fits(tables + table * keyBytes, word)) ++table;
            if (table == tableCount) break;
        }
        if (word < keyBytes) continue;

        for (word = 0; word < keyBytes; word += 4) {
            uint64_t best = 0;
            for (size_t table = 0; table < tableCount; ++table) {
                const auto* entry = loader.data() + tables + table * keyBytes;
                uint64_t score = 0;
                for (size_t i = word; i < word + 4; ++i)
                    score += count[i][entry[i]] + count[i][entry[i] ^ 0xff];
                if (table && score <= best) continue;
                best = score;
                std::copy_n(entry + word, 4, key.begin() + word);
            }
        }
        return true;
    }
    return false;
}

}  // namespace

bool IsImageSize(size_t size) {
    return size == x50HeadBytes + diskBytes || size == x51HeadBytes + diskBytes;
}

bool Decode(std::vector<uint8_t>& image) {
    if (!IsImageSize(image.size())) return false;
    const size_t head = image.size() - diskBytes;
    const Section boot = head == x51HeadBytes ? Section{0x101, 0x100000, true} : Section{0x80, 0x40000, false};
    static_assert(0x101 + 0x100000 <= x51HeadBytes && 0x80 + 0x40000 <= x50HeadBytes);

    const auto* section = image.data() + boot.offset;
    Key padding;
    if (!paddingKey(section, boot.bytes, padding)) return false;
    // Either half of the padding may be 00 or FF.
    for (unsigned inverted = 0; inverted < 4; ++inverted) {
        Key candidate = padding;
        for (size_t i = 0; i < keyBytes; ++i)
            if (inverted & (1 << (i % 2))) candidate[i] ^= 0xff;
        std::vector<uint8_t> loader(section, section + boot.bytes);
        transform(loader.data(), loader.size(), candidate, boot.swapped);
        Key key;
        if (!osKey(loader, image.data() + head, key)) continue;
        image.erase(image.begin(), image.begin() + head);
        transform(image.data(), image.size(), key, true);
        return true;
    }
    return false;
}

}  // namespace aximUpdater
