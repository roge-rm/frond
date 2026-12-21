#include "arm920_dcache.h"

#include <cstring>
#include "CPU.h"
#include "arm926_jit_lines.h"
#include "MMU.h"
#include "mem.h"
#include "mem_internal.h"
#include "mem_open_bus.h"
#include "sa1100_cost.h"

void Arm920DataCache::retag() {
    cpuArm926ForgetDataLines(cpu);
    for (unsigned segment = 0; segment < 8; ++segment)
        for (unsigned index = 0; index < 64; ++index)
            tags[segment][index] = lines[segment][index].valid ? lines[segment][index].va : 1;
}

void Arm920DataCache::reset() {
    for (auto& segment : lines) for (auto& line : segment) line.valid = false;
    retag();
    std::memset(victim, 0, sizeof(victim));
    std::memset(saMiniVictim, 0, sizeof(saMiniVictim));
    random = 1;
    guard = {};
}

bool Arm920DataCache::reject(uint32_t pa, uint32_t size, bool write) {
    if (guard.active) return false;
    guard = {pa, size, write, true};
    cpuArm926ForgetDataLines(cpu);
    // End the interpreter call so the stop's pc is the access that tripped it.
    if (cpu) cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
    return false;
}

bool Arm920DataCache::supported(uint32_t pa, uint32_t size, bool write) {
    if (guard.active) return false;
    // The StrongARM memory controller supplies a burstable zero bank for cache replacement.
    if (sa1100 && !sa110 && pa >= 0xe0000000 && uint64_t(pa) + size <= 0xe8000000) return true;
    // check's answer for a range in RAM, without the call.
    if (ramSupported) {
        const ArmMemRegion& ram = mem->regions[REGION_RAM];
        if (size && ram.ub && ram.pa <= pa && uint64_t(pa) + size <= uint64_t(ram.ub)) return true;
    }
    if (const uint32_t* w = checkWindows) {
        const uint64_t end = uint64_t(pa) + size;
        if (size && ((w[0] <= pa && end <= w[1]) || (w[2] <= pa && end <= w[3]))) return true;
    }
    const bool ok = check ? check(context, pa, size, write) :
        memIsBufferRange(mem, pa, size, write);
    return ok || reject(pa, size, write);
}

bool Arm920DataCache::clean(Line& line) {
    if (!line.valid || !line.dirty) return true;
    // PA TAG is retained at allocation, independently of later page-table changes.
    for (unsigned half = 0; half < 2; ++half)
        if ((line.dirty & (1u << half)) && !supported(line.pa + half * 16, 16, true))
            return false;
    for (unsigned half = 0; half < 2; ++half) {
        if (!(line.dirty & (1u << half))) continue;
        const uint32_t pa = line.pa + half * 16;
        uint32_t* words = line.words + half * 4;
        if (sa1100 && memIsBufferRange(mem, pa, 16, true)) {
            uint64_t burst[] = {words[0] | uint64_t(words[1]) << 32, words[2] | uint64_t(words[3]) << 32};
            if (memAccess<16, true>(mem, pa, burst)) continue;
        }
        for (unsigned i = 0; i < 4; ++i)
            if (!memAccess<4, true>(mem, pa + i * 4, words + i)) return reject(pa + i * 4, 4, true);
    }
    if (sa1100)
        for (unsigned half = 0; half < 2; ++half)
            if (line.dirty & (1u << half)) cpuSa1100BusCharge(cpu, Sa1100Bus::writeback);
    line.dirty = 0;
    return true;
}

void Arm920DataCache::invalidate() {
    for (auto& segment : lines) for (auto& line : segment) line.valid = false;
    retag();
}

