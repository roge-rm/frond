#ifndef FROND_ARM920_DCACHE_H
#define FROND_ARM920_DCACHE_H

#include <cstdint>

#include "MMU.h"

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
    uint8_t victim[8];
    uint32_t random;
    // The lines each segment's last accesses hit, newest first, looked at before the whole segment. A segment
    // never holds two valid lines with one address, as a line is only filled after a search found none, so the
    // order lines are looked at in doesn't change what is found. Not saved.
    uint8_t recent[8][4];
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
    // Coherent only: check accepts every range inside the RAM region (reads and writes), so an access whose
    // 32-byte line is all in RAM goes straight to RAM, as access would after its checks.
    bool ramSupported;
    bool usesLines() const { return !(lean || coherent); }
    void reset();
    void retag();
    bool supported(uint32_t pa, uint32_t size, bool write);
    bool reject(uint32_t pa, uint32_t size, bool write);
    bool clean(Line& line);
    void invalidate();
    bool maintain(uint32_t operand, bool index, bool clean, bool invalidate);
    // A read from the newest way needs no guard callback or change to the replacement order.
    template <unsigned size>
    bool readRecent(uint32_t va, uint64_t translation, void* data) const {
        static_assert(size == 1 || size == 2 || size == 4);
        if (guard.active || !usesLines() || !MMU_TRANSLATE_RESULT_CACHEABLE(translation)) return false;
        const unsigned segment = (va >> 5) & 7;
        const auto& line = lines[segment][recent[segment][0] & 63];
        if (!line.valid || line.va != (va & ~31u) || line.bufferable != bool(MMU_TRANSLATE_RESULT_BUFFERABLE(translation)))
            return false;
        const uint32_t value = line.words[(va & 31) / 4] >> ((va & 3) * 8);
        if constexpr (size == 1) *static_cast<uint8_t*>(data) = value;
        if constexpr (size == 2) *static_cast<uint16_t*>(data) = value;
        if constexpr (size == 4) *static_cast<uint32_t*>(data) = value;
        return true;
    }
    Arm920DataResult access(uint32_t va, uint64_t translation, unsigned size, bool write,
                           void* data, bool enabled, bool roundRobin);
};

#endif
