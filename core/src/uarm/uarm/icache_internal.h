//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr
#ifndef FROND_ICACHE_INTERNAL_H
#define FROND_ICACHE_INTERNAL_H

#include <cstring>

#include "icache.h"
#include "arm920_dcache.h"
#include "cputil.h"

#define CACHE_LINE_WIDTH_BITS 5
#define CACHE_INDEX_BITS 17

// THIS FILE IS ABSOLUTELY NOT ENDIAN SAFE!

#if (32 - CACHE_LINE_WIDTH_BITS - CACHE_INDEX_BITS <= 8)
    #define CACHE_TAG_TYPE uint_fast8_t
#else
    #define CACHE_TAG_TYPE uint_fast16_t
#endif

#define calculateIndex(va) ((va >> CACHE_LINE_WIDTH_BITS) & ~(0xffffffff << CACHE_INDEX_BITS))
#define calculateTag(va) (va >> (CACHE_LINE_WIDTH_BITS + CACHE_INDEX_BITS))
#define calculateLineIndex(va) (va & ~(0xffffffff << CACHE_LINE_WIDTH_BITS))
#define maskLine(va) (va & (0xffffffff << CACHE_LINE_WIDTH_BITS))

    #define DECODED_INSTRUCTION_TYPE uint32_t
    #define DECODED_BITS 0x03
    #define DECODED_BITS_ARM 0x02
    #define DECODED_BITS_THUMB 0x03
    #define DECODED_BITS_SHIFT 2

struct icacheline {
    uint8_t data[1 << CACHE_LINE_WIDTH_BITS];
    DECODED_INSTRUCTION_TYPE decoded[1 << (CACHE_LINE_WIDTH_BITS - 1)];
    uint32_t translatedThumbInstructions[1 << (CACHE_LINE_WIDTH_BITS - 1)];
    // Each decoded slot's charge (icacheCostSlot), written with it: read only while decoded is valid.
    uint16_t cost[1 << (CACHE_LINE_WIDTH_BITS - 1)];

    CACHE_TAG_TYPE tag;
    uint32_t revision;
    // icacheFetchKey when the line's fetch permission was last checked. A hit with another
    // key checks it again, so a line filled in one mode or under other permissions still
    // raises the prefetch abort a real fetch would.
    uint32_t fetchKey;
} __attribute__((aligned(8)));

struct icache {
    union {
        struct ArmMmu* mmu;
        struct ArmMpu* mpu;
    } memorySystem;
    struct ArmMem* mem;