bool Arm920DataCache::maintain(uint32_t operand, bool index, bool cleaning, bool invalidating) {
    if (guard.active) return false;
    auto& segment = lines[(operand >> 5) & 7];
    // An index op names one line, bits 31:26.
    if (index) {
        auto& line = segment[operand >> 26];
        if (cleaning && !clean(line)) return false;
        if (invalidating) {
            line.valid = false;
            tags[(operand >> 5) & 7][operand >> 26] = 1;
        }
        return true;
    }
    for (unsigned i = 0; i < 64; ++i) {
        auto& line = segment[i];
        if (!line.valid || line.va != (operand & ~31u)) continue;
        if (cleaning && !clean(line)) return false;
        if (invalidating) {
            line.valid = false;
            tags[(operand >> 5) & 7][i] = 1;
        }
    }
    return true;
}

bool Arm920DataCache::arm926Maintain(uint32_t operand, bool index, bool cleaning, bool invalidating) {
    if (guard.active) return false;
    const unsigned set = armCacheSet<true>(operand);
    const unsigned base = armCacheWayBase<true>(set);
    const unsigned way = index ? operand >> 30 : arm926FindTag(tags[set & 7] + base, operand & ~31u);
    if (way == 4) return true;
    auto& line = lines[set & 7][base + way];
    if (cleaning && !clean(line)) return false;
    if (invalidating) {
        if (line.valid) cpuArm926ForgetDataLine(cpu, line.va);
        line.valid = false;
        tags[set & 7][base + way] = 1;
    }
    return true;
}

bool Arm920DataCache::arm926TestClean(bool invalidating, bool& done) {
    if (guard.active) return false;
    for (auto& segment : lines) {
        for (auto& line : segment) {
            if (!line.valid || !line.dirty) continue;
            done = false;
            return clean(line);
        }
    }
    if (invalidating) invalidate();
    done = true;
    return true;
}

// Puts index first in a segment's recent lines.
static inline void remember(uint8_t (&last)[4], uint8_t index) {
    if (last[0] == index) return;
    unsigned r = 1;
    while (r < 3 && last[r] != index) ++r;
    for (; r > 0; --r) last[r] = last[r - 1];
    last[0] = index;
}

