#include "arm920_dcache.h"

#include <cstring>
#include "CPU.h"
#include "MMU.h"
#include "mem.h"
#include "mem_internal.h"
#include "mem_open_bus.h"

void Arm920DataCache::retag() {
    for (unsigned segment = 0; segment < 8; ++segment)
        for (unsigned index = 0; index < 64; ++index)
            tags[segment][index] = lines[segment][index].valid ? lines[segment][index].va : 1;
}

void Arm920DataCache::reset() {
    for (auto& segment : lines) for (auto& line : segment) line.valid = false;
    retag();
    std::memset(victim, 0, sizeof(victim));
    random = 1;
    guard = {};
}

bool Arm920DataCache::reject(uint32_t pa, uint32_t size, bool write) {
    if (guard.active) return false;
    guard = {pa, size, write, true};
    // End the interpreter call so the stop's pc is the access that tripped it.
    if (cpu) cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
    return false;
}

bool Arm920DataCache::supported(uint32_t pa, uint32_t size, bool write) {
    if (guard.active) return false;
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
    for (unsigned i = 0; i < 8; ++i) {
        if (!(line.dirty & (1u << (i / 4)))) continue;
        if (!memAccess<4, true>(mem, line.pa + i * 4, &line.words[i]))
            return reject(line.pa + i * 4, 4, true);
    }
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

template <bool arm926>
Arm920DataResult Arm920DataCache::access(uint32_t va, uint64_t translation, unsigned size,
                                        bool write, void* data, bool enabled, bool roundRobin) {
    if (guard.active) return Arm920DataResult::unsupported;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation);
    const bool cacheable = enabled && MMU_TRANSLATE_RESULT_CACHEABLE(translation);
    const bool bufferable = MMU_TRANSLATE_RESULT_BUFFERABLE(translation);
    constexpr unsigned ways = arm926 ? 4 : 64;
    const unsigned set = armCacheSet<arm926>(va);
    const unsigned wayBase = armCacheWayBase<arm926>(set);
    auto* segment = lines[set & 7] + wayBase;
    auto* tag = tags[set & 7] + wayBase;
    auto& last = recent[set];
    const uint32_t base = va & ~31u;
    Line* hit = nullptr;
    if (enabled && usesLines()) {
        unsigned found = ways;
        if constexpr (arm926) {
            if (cacheable) found = arm926FindTag(tag, base);
        } else {
            for (unsigned r = 0; r < 4; ++r)
                if (tag[last[r] & 63] == base) { found = last[r] & 63; break; }
            if (found == 64) {
                uint8_t& h = hint[(va >> 5) & 2047];
                if (tag[h & 63] == base) found = h & 63;
                else if ((found = arm920FindTag(tag, base)) != 64) h = uint8_t(found);
            }
        }
        if (found != ways) {
            hit = &segment[found];
            if constexpr (arm926) last[0] = uint8_t(found);
            else remember(last, uint8_t(found));
        }
    }
    // DDI0151C 4.3.2: changing C/B while a line is retained is a software error.
    if (hit && (!cacheable || hit->bufferable != bufferable)) {
        reject(pa, size, write);
        return Arm920DataResult::unsupported;
    }
    if (!cacheable && !bufferable) return Arm920DataResult::bypass;
    if (!(hit && !write) &&
        !supported(hit && write && bufferable ? hit->pa + (va & 31) : pa, size, write)) {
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
        if (!hit || !bufferable) {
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
            if (bufferable) hit->dirty |= 1u << (offset / 16);
        } else if (hit) {
            // Cache words have host integer order; guest data are little endian.
            for (unsigned i = 0; i < size; ++i) {
                const unsigned offset = (va & 31) + i;
                const unsigned shift = (offset & 3) * 8;
                auto& word = hit->words[offset / 4];
                word = (word & ~(0xffu << shift)) | (uint32_t((value >> (i * 8)) & 0xff) << shift);
                if (bufferable) hit->dirty |= 1u << (offset / 16);
            }
        }
        return Arm920DataResult::ok;
    }
    if (!cacheable) {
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
        const uint32_t nextRandom = random * 1664525u + 1013904223u;
        const unsigned index = (roundRobin ? victim[set] : nextRandom >> 24) & (ways - 1);
        auto& line = segment[index];
        if (!clean(line)) return Arm920DataResult::unsupported;
        uint32_t words[8];
        for (unsigned i = 0; i < 8; ++i) {
            if (!memAccess<4, false>(mem, (pa & ~31u) + i * 4, words + i)) {
                reject((pa & ~31u) + i * 4, 4, false);
                return Arm920DataResult::unsupported;
            }
        }
        line.va = va & ~31u;
        line.pa = pa & ~31u;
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
        if (roundRobin) ++victim[set]; else random = nextRandom;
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

template Arm920DataResult Arm920DataCache::access<false>(uint32_t, uint64_t, unsigned, bool, void*, bool, bool);
template Arm920DataResult Arm920DataCache::access<true>(uint32_t, uint64_t, unsigned, bool, void*, bool, bool);
