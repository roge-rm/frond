#include "ce_lzx.h"

#include <algorithm>
#include <cstring>

namespace {
    constexpr unsigned positionSlots = 32, mainSymbols = 256 + positionSlots * 8, lengthSymbols = 249;

    uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24; }

    // Bits from 16 bit little endian words, high bit first. Zeros past the end.
    struct Bits {
        const uint8_t* data;
        size_t size, at = 0;
        uint32_t buffer = 0;
        unsigned count = 0;

        void fill() {
            while (count <= 16) {
                const uint32_t word = at + 1 < size ? data[at] | data[at + 1] << 8 : 0;
                at += 2;
                buffer |= word << (16 - count);
                count += 16;
            }
        }
        uint32_t get(unsigned bits) {
            if (!bits) return 0;
            if (bits > 16) {
                const uint32_t high = get(bits - 16);
                return high << 16 | get(16);
            }
            fill();
            const uint32_t value = buffer >> (32 - bits);
            buffer <<= bits;
            count -= bits;
            return value;
        }
    };

    // A canonical Huffman code, codes of one length in symbol order.
    struct Code {
        uint16_t counts[17], symbols[mainSymbols];

        void build(const uint8_t* lengths, unsigned n) {
            std::memset(counts, 0, sizeof counts);
            for (unsigned i = 0; i < n; ++i) ++counts[lengths[i]];
            uint16_t next[17]{};
            for (unsigned length = 2; length <= 16; ++length) next[length] = uint16_t(next[length - 1] + counts[length - 1]);
            for (unsigned i = 0; i < n; ++i)
                if (lengths[i]) symbols[next[lengths[i]]++] = uint16_t(i);
        }
        // The next symbol, -1 when the bits match none.
        int decode(Bits& bits) const {
            int code = 0, first = 0, index = 0;
            for (unsigned length = 1; length <= 16; ++length) {
                code |= int(bits.get(1));
                const int n = counts[length];
                if (code - first < n) return symbols[index + code - first];
                index += n;
                first = (first + n) << 1;
                code <<= 1;
            }
            return -1;
        }
    };

    // Code lengths, as differences from the last block's, through a code of their own.
    bool readLengths(Bits& bits, uint8_t* lengths, unsigned first, unsigned last) {
        uint8_t pre[20];
        for (auto& length : pre) length = uint8_t(bits.get(4));
        Code code;
        code.build(pre, 20);
        for (unsigned i = first; i < last;) {
            int symbol = code.decode(bits);
            unsigned run = 1;
            uint8_t value = 0;
            if (symbol < 0) return false;
            if (symbol == 17) run = bits.get(4) + 4;
            else if (symbol == 18) run = bits.get(5) + 20;
            else {
                if (symbol == 19) {
                    run = bits.get(1) + 4;
                    symbol = code.decode(bits);
                    if (symbol < 0 || symbol > 16) return false;
                }
                value = uint8_t((lengths[i] + 17 - symbol) % 17);
            }
            if (run > last - i) return false;
            while (run--) lengths[i++] = value;
        }
        return true;
    }

    // CAB LZX stores the operand of an x86 call (E8) as an address; this makes it an offset again.
    void undoCalls(uint8_t* out, size_t size, int32_t total) {
        for (size_t i = 0; i + 10 < size; ++i) {
            if (out[i] != 0xe8) continue;
            const int32_t at = int32_t(le32(out + i + 1)), here = int32_t(i);
            if (at >= -here && at < total) {
                const uint32_t offset = uint32_t(at >= 0 ? at - here : at + total);
                for (unsigned n = 0; n < 4; ++n) out[i + 1 + n] = uint8_t(offset >> (8 * n));
            }
            i += 4;
        }
    }

    bool decodeFrame(const uint8_t* in, size_t inSize, uint8_t* out, size_t size) {
        Bits bits{in, inSize};
        // The size for the x86 call translation, undone below.
        const int32_t calls = bits.get(1) ? int32_t(bits.get(32)) : 0;
        uint8_t main[mainSymbols]{}, lengths[lengthSymbols]{};
        Code mainCode, lengthCode, aligned;
        uint32_t recent[3] = {1, 1, 1};
        size_t done = 0;
        while (done < size) {
            const unsigned type = bits.get(3);
            const size_t block = bits.get(24);
            if (!block || block > size - done) return false;
            if (type == 3) {
                // Uncompressed: 1 to 16 bits to the next word, the three recent offsets, then the bytes.
                bits.fill();
                if (bits.count > 16) bits.at -= 2;
                bits.count = 0;
                bits.buffer = 0;
                const size_t odd = block & 1;
                if (bits.at > inSize || inSize - bits.at < 12 + block) return false;
                for (unsigned i = 0; i < 3; ++i) recent[i] = le32(in + bits.at + 4 * i);
                std::memcpy(out + done, in + bits.at + 12, block);
                bits.at += 12 + block + odd;
                done += block;
                continue;
            }
            if (type != 1 && type != 2) return false;
            if (type == 2) {
                uint8_t eight[8];
                for (auto& length : eight) length = uint8_t(bits.get(3));
                aligned.build(eight, 8);
            }
            if (!readLengths(bits, main, 0, 256) || !readLengths(bits, main, 256, mainSymbols)) return false;
            mainCode.build(main, mainSymbols);
            if (!readLengths(bits, lengths, 0, lengthSymbols)) return false;
            lengthCode.build(lengths, lengthSymbols);
            const size_t stop = done + block;
            while (done < stop) {
                int symbol = mainCode.decode(bits);
                if (symbol < 0) return false;
                if (symbol < 256) {
                    out[done++] = uint8_t(symbol);
                    continue;
                }
                symbol -= 256;
                size_t match = symbol & 7;
                if (match == 7) {
                    const int more = lengthCode.decode(bits);
                    if (more < 0) return false;
                    match += size_t(more);
                }
                match += 2;
                const unsigned slot = unsigned(symbol) >> 3;
                uint32_t offset;
                if (slot == 0) {
                    offset = recent[0];
                } else if (slot < 3) {
                    offset = recent[slot];
                    recent[slot] = recent[0];
                    recent[0] = offset;
                } else {
                    const unsigned extra = slot < 4 ? 0 : std::min(17u, slot / 2 - 1);
                    uint32_t base = 0;
                    for (unsigned i = 0; i < slot; ++i) base += 1u << (i < 4 ? 0 : std::min(17u, i / 2 - 1));
                    if (type == 2 && extra >= 3) {
                        const uint32_t high = bits.get(extra - 3) << 3;
                        const int low = aligned.decode(bits);
                        if (low < 0) return false;
                        offset = base - 2 + high + uint32_t(low);
                    } else {
                        offset = base - 2 + bits.get(extra);
                    }
                    recent[2] = recent[1];
                    recent[1] = recent[0];
                    recent[0] = offset;
                }
                if (!offset || offset > done || match > size - done) return false;
                for (; match; --match, ++done) out[done] = out[done - offset];
            }
        }
        if (calls) undoCalls(out, size, calls);
        return true;
    }
}

bool ceLzxDecode(const uint8_t* in, size_t inSize, uint8_t* out, size_t size) {
    size_t at = 0, done = 0;
    while (done < size) {
        if (inSize - at < 8) return false;
        const size_t packed = le32(in + at), unpacked = le32(in + at + 4);
        at += 8;
        if (!unpacked || unpacked > size - done || packed > inSize - at ||
            !decodeFrame(in + at, packed, out + done, unpacked))
            return false;
        at += packed;
        done += unpacked;
    }
    return true;
}
