#ifndef FROND_ARM920_DCACHE_H
#define FROND_ARM920_DCACHE_H

#include <cstdint>
#if defined(__SSE2__)
#include <emmintrin.h>
#elif defined(__aarch64__)
#include <arm_neon.h>
#endif

#include "MMU.h"

// The index of the entry of a segment's 64 line tags that equals base, or 64. Valid lines hold their 32-byte
// aligned address and invalid ones 1, and a segment never holds two valid lines with one address, so at most one
// matches and the search order doesn't change the answer.
template <unsigned ways = 64>
static inline unsigned arm920FindTag(const uint32_t* tags, uint32_t base) {
    static_assert(ways == 32 || ways == 64);
#if defined(__SSE2__)
    const __m128i t = _mm_set1_epi32(int(base));
    const auto mask = [&](unsigned i) {
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(tags + i));
        return unsigned(_mm_movemask_ps(_mm_castsi128_ps(_mm_cmpeq_epi32(v, t))));
    };
    for (unsigned i = 0; i < ways; i += 16) {
        const unsigned m = mask(i) | mask(i + 4) << 4 | mask(i + 8) << 8 | mask(i + 12) << 12;
        if (m) return i + unsigned(__builtin_ctz(m));
    }
    return 64;
#elif defined(__aarch64__)
    const uint32x4_t t = vdupq_n_u32(base);
    for (unsigned i = 0; i < ways; i += 16) {
        const uint32x4_t c = vorrq_u32(vorrq_u32(vceqq_u32(vld1q_u32(tags + i), t), vceqq_u32(vld1q_u32(tags + i + 4), t)),
                                       vorrq_u32(vceqq_u32(vld1q_u32(tags + i + 8), t), vceqq_u32(vld1q_u32(tags + i + 12), t)));
        if (vmaxvq_u32(c))
            for (unsigned j = i; j < i + 16; ++j)
                if (tags[j] == base) return j;
    }
    return 64;
#else
    for (unsigned i = 0; i < ways; ++i)
        if (tags[i] == base) return i;
    return 64;
#endif
}

// ARM926 reuses the 512 cache lines, grouping consecutive sets of four ways within each row.
template <bool arm926>
constexpr unsigned armCacheSet(uint32_t va) {
    return (va >> 5) & (arm926 ? 127 : 7);
}

template <bool arm926>
constexpr unsigned armCacheWayBase(unsigned set) {
    return arm926 ? (set >> 3) * 4 : 0;
}

static inline unsigned arm926FindTag(const uint32_t* tags, uint32_t base) {
#if defined(__SSE2__)
    const auto matches = _mm_cmpeq_epi32(_mm_loadu_si128(reinterpret_cast<const __m128i*>(tags)),
                                         _mm_set1_epi32(int(base)));
    const unsigned mask = unsigned(_mm_movemask_ps(_mm_castsi128_ps(matches)));
    return mask ? unsigned(__builtin_ctz(mask)) : 4;
#elif defined(__aarch64__)
    const auto matches = vceqq_u32(vld1q_u32(tags), vdupq_n_u32(base));
    if (!vmaxvq_u32(matches)) return 4;
#endif
    for (unsigned way = 0; way < 4; ++way)
        if (tags[way] == base) return way;
    return 4;
}