template <unsigned fixedSize, int fixedWrite, bool strongArm, bool arm926>
Arm920DataResult Arm920DataCache::accessImpl(uint32_t va, uint64_t translation, unsigned width,
                                           bool store, void* data, bool enabled, bool roundRobin, bool writeBuffer) {
    const unsigned size = fixedSize ? fixedSize : width;
    const bool write = fixedWrite < 0 ? store : fixedWrite != 0;
    const bool isSa1100 = strongArm || sa1100;
    if (guard.active) return Arm920DataResult::unsupported;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation);
    const bool cacheable = enabled && MMU_TRANSLATE_RESULT_CACHEABLE(translation);
    const bool bufferable = MMU_TRANSLATE_RESULT_BUFFERABLE(translation);
    // SA-110 keeps two 32-way sets in each row of the shared cache storage.
    const unsigned ways = arm926 ? 4 : sa110 ? 32 : 64;
    const unsigned set = sa110 ? (va >> 5) & 15 : armCacheSet<arm926>(va);
    const unsigned wayBase = sa110 ? (set & 8) * 4 : armCacheWayBase<arm926>(set);
    auto* segment = lines[set & 7] + wayBase;
    auto* tag = tags[set & 7] + wayBase;
    auto& last = recent[set];
    const uint32_t base = va & ~31u;
    Line* hit = nullptr;
    if ((enabled || isSa1100) && usesLines()) {
        unsigned found = ways;
        if constexpr (arm926) {
            if (cacheable) found = arm926FindTag(tag, base);
        } else {
            const unsigned wayMask = ways - 1;
            found = last[0] & wayMask;
            if (tag[found] != base) {
                uint8_t& h = hint[(va >> 5) & 2047];
                if (isSa1100 && tag[h & wayMask] == base) {
                    found = h & wayMask;
                } else {
                    found = 64;
                    for (unsigned r = 1; r < 4; ++r)
                        if (tag[last[r] & wayMask] == base) { found = last[r] & wayMask; break; }
                    if (found == 64) {
                        if (tag[h & wayMask] == base) found = h & wayMask;
                        else {
                            found = isSa1100 ? arm920FindTag<32>(tag, base) : arm920FindTag(tag, base);
                            if (isSa1100 && !sa110 && found == 64) {
                                if (tag[32] == base) found = 32;
                                else if (tag[33] == base) found = 33;
                            }
                            if (found != 64) h = uint8_t(found);
                        }
                    }
                }
            }
        }
        if (found < ways) {
            hit = &segment[found];
            if constexpr (arm926) last[0] = uint8_t(found);
            else {
                if (isSa1100 && !sa110 && found >= 32) saMiniVictim[(va >> 5) & 7] = (found & 1) ^ 1;
                remember(last, uint8_t(found));
            }
        }
    }
    // DDI0151C 4.3.2: changing C/B while a line is retained is a software error.
    if (!isSa1100 && hit && (!cacheable || hit->bufferable != bufferable)) {
        reject(pa, size, write);
        return Arm920DataResult::unsupported;
    }
    if (!hit && isSa1100 && write)
        cpuSa1100BusCharge(cpu, writeBuffer && bufferable ? Sa1100Bus::bufferedWrite : Sa1100Bus::write);
    if (!hit && isSa1100 && !write && !cacheable) cpuSa1100BusCharge(cpu, Sa1100Bus::read);
    if (!hit && !cacheable && !bufferable) return Arm920DataResult::bypass;
    const bool writeBack = hit && (isSa1100 || bufferable);
    if (!(hit && !write) &&
        !supported(write && writeBack ? hit->pa + (va & 31) : pa, size, write)) {
        // An open bus always reads the bus value, even through a cacheable mapping.
        if (memIsOpenBus(mem, guard.address, guard.size)) {
            guard = {};
            return Arm920DataResult::bypass;
        }
        return Arm920DataResult::unsupported;
    }
    if (write) {
        uint64_t value;
        switch (size) {
            case 1: value = *static_cast<uint8_t*>(data); break;
            case 2: value = *static_cast<uint16_t*>(data); break;
            case 4: value = *static_cast<uint32_t*>(data); break;
            default: value = *static_cast<uint64_t*>(data); break;
        }
        // Read allocation only. Buffered writes drain synchronously to proved backing memory.
        if (!writeBack) {
            if (!memAccess(mem, pa, size, true, data)) {
                reject(pa, size, true);
                return Arm920DataResult::unsupported;
            }
        }
        if (hit && size <= 4 && !(va & (size - 1))) {
            // An aligned access within one word: the same bytes as the loop below.
            const unsigned offset = va & 31, shift = (offset & 3) * 8;
            const uint32_t mask = size == 4 ? ~0u : ((1u << (size * 8)) - 1) << shift;
            auto& word = hit->words[offset / 4];
            word = (word & ~mask) | ((uint32_t(value) << shift) & mask);
            if (writeBack) hit->dirty |= 1u << (offset / 16);
        } else if (hit) {
            // Cache words have host integer order; guest data are little endian.
            for (unsigned i = 0; i < size; ++i) {
                const unsigned offset = (va & 31) + i;
                const unsigned shift = (offset & 3) * 8;
                auto& word = hit->words[offset / 4];
                word = (word & ~(0xffu << shift)) | (uint32_t((value >> (i * 8)) & 0xff) << shift);
                if (writeBack) hit->dirty |= 1u << (offset / 16);
            }
        }
        return Arm920DataResult::ok;
    }
    if (!hit && !cacheable) {
        if (!memAccess(mem, pa, size, false, data)) {
            reject(pa, size, false);
            return Arm920DataResult::unsupported;
        }
        return Arm920DataResult::ok;
    }
    if (!hit) {
        if (!supported(pa & ~31u, 32, false)) return Arm920DataResult::unsupported;
        if (!usesLines()) {
            if (!memAccess(mem, pa, size, false, data)) {
                reject(pa, size, false);
                return Arm920DataResult::unsupported;
            }
            return Arm920DataResult::ok;
        }
        uint32_t nextRandom = random * 1664525u + 1013904223u;
        const unsigned index = isSa1100 ? (sa110 || bufferable ? victim[set] & 31 : 32 + saMiniVictim[set & 7])
                                      : (roundRobin ? victim[set] : nextRandom >> 24) & (ways - 1);
        auto& line = segment[index];
        if (!clean(line)) return Arm920DataResult::unsupported;
        uint32_t words[8];
        const uint32_t basePa = pa & ~31u;
        const bool zeroBank = sa1100BurstZeroBank && basePa >= 0xe0000000 && basePa < 0xe8000000;
        alignas(uint64_t) uint64_t burst[4];
        if (isSa1100 && (zeroBank || memIsBufferRange(mem, basePa, sizeof burst, false)) &&
            memAccess<32, false>(mem, basePa, burst)) {
            for (unsigned i = 0; i < 4; ++i) {
                words[2 * i] = uint32_t(burst[i]);
                words[2 * i + 1] = uint32_t(burst[i] >> 32);
            }
        } else {
            for (unsigned i = 0; i < 8; ++i) {
                if (!memAccess<4, false>(mem, basePa + i * 4, words + i)) {
                    reject(basePa + i * 4, 4, false);
                    return Arm920DataResult::unsupported;
                }
            }
        }
        if constexpr (arm926) {
            if (line.valid) cpuArm926ForgetDataLine(cpu, line.va);
        }
        line.va = va & ~31u;
        line.pa = basePa;
        std::memcpy(line.words, words, sizeof(words));
        line.dirty = 0;
        line.bufferable = bufferable;
        line.valid = true;
        tag[index] = line.va;
        if constexpr (arm926) last[0] = uint8_t(index);
        else {
            remember(last, uint8_t(index));
            hint[(va >> 5) & 2047] = uint8_t(index);
        }
        if (isSa1100) {
            if (sa110 || bufferable) ++victim[set]; else saMiniVictim[set & 7] ^= 1;
            cpuSa1100BusCharge(cpu, Sa1100Bus::fill);
        } else if (roundRobin) ++victim[set]; else random = nextRandom;
        hit = &line;
    }
    uint64_t value = 0;
    if (size <= 4 && !(va & (size - 1))) {
        const unsigned offset = va & 31;
        const uint32_t word = hit->words[offset / 4] >> ((offset & 3) * 8);
        value = size == 4 ? word : word & ((1u << (size * 8)) - 1);
    } else {
        for (unsigned i = 0; i < size; ++i) {
            const unsigned offset = (va & 31) + i;
            value |= uint64_t(uint8_t(hit->words[offset / 4] >> ((offset & 3) * 8))) << (i * 8);
        }
    }
    switch (size) {
        case 1: *static_cast<uint8_t*>(data) = value; break;
        case 2: *static_cast<uint16_t*>(data) = value; break;
        case 4: *static_cast<uint32_t*>(data) = value; break;
        default: *static_cast<uint64_t*>(data) = value; break;
    }
    return Arm920DataResult::ok;
}

template <bool arm926>
Arm920DataResult Arm920DataCache::access(uint32_t va, uint64_t translation, unsigned size, bool write,
                                        void* data, bool enabled, bool roundRobin, bool writeBuffer) {
    return accessImpl<0, -1, false, arm926>(va, translation, size, write, data, enabled, roundRobin, writeBuffer);
}

template Arm920DataResult Arm920DataCache::access<false>(uint32_t, uint64_t, unsigned, bool, void*, bool, bool, bool);
template Arm920DataResult Arm920DataCache::access<true>(uint32_t, uint64_t, unsigned, bool, void*, bool, bool, bool);

template <bool write>
Arm920DataResult Arm920DataCache::accessSa1100Word(uint32_t va, uint64_t translation, void* data, bool enabled,
                                                  bool writeBuffer) {
    return accessImpl<4, write, true>(va, translation, 4, write, data, enabled, false, writeBuffer);
}

template Arm920DataResult Arm920DataCache::accessSa1100Word<false>(uint32_t, uint64_t, void*, bool, bool);
template Arm920DataResult Arm920DataCache::accessSa1100Word<true>(uint32_t, uint64_t, void*, bool, bool);