    uint32_t revision;
    // Bumped whenever any line can change validity or contents (invalidation, refill), or
    // the fetch key may change (permissions, privilege). While it holds still, a line that
    // was valid stays valid and its fetch key current.
    uint32_t epoch;
    // Moves on when the MMU's TLB, domains, S or R change (mmuSetPermHook). Never 0.
    uint32_t permGen;
    bool xscale;
    bool arm926;
    bool arm920, arm920Enabled, arm920RoundRobin;
    // ARM710T: no I-cache of its own (the CPU's unified cache is a cost model only), so every fetch
    // translates and reads memory. Shares the continuation and decode memo fields with the ARM920T.
    bool arm710;
    void (*arm710FetchHook)(void* ctx, uint32_t va, bool cacheable);
    void* arm710FetchHookCtx;
    uint32_t arm920ContinuationPc, arm920Continuation[3];
    uint8_t arm920ContinuationFault[3];
    uint8_t arm920ContinuationCount;
    uint32_t arm920Random;
    uint8_t arm920Victim[128];
    // What an ARM fetch hit reads comes first, in the line's first 64-byte block.
    struct alignas(64) Arm920Line {
        uint32_t base;
        bool valid;
        // Exact's decode of the words, filled at a slot's first fetch (bit set in armDecoded or thumbDecoded) and
        // dropped when the words change (fill, load). Not saved.
        uint8_t armDecoded;
        uint16_t thumbDecoded;
        uint32_t words[8];
        uint16_t armCost[8];
        // A machine's own answers about each ARM slot's word (cpuArm920PeekStep): bits known, bits set, and bits
        // its Exact runner may run without asking (cpuArm920RunExact). Cleared with armDecoded. Not saved.
        uint8_t armNote[3];
        uint8_t arm926Quiet;  // Decoded ARM slots that only change registers and flags.
        uint32_t armExec[8];
        uint16_t thumbCost[16];
        uint32_t thumbExec[16], thumbInstr[16];
        uint32_t arm926JitSlots;  // ARM bits 0–7, Thumb bits 8–23. Valid bits 30 and 31.
    } arm920Lines[8][64];
    // Each line's base while it's valid, 1 (no base) while it isn't, so a whole-segment search reads 256 bytes
    // instead of the lines. Kept with valid and base wherever they change. Not saved.
    uint32_t arm920Tags[8][64];
    // Per segment, a bit for each line that may be valid or have a tag other than 1. A clear bit means the line is
    // invalid with tag 1, so a whole invalidate only visits the set bits. Not saved.
    uint64_t arm920Filled[8];
    ArmCpu* sa1100Cpu;
    bool sa1100HasLines;
    bool sa1100Late;  // cpuSa1100SetLate: the step's fetches go to the late model
    uint8_t sa1100Victim[16];
    // The line each segment's last fetch hit, looked at first. A segment never holds two valid lines
    // with one base, as a line is only filled after a search found none. Not saved.
    uint8_t arm920Recent[128];
    // The index a line with bits 15:5 of its base was last found or filled at, looked at after arm920Recent and
    // before the whole segment (bits 7:5 are the segment). Only a hint: it is checked against the line. Not saved.
    uint8_t arm920Hint[2048];
    // ARM920T: decode results by instruction word (ARM) or halfword (Thumb), direct mapped. The decode and the
    // charge slot only depend on the word and the cost setting; icacheSetCost drops them. Not saved.
    struct Arm920Decoded {
        uint32_t word, instr, decoded;
        uint16_t cost;
        bool valid;
    } arm920DecodedArm[4096], arm920DecodedThumb[2048];
    // A fetch runStep made just before the step (cpuPrefetchInstruction), answered again by the step's own
    // fetch of the same VA, size and mode with nothing run between. Not saved.
    // With arm920PrefetchDecoded the fetch was the inline hit's (cpuArm920PeekStep): the step takes the decode and
    // charge from arm920PrefetchLine's ARM slot.
    bool arm920Prefetched, arm920PrefetchPrivileged, arm920PrefetchDecoded;
    uint8_t arm920PrefetchSize;
    uint32_t arm920PrefetchVa, arm920PrefetchWord;
    // The line the prefetched word came from, or null when it came from outside the lines.
    Arm920Line* arm920PrefetchLine;
    // The ARMv4T fetch's last translation that the TLB answered (MMU on), with the MMU's tlbWrites, the
    // permGen and TTB it was made at. While they hold, mmuTranslate would answer the same from the same entry
    // with no side effects. Not saved.
    struct {
        uint32_t page, paPage, tlbWrites, permGen, ttp;
        bool privileged, cacheable, valid;
    } armV4Translation;
    // Earlier translations of the same kind by page (bits 15:12), each live under the same rule, so a fetch that
    // moves between a few pages finds its page again without mmuTranslate. A hit becomes armV4Translation. Not saved.
    struct ArmV4TranslationMemo {
        uint32_t page, paPage, tlbWrites, permGen, ttp;
        bool privileged, cacheable, valid;
    } armV4Translations[16];
    // ARM920T Fast: answers a fetch from the lean decode cache or a plain host page, or returns false for
    // the model to read it uncached. While set the model fills no lines. Not saved.
    bool (*arm920LeanWord)(void* ctx, uint32_t va, unsigned size, bool privileged, uint32_t* word);
    void* arm920LeanWordCtx;
    // The CPU's FCSE PID moves fetches below 32 MB to VA | PID on cores that wire it in.
    const uint32_t* fcsePid;
    const uint32_t* arm1136Control;
    uint32_t nextFetchBuffer;
    struct {
        uint32_t base;
        uint32_t words[8];
        uint32_t fetchKey;  // as icacheline's; 0 matches no key
#ifdef FROND_DYNARMIC
        // Fast only, not saved: the line's physical address (~0u when unknown, after a load)
        // and its host address while a store to it is watched (uncacheable RAM lines).
        uint32_t pa;
        const uint8_t* host;
#endif
    } fetchBuffers[2];
    // False while both fetch buffers are as a whole invalidate leaves them. Not saved.
    bool fetchBuffersUsed;
    struct icacheline cache[1 << CACHE_INDEX_BITS];
    // Cost model (xscale_cost.h): costOn charges costCore's table, otherwise every instruction costs 1.
    // lastCost is the charge slot of the instruction icacheFetch returned last. The memo caches armCost
    // by word for fetches that don't go through a line (the ARM920T's, uncached ones). Not saved.
    bool costOn;
    uint8_t costCore;
    uint16_t lastCost;
    struct {
        uint32_t word;
        uint8_t cost;
    } armCostMemo[1024];
#ifdef FROND_DYNARMIC
    // Called on every invalidation; size 0 means everything.
    void (*invalHook)(void* ctx, uint32_t va, uint32_t size, bool guest);
    void* invalHookCtx;
    // Fast only: watches the RAM line at pa for stores, returning its host address, or null
    // when it isn't RAM. Called for each fetch buffer filled from an uncacheable line.
    const uint8_t* (*fetchWatch)(void* ctx, uint32_t pa);
    void* fetchWatchCtx;
    bool fetchUnwatched;  // buffers loaded from a save, not watched yet
#endif
};