struct ArmMem;
struct ArmCpu;
// A successful check promises ordinary, infallible backing accesses, without issuing one.
using Arm920MemoryCheck = bool (*)(void*, uint32_t, uint32_t, bool);
enum class Arm920DataResult { bypass, ok, unsupported };
struct Arm920DataGuard {
    uint32_t address, size;
    bool write, active;
};
struct Arm920DataCache {
    struct Line {
        uint32_t va, pa, words[8];
        uint8_t dirty;
        bool valid, bufferable;
    } lines[8][64];
    uint8_t victim[128];
    uint32_t random;
    // The lines each segment's last accesses hit, newest first, looked at before the whole segment. A segment
    // never holds two valid lines with one address, as a line is only filled after a search found none, so the
    // order lines are looked at in doesn't change what is found. Not saved.
    uint8_t recent[128][4];
    // The index a line with bits 15:5 of its address was last found or filled at, looked at after recent and
    // before the whole segment (bits 7:5 are the segment). Only a hint: it is checked against the line. Not saved.
    uint8_t hint[2048];
    // Each line's va while it's valid, 1 (no line address) while it isn't, so a whole-segment search reads 256
    // bytes instead of the lines. Kept with valid and va wherever they change (retag after a restore). Not saved.
    uint32_t tags[8][64];
    ArmMem* mem;
    Arm920MemoryCheck check;
    void* context;
    // Gets the reschedule when the guard trips. Set once at CP15 init.
    ArmCpu* cpu;
    Arm920DataGuard guard;
    // Fast and boards with coherent data memory both keep cacheable data in backing memory.
    bool lean, coherent;
    bool sa1100;
    bool sa110;
    bool sa1100BurstZeroBank;
    uint8_t saMiniVictim[8];
    // check accepts every range inside the RAM region (reads and writes): supported answers those itself, and
    // with coherent set an access whose 32-byte line is all in RAM goes straight to RAM, as access would after
    // its checks.
    bool ramSupported;
    // Spans check accepts every range inside (reads and writes), as lo, hi, lo, hi, kept current by the machine;
    // supported answers those itself. Null for none.
    const uint32_t* checkWindows;
    bool arm926ResidentRead;
    bool arm926BoardFast;  // ARM926 Fast slices with one clock per instruction.
    bool usesLines() const { return !(lean || coherent); }
    void reset();
    void retag();
    bool supported(uint32_t pa, uint32_t size, bool write);
    bool reject(uint32_t pa, uint32_t size, bool write);
    bool clean(Line& line);
    void invalidate();
    bool maintain(uint32_t operand, bool index, bool clean, bool invalidate);
    // A read from the newest way needs no guard callback or change to the replacement order.
    template <unsigned size, bool arm926 = false>
    bool readRecent(uint32_t va, uint64_t translation, void* data) const {
        static_assert(size == 1 || size == 2 || size == 4);
        if (guard.active || !usesLines() || !MMU_TRANSLATE_RESULT_CACHEABLE(translation)) return false;
        const unsigned set = sa110 ? (va >> 5) & 15 : armCacheSet<arm926>(va);
        const unsigned way = recent[set][0] & (arm926 ? 3 : sa110 ? 31 : 63);
        const unsigned wayBase = sa110 ? (set & 8) * 4 : armCacheWayBase<arm926>(set);
        const auto& line = lines[set & 7][wayBase + way];
        if (!line.valid || line.va != (va & ~31u) || line.bufferable != bool(MMU_TRANSLATE_RESULT_BUFFERABLE(translation)))
            return false;
        readResidentWord<size>(line, va, data);
        return true;
    }
    // The live descriptor has already allowed and classified this cacheable read.
    template <unsigned size>
    bool readArm926Resident(uint32_t va, bool bufferable, void* data) {
        if (guard.active || !usesLines()) return false;
        const unsigned set = armCacheSet<true>(va);
        const unsigned base = armCacheWayBase<true>(set);
        const uint32_t address = va & ~31u;
        const auto* validTags = tags[set & 7] + base;
        auto& newest = recent[set][0];
        unsigned way = newest & 3;
        if (validTags[way] != address) {
            way = arm926FindTag(validTags, address);
            if (way == 4) return false;
        }
        const auto& line = lines[set & 7][base + way];
        if (line.bufferable != bufferable) return false;
        newest = uint8_t(way);
        readResidentWord<size>(line, va, data);
        return true;
    }
    bool arm926Maintain(uint32_t operand, bool index, bool clean, bool invalidate);
    bool arm926TestClean(bool invalidate, bool& done);
    template <bool arm926 = false>
    Arm920DataResult access(uint32_t va, uint64_t translation, unsigned size, bool write,
                           void* data, bool enabled, bool roundRobin, bool writeBuffer = true);
    template <bool write>
    Arm920DataResult accessSa1100Word(uint32_t va, uint64_t translation, void* data, bool enabled, bool writeBuffer);

   private:
    template <unsigned size>
    static void readResidentWord(const Line& line, uint32_t va, void* data) {
        static_assert(size == 1 || size == 2 || size == 4);
        const uint32_t value = line.words[(va & 31) / 4] >> ((va & 3) * 8);
        if constexpr (size == 1) *static_cast<uint8_t*>(data) = value;
        if constexpr (size == 2) *static_cast<uint16_t*>(data) = value;
        if constexpr (size == 4) *static_cast<uint32_t*>(data) = value;
    }

    template <unsigned fixedSize = 0, int fixedWrite = -1, bool strongArm = false, bool arm926 = false>
    Arm920DataResult accessImpl(uint32_t va, uint64_t translation, unsigned size, bool write,
                                void* data, bool enabled, bool roundRobin, bool writeBuffer);
};

#endif