// A decoded slot's charge: the cost when its condition passes in bits 0-7, the condition in bits 8-11
// (14 when it has none). A failed condition costs 1.
static constexpr uint16_t icacheCostSlot(uint32_t cost, uint32_t cond) { return uint16_t(cost | (cond << 8)); }
static constexpr uint16_t ICACHE_COST_ONE = icacheCostSlot(1, 14);

// icacheArm920Branch for the interpreter's hot paths, inline so their callers need no call or stack frame.
static FORCE_INLINE void icacheArm920BranchInline(struct icache* ic) { ic->arm920ContinuationCount = 0; }

// The index of the segment's valid line with this base, or 64 when none holds it. A segment never holds two.
static FORCE_INLINE unsigned icacheArm920Find(const struct icache* ic, unsigned segment, uint32_t base) {
    const auto* tags = ic->arm920Tags[segment];
    if (!ic->sa1100Cpu) return arm920FindTag(tags, base);
    const unsigned half = (base & 0x100) ? 32 : 0;
    const unsigned found = arm920FindTag<32>(tags + half, base);
    return found == 64 ? found : half + found;
}

// icacheFetch's ARM fetch where the word is already held: a translation from the memo or the earlier translations,
// a cached line found by recent, hint or tag, and the slot decoded if it isn't yet, with the same changes icacheFetch
// makes. False, before any change but a memo update icacheFetch makes too, for a walk, an uncached page, a line
// fill, a misaligned pc, a prefetch, a continuation or lean words.
bool icacheArm920FetchHeld(struct icache* ic, uint32_t va, bool privileged, uint32_t* instr, uint32_t* decoded,
                           icache::Arm920Line** line);
// Fast can also fill a missing line from a known memory mapping at the current PC.
bool icacheArm926FetchHeld(struct icache*, uint32_t va, bool thumb, bool privileged, uint32_t* instr,
                          uint32_t* decoded, icache::Arm920Line** line, bool allowFill);

// Permissions and privilege a line's fetch was checked under.
static inline uint32_t icacheFetchKey(const struct icache* ic, bool privileged) {
    return (ic->permGen << 1) | (privileged ? 1 : 0);
}

// Misses, invalidations, alignment faults, new decodes and stale fetch keys use icacheFetch.
// Not for the ARM920T, which fetches every instruction through icacheFetch.
template <int size>
static FORCE_INLINE bool icacheFetchCached(struct icache* ic, uint32_t va, uint32_t key,
                                           uint32_t& instr, uint32_t& decoded, uint32_t& cost) {
    if (va & (size - 1)) return false;
    const auto* line = ic->cache + calculateIndex(va);
    if (line->revision != ic->revision || line->tag != calculateTag(va) || line->fetchKey != key)
        return false;
    const unsigned offset = calculateLineIndex(va);
    const uint32_t cached = line->decoded[offset >> 1];
    constexpr uint32_t kind = size == 4 ? DECODED_BITS_ARM : DECODED_BITS_THUMB;
    if ((cached & DECODED_BITS) != kind) return false;
    decoded = int32_t(cached) >> DECODED_BITS_SHIFT;
    cost = line->cost[offset >> 1];
    if constexpr (size == 4) std::memcpy(&instr, line->data + offset, sizeof(instr));
    else instr = line->translatedThumbInstructions[offset >> 1];
    return true;
}

#endif
