//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "MMU.h"
#include "MMU_internal.h"
#include "arm1136_tlb.h"
#include "arm920_state.h"

#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "mem.h"
#include "mem_internal.h"
#include "savestate/savestateAll.h"

#define TRANSLATE_RESULT_FAULT(fsr) ((1ull << 63) | ((uint64_t)(fsr) << 32))

#define SAVESTATE_VERSION 0

// Build the ARM926 TLB access masks when the guest changes DACR or S/R.
static void mmuPrvArm926Access(ArmMmu* mmu) {
    for (unsigned write = 0; write < 2; ++write) {
        for (unsigned privileged = 0; privileged < 2; ++privileged) {
            uint64_t client = 0;
            for (unsigned ap = 0; ap < 4; ++ap)
                if (apAllows(mmu, ap, privileged, write)) client |= uint64_t(1) << ap;
            uint64_t mask = 0;
            for (unsigned domain = 0; domain < 16; ++domain) {
                const unsigned access = (mmu->domainCfg >> (domain * 2)) & 3;
                if (access & 1) mask |= (access == 3 ? 15 : client) << (domain * 4);
            }
            mmu->arm926Access[write][privileged] = mask;
        }
    }
}

static void mmuPrvPermChanged(struct ArmMmu *mmu) {
    hostTlbFlush(&mmu->mem->hostTlb);
    if (mmu->permChanged) mmu->permChanged(mmu->permChangedCtx);
}

void mmuSetPermHook(struct ArmMmu *mmu, void (*hook)(void *), void *ctx) {
    mmu->permChanged = hook;
    mmu->permChangedCtx = ctx;
}

// Every entry from an earlier gen is dead. Gen 0 is never current, so a wrap clears them all once.
static void mmuPrvNextGen(struct ArmMmu *mmu) {
    if (++mmu->gen == 0) {
        for (size_t i = 0; i < TLB_SIZE; i++) mmu->tlb[i].gen = 0;
        mmu->gen = 1;
    }
}

void mmuTlbFlush(struct ArmMmu *mmu) {
    mmu->tlbWrites++;
    mmuPrvPermChanged(mmu);
    mmu->flushes++;
    mmu->revision = mmu->revision % 15 + 1;
    mmuPrvNextGen(mmu);
    if (mmu->arm1136.enabled) {
        for (auto& entry : mmu->arm1136.tlb) entry.offsetMask = 0;
        std::memset(mmu->arm1136.sectionSlots, 0, sizeof(mmu->arm1136.sectionSlots));
    }
}

void mmuTlbInvalidate(struct ArmMmu *mmu) {
    mmu->tlbWrites++;
    hostTlbFlushGuestTlb(&mmu->mem->hostTlb);
    if (mmu->permChanged) mmu->permChanged(mmu->permChangedCtx);
    mmu->flushes++;
    mmu->revision = mmu->revision % 15 + 1;
    mmuPrvNextGen(mmu);
    if (mmu->arm1136.enabled) {
        for (auto& entry : mmu->arm1136.tlb) entry.offsetMask = 0;
        std::memset(mmu->arm1136.sectionSlots, 0, sizeof(mmu->arm1136.sectionSlots));
    }
}

void mmuReset(struct ArmMmu *mmu) {
    mmu->transTablPA = MMU_DISABLED_TTP;
    mmu->dcOn = 0;
    mmu->staleOn = 0;
    mmu->staleTtb = 0;
    mmuTlbFlush(mmu);
}

struct ArmMmu *mmuInit(struct ArmMem *mem, bool xscaleMode) {
    struct ArmMmu *mmu = (struct ArmMmu *)malloc(sizeof(*mmu));

    if (!mmu) ERR("cannot alloc MMU");

    memset(mmu, 0, sizeof(*mmu));
    mmu->mem = mem;
    mmu->xscale = xscaleMode;
    mmuReset(mmu);

    return mmu;
}

bool mmuIsOn(struct ArmMmu *mmu) { return mmu->transTablPA != MMU_DISABLED_TTP; }

void mmuSetArm920Z22BootCompatibility(ArmMmu* mmu, bool enabled) { mmu->arm920Z22BootCompatibility = enabled; }
bool mmuArm920Z22BootCompatibility(const ArmMmu* mmu) { return mmu->arm920Z22BootCompatibility; }

static inline bool tableWordInRam(const ArmMemRegion& ram, uint32_t addr) {
    return addr >= ram.pa && addr < ram.ub && ram.ub - addr >= sizeof(uint32_t);
}

// checkRead false skips the permission check for reads (inspection). access, if given, gets
// adr's domain << 2 | AP, and uniform whether the rest of its 4K page has the same AP.
template <bool memoizeSubpage = false>
static FORCE_INLINE MMUTranslateResult translateAndCache(struct ArmMmu *mmu, uint32_t adr,
                                                         bool priviledged, bool write, bool inspect = false,
                                                         bool checkRead = true, uint8_t *access = nullptr,
                                                         bool *uniformP = nullptr, MmuCodeWalkMemo *memo = nullptr,
                                                         const uint8_t *(*host)(void *, uint32_t) = nullptr,
                                                         void *hostCtx = nullptr,
                                                         SubpageWriteMemo *subpage = nullptr, bool fill = true) {
    bool c = false, b = false, x = false;
    bool section = false, coarse = true, pxa_tex_page = false;
    uint32_t va, paPage = 0, sz, t, pa;
    int_fast16_t i;
    uint_fast8_t dom, ap = 0;
    bool uniform = true;
    uint8_t fsr;
    MMUTranslateResult result;

    unsigned subpageWords = 0;
    const auto readTable = [&](uint32_t pa, uint32_t* dest) {
        const bool ok = (!inspect || memIsBufferRange(mmu->mem,pa,4,false)) &&
                        memAccess<4,false>(mmu->mem,pa,dest);
        // A word that failed, isn't plain memory or doesn't read the same there can't be checked later.
        if (memo && memo->n != 0xff) {
            const uint8_t *h = ok && memo->n < 10 ? host(hostCtx, pa) : nullptr;
            uint32_t v;
            if (h && (memcpy(&v, h, 4), v == *dest)) {
                memo->word[memo->n] = h;
                memo->pa[memo->n] = pa;
                memo->value[memo->n++] = v;
            } else {
                memo->n = 0xff;
            }
        }
        if constexpr (memoizeSubpage) {
            if (subpage) {
                if (ok && tableWordInRam(mmu->mem->regions[REGION_RAM], pa)) {
                    subpage->tableAddress[subpageWords] = pa;
                    subpage->tableWord[subpageWords++] = *dest;
                } else {
                    subpage = nullptr;
                }
            }
        }
        return ok;
    };
    // read first level table
    if (mmu->transTablPA & 3) return TRANSLATE_RESULT_FAULT(0x01);  // alignment fault

    if (!readTable(mmu->transTablPA + ((adr & 0xFFF00000ul) >> 18), &t))
        return TRANSLATE_RESULT_FAULT(0x0C);

    dom = (t >> 5) & 0x0F;
    switch (t & 3) {
        case 0:  // fault
            // ARM610 Table 10 and ARM710a Table 9-4, note 2: an invalid entry still supplies the domain.
            return TRANSLATE_RESULT_FAULT(0x05 | (mmu->sectionFaultDomain ? dom << 4 : 0));

        case 1:  // coarse pagetable

            t &= 0xFFFFFC00UL;
            t += (adr & 0x000FF000UL) >> 10;
            break;

        case 2:  // 1MB section

            paPage = t & 0xFFF00000UL;
            va = adr & 0xFFF00000UL;
            sz = 1UL << 20;
            ap = (t >> 10) & 3;
            c = !!(t & 0x08);
            b = !!(t & 0x04);
            x = mmu->xscale && (t & 0x1000);
            section = true;
            goto translated;

        case 3:  // fine page table

            // Reserved on the ARM710T: a section translation fault.
            if (mmu->arm710) return TRANSLATE_RESULT_FAULT(0x05 | (mmu->sectionFaultDomain ? dom << 4 : 0));
            coarse = false;
            t &= 0xFFFFF000UL;
            t += (adr & 0x000FFC00UL) >> 8;
            break;
    }

    // read second level table
    if (!readTable(t, &t)) {
        return TRANSLATE_RESULT_FAULT(0x0E | (dom << 4));
    }

    c = !!(t & 0x08);
            b = !!(t & 0x04);

    switch (t & 3) {
        case 0:  // fault
            return TRANSLATE_RESULT_FAULT(0x07 | (dom << 4));

        case 1:  // 64K mapping
            x = mmu->xscale && (t & 0x1000);

            paPage = t & 0xFFFF0000UL;
            va = adr & 0xFFFF0000UL;
            sz = 65536UL;
            ap = (adr >> 14) & 3;  // in "ap" store which AP we need [of the 4]

            break;

        case 2:  // 4K mapping (1K effective thenks to having 4 AP fields)

            ap = (adr >> 10) & 3;  // in "ap" store which AP we need [of the 4]

        page_size_4k:
            paPage = t & 0xFFFFF000UL;
            va = adr & 0xFFFFF000UL;
            sz = 4096;
            break;

        case 3:  // 1K mapping

            if (coarse) {
                // Reserved on the ARM710T: a page translation fault in the table's domain.
                if (mmu->arm710) return TRANSLATE_RESULT_FAULT(0x07 | (dom << 4));
                if (mmu->xscale) {
                    pxa_tex_page = true;
                    x = t & 0x40;
                    ap = 0;
                    goto page_size_4k;
                } else {
                    fprintf(stderr, "invalid coarse page table entry\r\n");
                    return TRANSLATE_RESULT_FAULT(0x07);
                }
            }

            paPage = t & 0xFFFFFC00UL;
            va = adr & 0xFFFFFC00UL;
            ap = (t >> 4) & 3;  // in "ap" store the actual AP [and skip quarter-page resolution
                                // later using the goto]
            sz = 1024;
            uniform = false;
            goto translated;
    }

    // handle 4 AP sections

    i = (t >> 4) & 0xFF;
    if (pxa_tex_page ||
        ((i & 0x0F) == (i >> 4) &&
         (i & 0x03) == ((i >> 2) & 0x03)))  // if all domains are the same, add the whole thing
        ap = (t >> 4) & 3;

    else {  // take the quarter that is the one we need

        uniform = false;
        sz /= 4;
        paPage += ((uint32_t)ap) * sz;
        va += ((uint32_t)ap) * sz;
        ap = (t >> (4 + 2 * ap)) & 3;
    }

translated:
    pa = (adr - va) + paPage;

    if (!inspect && fill && sz > 1024) {
        mmu->tlbWrites++;
        // The host TLB holds pages with a live entry, and pages of 1 KB subpages the lean path filled whole
        // (never in the TLB; Fast keeps those until a TLB flush even if the guest edits their entry). The
        // walked page's own entry is dead, so a flush is needed only when a live entry (another page of a
        // 64 KB page or section) changes.
        // Entries are filled as whole 8-byte words: the entry for the first page, and the same with pa one
        // more for each page on (pa is the low bits of the second word, and a 64 KB page or section never
        // carries out of it). A plain loop the compiler can vectorize, as a section is 256 entries.
        struct TlbEntry proto = {}, next = {};
        proto.gen = next.gen = mmu->gen;
        proto.ap = next.ap = ap;
        proto.c = next.c = c;
        proto.b = next.b = b;
        proto.x = next.x = x;
        proto.domain = next.domain = dom;
        proto.section = next.section = section;
        proto.pa = paPage >> 12;
        next.pa = (paPage >> 12) + 1;
        struct TlbEntry fields = {};  // every bit the fields use, to leave any padding out of the compare
        fields.gen = ~0u;
        fields.pa = 0xfffff;
        fields.ap = 3;
        fields.domain = 15;
        fields.c = fields.section = fields.b = fields.x = 1;
        uint64_t want, step, mask;
        memcpy(&want, &proto, 8);
        memcpy(&step, &next, 8);
        memcpy(&mask, &fields, 8);
        step -= want;
        const uint32_t pages = sz >> 12, gen = mmu->gen;
        struct TlbEntry *entries = mmu->tlb + (va >> 12);
        uint64_t replacedAny = 0;
        uint32_t n = 0;
        if (pages >= 2 && !uint32_t(step)) {
            // Two entries at a time as four 32-bit lanes (gen, fields): SSE2 and NEON have every op used.
            typedef uint32_t V4 __attribute__((vector_size(16)));
            const uint32_t w0 = uint32_t(want >> 32), s0 = uint32_t(step >> 32), m = uint32_t(mask >> 32);
            const V4 masks = {~0u, m, ~0u, m}, steps = {0, 2 * s0, 0, 2 * s0};
            V4 wants = {gen, w0, gen, w0 + s0}, any = {};
            for (; n + 2 <= pages; n += 2, wants += steps) {
                V4 old;
                memcpy(&old, entries + n, 16);
                const V4 same = (old & masks) == wants;
                // Lanes 0 and 2: the entry was live and its fields differ.
#if defined(__clang__)
                const V4 swapped = __builtin_shufflevector(same, same, 1, 0, 3, 2);
#else
                const V4 swapped = __builtin_shuffle(same, V4{1, 0, 3, 2});
#endif
                any |= same & ~swapped;
                memcpy(entries + n, &wants, 16);
            }
            replacedAny = any[0] | any[2];
            want += uint64_t(n) * step;
        }
        for (; n < pages; n++, want += step) {
            uint64_t old;
            memcpy(&old, entries + n, 8);
            replacedAny |= uint64_t(uint32_t(old) == gen) & uint64_t((old & mask) != want);
            memcpy(entries + n, &want, 8);
        }
        const bool replaced = replacedAny != 0;
        bool watched = false;
        if (mmu->fillWatch) {
            uint8_t any = 0;
            for (uint32_t n = 0; n < pages; n++) any |= mmu->fillWatch[(va >> 12) + n];
            watched = any != 0;
        }
        if (watched) mmu->watchedFillPage[mmu->watchedFills++ & 7] = (va >> 12) | ((sz >> 12) - 1) << 20;
        if (replaced) hostTlbFlush(&mmu->mem->hostTlb);
    }

    if (access) {
        *access = uint8_t((dom << 2) | ap);
        *uniformP = uniform;
    }

    result = pa;
    if (c) result |= (1ull << 62);
    if (b) result |= (1ull << 61);
    if (x) result |= (1ull << 60);

    if constexpr (memoizeSubpage) {
        if (subpage && sz == 1024 && subpageWords == 2) {
            subpage->ttb = mmu->transTablPA;
            subpage->subpage = va;
            subpage->base = result & ~1023ull;
            subpage->ap = ap;
            subpage->domain = dom;
            subpage->valid = true;
        }
    }

    if (write || checkRead) {
        fsr = checkPermissions(mmu, ap, dom, section, priviledged, write);
        if (fsr) return TRANSLATE_RESULT_FAULT(fsr);
    }
    return result;
}

[[gnu::noinline]] static MMUTranslateResult walkSubpageWrite(ArmMmu* mmu, uint32_t addr, bool privileged,
                                                             SubpageWriteMemo& memo) {
    SubpageWriteMemo walked{};
    const auto result = translateAndCache<true>(mmu, addr, privileged, true, false, true, nullptr, nullptr,
                                                nullptr, nullptr, nullptr, &walked);
    if (walked.valid) memo = walked;
    return result;
}

// Called on a miss in the guest TLB. A 1 KiB mapping is never installed in that TLB.
MMUTranslateResult mmuTranslateArm920SubpageWrite(ArmMmu* mmu, uint32_t addr, bool privileged) {
    auto& memo = mmu->subpageWrites[(addr >> 10) & 3];
    if (memo.valid && memo.subpage == (addr & ~1023u) && memo.ttb == mmu->transTablPA) {
        const auto& ram = mmu->mem->regions[REGION_RAM];
        const auto matches = [&](unsigned i) {
            if (!tableWordInRam(ram, memo.tableAddress[i])) return false;
            uint32_t word;
            return ramAccessInline<4, false>(ram.uD, memo.tableAddress[i], &word) && word == memo.tableWord[i];
        };
        if (matches(0) && matches(1)) {
            const uint8_t fsr = checkPermissions(mmu, memo.ap, memo.domain, false, privileged, true);
            return fsr ? TRANSLATE_RESULT_FAULT(fsr) : memo.base | (addr & 1023);
        }
    }
    return walkSubpageWrite(mmu, addr, privileged, memo);
}

// ARM DDI 0211K, chapter 6. The ARM1136 tables describe whole regions, with
// optional legacy AP subpages. The unified TLB keeps global and ASID-tagged entries.
namespace {
constexpr uint32_t arm1136Xp = 1u << 23;
constexpr uint32_t arm1136Afe = 1u << 29;
constexpr uint32_t arm1136Tre = 1u << 28;
constexpr uint32_t arm1136Ee = 1u << 25;

uint64_t arm1136Attributes(const Arm1136Mmu& state, unsigned texcb) {
    unsigned innerPolicy = 0;
    bool device;
    if (state.control & arm1136Tre) {
        const unsigned region = texcb & 7;
        device = ((state.prrr >> (2 * region)) & 3) < 2;
        if (!device) innerPolicy = (state.nmrr >> (2 * region)) & 3;
    } else {
        device = texcb < 2 || texcb == 8;
        if (texcb >= 16) innerPolicy = texcb & 3;
        else if (texcb == 7) innerPolicy = 1;
        else if (texcb == 2 || texcb == 3) innerPolicy = texcb;
    }
    if (device) return 1ull << 59;
    const bool writeAllocate = innerPolicy == 1 && state.cortexA8;
    return (innerPolicy ? 1ull << 62 : 0) | ((innerPolicy & 1) ? 1ull << 61 : 0) |
           (writeAllocate ? 1ull << 57 : 0);
}

uint8_t arm1136Walk(ArmMmu* mmu, uint32_t mva, bool inspect, Arm1136TlbEntry& entry) {
    const auto& state = mmu->arm1136;
    const bool extended = (state.control & arm1136Xp) != 0;
    const unsigned split = state.ttbcr & 7;
    const bool upper = split && (mva >> (32 - split));
    if (state.ttbcr & (upper ? 0x20 : 0x10)) return 0x05;
    const uint32_t firstMask = ~0u << (upper ? 14 : 14 - split);
    const uint32_t firstAddress = (state.ttbr[upper] & firstMask) | ((mva >> 18) & 0x3ffc);
    const auto readTable = [&](uint32_t pa, uint32_t& word) {
        if (inspect && !memIsBufferRange(mmu->mem, pa, 4, false)) return false;
        if (!memAccess<4, false>(mmu->mem, pa, &word)) return false;
        if (state.control & arm1136Ee) word = __builtin_bswap32(word);
        return true;
    };
    uint32_t desc;
    if (!readTable(firstAddress, desc)) return 0x0c;
    const unsigned firstType = desc & 3;
    if (firstType == 0 || firstType == 3) return 0x05;

    unsigned ap, tex;
    bool subpages = false;
    entry.section = firstType == 2;
    entry.domain = (desc >> 5) & 15;
    if (entry.section) {
        const bool supersection = (desc & (1u << 18)) != 0;
        entry.offsetMask = supersection ? 0x00ffffff : 0x000fffff;
        if (supersection) entry.domain = 0;
        ap = ((desc >> 10) & 3) | (extended ? (desc >> 13) & 4 : 0);
        tex = (desc >> 12) & 7;
        entry.global = !extended || !(desc & (1u << 17));
        entry.xn = extended && (desc & (1u << 4));
    } else {
        const uint32_t secondAddress = (desc & 0xfffffc00) | ((mva >> 10) & 0x3fc);
        if (!readTable(secondAddress, desc)) return 0x0e | (entry.domain << 4);
        const unsigned secondType = desc & 3;
        if (!secondType) return 0x07 | (entry.domain << 4);
        const bool large = secondType == 1;
        entry.offsetMask = large ? 0xffff : 0xfff;
        subpages = !extended && (large || secondType == 2);
        entry.subpageShift = large ? 14 : 10;
        entry.global = !extended || !(desc & (1u << 11));
        entry.xn = extended && (desc & (large ? (1u << 15) : 1));
        ap = ((desc >> 4) & 3) | (extended ? (desc >> 7) & 4 : 0);
        tex = large ? (desc >> 12) & 7 : subpages ? 0 : (desc >> 6) & 7;
    }
    entry.va = mva & ~entry.offsetMask;
    entry.pa = desc & ~entry.offsetMask;
    entry.asid = state.asid;
    entry.attributes = arm1136Attributes(state, (tex << 2) | ((desc >> 2) & 3));

    // AP=0 with legacy S/R keeps the permissions in effect when the entry was filled.
    const unsigned zeroAp = mmu->S == mmu->R ? 0 : mmu->S ? 5 : 6;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned access = subpages ? (desc >> (4 + 2 * i)) & 3 : ap;
        entry.ap[i] = access ? access : zeroAp;
    }
    if (!subpages || (entry.ap[0] == entry.ap[1] && entry.ap[0] == entry.ap[2] && entry.ap[0] == entry.ap[3]))
        entry.subpageShift = 0;
    if (extended && (state.control & arm1136Afe) && !(ap & 1) && (ap || !zeroAp))
        return (entry.section ? 0x03 : 0x06) | (entry.domain << 4);
    return 0;
}

MMUTranslateResult arm1136Translate(ArmMmu* mmu, uint32_t mva, bool privileged, bool write,
                                    bool fetch, bool inspect, bool check = true) {
    if (!mmuIsOn(mmu)) return mva;
    auto& state = mmu->arm1136;
    const auto result = [&](const Arm1136TlbEntry& entry) {
        return arm1136Result(mmu, entry, mva, privileged, write, fetch, check);
    };
    auto& recent = state.recent[fetch];
    if (arm1136TlbMatches(state.tlb[recent], mva, state.asid)) return result(state.tlb[recent]);
    auto& hint = state.pageHint[(mva >> 12) & 1023];
    if (hint != recent && arm1136TlbMatches(state.tlb[hint], mva, state.asid)) {
        if (!inspect) recent = hint;
        return result(state.tlb[hint]);
    }
    const auto& section = state.sectionSlots[Arm1136Mmu::SectionIndex(mva >> 20)];
    for (unsigned group = 0; group < 4; ++group) {
        for (auto slots = section[group]; slots; slots &= slots - 1) {
            const unsigned slot = group * 64 + __builtin_ctzll(slots);
            if (arm1136TlbMatches(state.tlb[slot], mva, state.asid)) {
                if (!inspect) hint = recent = slot;
                return result(state.tlb[slot]);
            }
        }
    }
    Arm1136TlbEntry entry{};
    const uint8_t fsr = arm1136Walk(mmu, mva, inspect, entry);
    if (fsr) return TRANSLATE_RESULT_FAULT(fsr);
    if (!inspect) {
        hint = recent = state.replace++;
        if (mmu->arm1136DropSlot) mmu->arm1136DropSlot(mmu->arm1136DropContext, recent);
        state.IndexSlot(recent, false);
        state.tlb[recent] = entry;
        state.IndexSlot(recent, true);
    }
    return result(entry);
}
}  // namespace

void mmuConfigureArm1136(ArmMmu* mmu, bool cortexA8) {
    mmu->arm1136 = {};
    mmu->arm1136.enabled = true;
    mmu->arm1136.cortexA8 = cortexA8;
    mmu->transTablPA = MMU_DISABLED_TTP;
    mmuSetDomainCfg(mmu, 0);
    mmuSetS(mmu, false);
    mmuSetR(mmu, false);
    mmuTlbFlush(mmu);
}

void mmuArm1136SetControl(ArmMmu* mmu, uint32_t control) {
    auto& state = mmu->arm1136;
    const uint32_t changed = state.control ^ control;
    state.control = control;
    mmu->transTablPA = (control & 1) ? state.ttbr[0] & ~31u : MMU_DISABLED_TTP;
    mmuSetS(mmu, (control & 0x100) != 0);
    mmuSetR(mmu, (control & 0x200) != 0);
    if (changed & (arm1136Xp | arm1136Ee | arm1136Afe | arm1136Tre)) mmuTlbFlush(mmu);
    else if (changed & 1) mmuPrvPermChanged(mmu);
}

void mmuArm1136SetTables(ArmMmu* mmu, uint32_t ttbr0, uint32_t ttbr1, uint8_t ttbcr) {
    auto& state = mmu->arm1136;
    ttbcr &= 0x37;
    if (state.ttbr[0] == ttbr0 && state.ttbr[1] == ttbr1 && state.ttbcr == ttbcr) return;
    state.ttbr[0] = ttbr0;
    state.ttbr[1] = ttbr1;
    state.ttbcr = ttbcr;
    if (state.control & 1) {
        mmu->transTablPA = ttbr0 & ~31u;
        mmuPrvPermChanged(mmu);
    }
}

void mmuArm1136SetAsid(ArmMmu* mmu, uint8_t asid) {
    if (mmu->arm1136.asid == asid) return;
    mmu->arm1136.asid = asid;
    mmuPrvPermChanged(mmu);
}

void mmuArm1136SetRemap(ArmMmu* mmu, uint32_t prrr, uint32_t nmrr) {
    auto& state = mmu->arm1136;
    state.prrr = prrr;
    state.nmrr = nmrr;
}

void mmuArm1136Invalidate(ArmMmu* mmu, unsigned operation, uint32_t mvaAsid) {
    if (!operation) {
        mmuTlbInvalidate(mmu);
        return;
    }
    const uint8_t asid = mvaAsid;
    const uint32_t mva = mvaAsid & ~0x3ffu;
    for (unsigned slot = 0; slot < 256; ++slot) {
        auto& entry = mmu->arm1136.tlb[slot];
        if (!entry.offsetMask) continue;
        const bool match = operation == 3 ? (mva & ~entry.offsetMask) == entry.va :
                           operation == 1 ? arm1136TlbMatches(entry, mva, asid) :
                                            (!entry.global && entry.asid == asid);
        if (match) {
            if (mmu->arm1136DropSlot) mmu->arm1136DropSlot(mmu->arm1136DropContext, slot);
            mmu->arm1136.IndexSlot(slot, false);
            entry.offsetMask = 0;
        }
    }
    // ARM1136 data accesses use the decoded TLB or a live JIT slot.
    // Instruction fetch keeps its permission epoch.
    if (mmu->permChanged) mmu->permChanged(mmu->permChangedCtx);
}

MMUTranslateResult mmuTranslateFetch(ArmMmu* mmu, uint32_t mva, bool privileged) {
    if (mmu->arm1136.enabled) return arm1136Translate(mmu, mva, privileged, false, true, false);
    return mmuTranslate(mmu, mva, privileged, false);
}

MMUTranslateResult mmuTranslate(struct ArmMmu *mmu, uint32_t addr, bool priviledged, bool write) {
    if (mmu->arm1136.enabled) return arm1136Translate(mmu, addr, priviledged, write, false, false);
    if (mmu->transTablPA == MMU_DISABLED_TTP) return addr;

    struct TlbEntry *tlbEntry = mmu->tlb + (addr >> 12);

    if (tlbEntry->gen != mmu->gen) {
        return translateAndCache(mmu, addr, priviledged, write);
    }

    uint8_t fsr = checkPermissions(mmu, tlbEntry->ap, tlbEntry->domain, tlbEntry->section,
                                   priviledged, write);
    if (fsr) return TRANSLATE_RESULT_FAULT(fsr);

    uint64_t result = (addr & 0xfff) + (tlbEntry->pa << 12);

    if (tlbEntry->c) result |= (1ull << 62);
    if (tlbEntry->b) result |= (1ull << 61);
    if (tlbEntry->x) result |= (1ull << 60);

    return result;
}

MMUTranslateResult mmuTranslateInspectAccess(ArmMmu* mmu, uint32_t addr, bool privileged, bool write) {
    if (mmu->arm1136.enabled) return arm1136Translate(mmu, addr, privileged, write, false, true);
    if (mmu->transTablPA == MMU_DISABLED_TTP) return addr;
    const auto& entry=mmu->tlb[addr >> 12];
    if (entry.gen != mmu->gen) return translateAndCache(mmu,addr,privileged,write,true);
    auto fsr=checkPermissions(mmu,entry.ap,entry.domain,entry.section,privileged,write);
    if (fsr) return TRANSLATE_RESULT_FAULT(fsr);
    return uint64_t((addr & 0xfff) | (entry.pa << 12));
}
// As mmuTranslateInspectAccess, but the walk reads its tables wherever they are, as the guest's would.
MMUTranslateResult mmuTranslateWithoutFill(ArmMmu* mmu, uint32_t addr, bool privileged, bool write) {
    if (mmu->arm1136.enabled) return arm1136Translate(mmu, addr, privileged, write, false, true);
    if (mmu->transTablPA == MMU_DISABLED_TTP) return addr;
    const auto& entry=mmu->tlb[addr >> 12];
    if (entry.gen != mmu->gen)
        return translateAndCache(mmu,addr,privileged,write,false,true,nullptr,nullptr,nullptr,nullptr,nullptr,nullptr,false);
    auto fsr=checkPermissions(mmu,entry.ap,entry.domain,entry.section,privileged,write);
    if (fsr) return TRANSLATE_RESULT_FAULT(fsr);
    uint64_t result = (addr & 0xfff) | (entry.pa << 12);
    if (entry.c) result |= 1ull << 62;
    if (entry.b) result |= 1ull << 61;
    if (entry.x) result |= 1ull << 60;
    return result;
}
bool mmuInspectReadWithoutFill(ArmMmu* mmu, uint32_t address, bool privileged, MMUTranslateResult& result) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) {
        if (mmu->staleOn) return false;
        result = address;
        return true;
    }
    if (mmu->arm1136.enabled) {
        if (!mmuTlbLive(mmu, address)) return false;
        result = arm1136Translate(mmu, address, privileged, false, false, true);
        return MMU_TRANSLATE_RESULT_OK(result);
    }
    if (mmu->tlb[address >> 12].gen == mmu->gen) {
        result = mmuTranslateCached<false>(mmu, address, privileged);
        return MMU_TRANSLATE_RESULT_OK(result);
    }
    uint8_t access;
    bool uniform;
    result = translateAndCache(mmu, address, privileged, false, true, true, &access, &uniform);
    return MMU_TRANSLATE_RESULT_OK(result) && !uniform;
}

// Privileged, and reads skip the permission check, so a debugger or the JIT's code map
// sees every mapped page.
MMUTranslateResult mmuTranslateInspect(ArmMmu* mmu, uint32_t addr, bool write) {
    if (mmu->arm1136.enabled) return arm1136Translate(mmu, addr, true, write, false, true, write);
    if (mmu->transTablPA == MMU_DISABLED_TTP) return addr;
    const auto& entry=mmu->tlb[addr >> 12];
    if (entry.gen != mmu->gen) return translateAndCache(mmu,addr,true,write,true,false);
    if (write) {
        auto fsr=checkPermissions(mmu,entry.ap,entry.domain,entry.section,true,true);
        if (fsr) return TRANSLATE_RESULT_FAULT(fsr);
    }
    return uint64_t((addr & 0xfff) | (entry.pa << 12));
}

// The walk behind mmuTranslateCodeAccess, its table words recorded in memo when given.
static MMUTranslateResult codeAccessWalk(ArmMmu* mmu, uint32_t addr, uint32_t* access, MmuCodeWalkMemo* memo,
                                         const uint8_t* (*host)(void*, uint32_t), void* ctx) {
    uint8_t a;
    bool uniform;
    const MMUTranslateResult r = translateAndCache(mmu,addr,true,false,true,false,&a,&uniform,memo,host,ctx);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return r;
    uint32_t acc = uint32_t(a >> 2) << 8;
    if (uniform) {
        acc |= (a & 3) * 0x55u;
    } else {
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t sub = (addr & ~0xfffu) | (k << 10);
            if (MMU_TRANSLATE_RESULT_OK(translateAndCache(mmu,sub,true,false,true,false,&a,&uniform,memo,host,ctx)))
                acc |= uint32_t(a & 3) << (2 * k);
            else
                acc |= 0x1000u << k;
        }
    }
    *access = acc;
    return r;
}

MMUTranslateResult mmuTranslateCodeAccess(ArmMmu* mmu, uint32_t addr, uint32_t* access) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) {
        *access = MMU_ACCESS_ANY;
        return addr;
    }
    *access = 0;
    const auto& entry=mmu->tlb[addr >> 12];
    // TLB entries only hold 4K pages with one AP.
    if (entry.gen == mmu->gen) {
        *access = (uint32_t(entry.domain) << 8) | (entry.ap * 0x55u);
        return uint64_t((addr & 0xfff) | (entry.pa << 12));
    }
    return codeAccessWalk(mmu, addr, access, nullptr, nullptr, nullptr);
}

MMUTranslateResult mmuTranslateCodeAccessMemo(ArmMmu* mmu, uint32_t addr, uint32_t* access, MmuCodeWalkMemo* memo,
                                              const uint8_t* (*host)(void*, uint32_t), void* ctx) {
    memo->tlb = mmu->transTablPA != MMU_DISABLED_TTP && mmu->tlb[addr >> 12].gen == mmu->gen;
    if (mmu->transTablPA == MMU_DISABLED_TTP || memo->tlb) return mmuTranslateCodeAccess(mmu, addr, access);
    if (memo->n && memo->n != 0xff && memo->ttb == mmu->transTablPA) {
        bool same = true;
        for (uint8_t i = 0; same && i < memo->n; ++i) {
            uint32_t v;
            memcpy(&v, memo->word[i], 4);
            same = v == memo->value[i];
        }
        if (same) {
            *access = memo->access;
            return memo->result;
        }
    }
    *access = 0;
    memo->n = 0;
    memo->walks++;
    memo->ttb = mmu->transTablPA;
    const MMUTranslateResult r = codeAccessWalk(mmu, addr, access, memo, host, ctx);
    if (memo->n == 0xff) memo->n = 0;
    memo->result = r;
    memo->access = *access;
    return r;
}

MMUTranslateResult mmuWalkPageMemo(ArmMmu* mmu, uint32_t addr, uint32_t* access, MmuCodeWalkMemo* memo,
                                   const uint8_t* (*host)(void*, uint32_t), void* ctx) {
    memo->n = 0;
    memo->ttb = mmu->transTablPA;
    *access = 0;
    return codeAccessWalk(mmu, addr, access, memo, host, ctx);
}

bool mmuTlbEntryAccess(struct ArmMmu *mmu, uint32_t va, uint32_t *access, uint32_t *pa) {
    const struct TlbEntry &entry = mmu->tlb[va >> 12];
    if (mmu->transTablPA == MMU_DISABLED_TTP || entry.gen != mmu->gen) return false;
    *access = (uint32_t(entry.domain) << 8) | (entry.ap * 0x55u);
    *pa = uint32_t(entry.pa) << 12;
    return true;
}

bool mmuAccessWhollyAllows(struct ArmMmu *mmu, uint32_t access, bool privileged, bool write) {
    if (access == MMU_ACCESS_ANY) return true;
    if (access & 0xf000u) return false;
    const uint32_t domain = (access >> 8) & 15;
    for (uint32_t k = 0; k < 4; ++k)
        if (checkPermissions(mmu, (access >> (2 * k)) & 3, domain, false, privileged, write)) return false;
    return true;
}

bool mmuPageWhollyAllowed(struct ArmMmu *mmu, uint32_t va, bool privileged, bool write) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) return true;
    const uint32_t page = va & ~0xfffu;
    const MMUTranslateResult first = translateAndCache(mmu, page, privileged, write, true);
    if (!MMU_TRANSLATE_RESULT_OK(first) || (MMU_TRANSLATE_RESULT_PA(first) & 0xfffu)) return false;
    for (uint32_t q = 0x400; q < 0x1000; q += 0x400) {
        const MMUTranslateResult r = translateAndCache(mmu, page + q, privileged, write, true);
        if (!MMU_TRANSLATE_RESULT_OK(r) || r != first + q) return false;
    }
    return true;
}

// Of va's four 1 KB subpages, those (bit q for subpage q) a store is allowed to in this mode, at pa's page
// plus q KB. For a page whose subpages have different APs, which the TLB doesn't hold as one.
uint32_t mmuPageWriteSubpages(struct ArmMmu *mmu, uint32_t va, bool privileged, uint32_t pa) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) return 15;
    uint32_t allowed = 0;
    for (uint32_t q = 0; q < 4; q++) {
        const MMUTranslateResult r = translateAndCache(mmu, (va & ~0xfffu) + (q << 10), privileged, true, true);
        if (MMU_TRANSLATE_RESULT_OK(r) && MMU_TRANSLATE_RESULT_PA(r) == (pa & ~0xfffu) + (q << 10)) allowed |= 1u << q;
    }
    return allowed;
}

bool mmuAccessReadable(struct ArmMmu *mmu, uint32_t access, bool privileged) {
    if (access == MMU_ACCESS_ANY) return true;
    const uint32_t domain = (access >> 8) & 15;
    for (uint32_t k = 0; k < 4; ++k) {
        if (access & (0x1000u << k)) continue;
        if (checkPermissions(mmu, (access >> (2 * k)) & 3, domain, false, privileged, false))
            return false;
    }
    return true;
}

uint32_t mmuGetTTP(struct ArmMmu *mmu) { return mmu->transTablPA; }

uint32_t mmuFlushCount(const struct ArmMmu *mmu) { return mmu->flushes; }

void mmuSetFillWatch(struct ArmMmu *mmu, const uint8_t *pages) { mmu->fillWatch = pages; }

uint32_t mmuWatchedFills(const struct ArmMmu *mmu, const uint32_t **pages) {
    *pages = mmu->watchedFillPage;
    return mmu->watchedFills;
}

uint32_t mmuTlbOtherPages(const struct ArmMmu *mmu, const MmuPageMapping *pages, uint32_t n, uint32_t *other) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) return 0;
    uint32_t count = 0;
    for (uint32_t i = 0; i < n; i++) {
        const struct TlbEntry &e = mmu->tlb[pages[i].page];
        if (e.gen == mmu->gen && (e.pa != pages[i].pa || ((uint32_t(e.domain) << 8) | (e.ap * 0x55u)) != pages[i].access))
            other[count++] = i;
    }
    return count;
}

bool mmuTlbLive(const struct ArmMmu *mmu, uint32_t va) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) return false;
    if (mmu->arm1136.enabled) {
        for (const auto& entry : mmu->arm1136.tlb)
            if (arm1136TlbMatches(entry, va, mmu->arm1136.asid)) return true;
        return false;
    }
    return mmu->tlb[va >> 12].gen == mmu->gen;
}

void mmuSetTTP(struct ArmMmu *mmu, uint32_t ttp) {
    mmuTlbFlush(mmu);
    mmu->transTablPA = ttp;
    if (ttp != MMU_DISABLED_TTP) mmu->staleOn = 0;
}

// Runs at the write, while the old TTB is still in use (M goes off a couple of cycles
// later). The flush as M goes off empties the host TLB and the JIT's page table, and the
// host TLB takes no fills while the window is open.
void mmuControlWrite(struct ArmMmu *mmu, bool c, bool mOff) {
    if (!mmu->xscale) return;
    if (mOff && mmu->dcOn && mmu->transTablPA != MMU_DISABLED_TTP) {
        mmu->staleOn = 1;
        mmu->staleTtb = mmu->transTablPA;
    }
    mmu->dcOn = c;
}

void mmuDcacheInvalidate(struct ArmMmu *mmu) { mmu->staleOn = 0; }

bool mmuStaleDcacheOpen(const struct ArmMmu *mmu) { return mmu->staleOn; }

uint32_t mmuStaleTranslate(struct ArmMmu *mmu, uint32_t va) {
    // Only tables in RAM or ROM are read, so the walk has no side effects.
    const auto read = [mmu](uint32_t pa, uint32_t *dest) {
        return memIsBufferRange(mmu->mem, pa, 4, false) && memAccess<4, false>(mmu->mem, pa, dest);
    };
    uint32_t l1, l2, at;
    if ((mmu->staleTtb & 3) || !read(mmu->staleTtb + ((va & 0xFFF00000ul) >> 18), &l1)) return va;
    switch (l1 & 3) {
        case 2:  // section
            return (l1 & 0x08) ? (l1 & 0xFFF00000ul) | (va & 0x000FFFFFul) : va;
        case 1:  // coarse
            at = (l1 & 0xFFFFFC00ul) + ((va & 0x000FF000ul) >> 10);
            break;
        case 3:  // fine
            at = (l1 & 0xFFFFF000ul) + ((va & 0x000FFC00ul) >> 8);
            break;
        default:
            return va;
    }
    if (!read(at, &l2) || !(l2 & 0x08)) return va;
    switch (l2 & 3) {
        case 1:  // 64K
            return (l2 & 0xFFFF0000ul) | (va & 0xFFFFul);
        case 2:  // 4K
            return (l2 & 0xFFFFF000ul) | (va & 0xFFFul);
        case 3:  // 1K, or the XScale extended 4K page in a coarse table
            if ((l1 & 3) == 1) return (l2 & 0xFFFFF000ul) | (va & 0xFFFul);
            return (l2 & 0xFFFFFC00ul) | (va & 0x3FFul);
        default:
            return va;
    }
}

void mmuSetArm710(struct ArmMmu *mmu, bool sectionFaultDomain) {
    mmu->arm710 = 1;
    mmu->sectionFaultDomain = sectionFaultDomain;
}

void mmuSetTTPArm920(struct ArmMmu *mmu, uint32_t ttp) {
    if (mmu->transTablPA == ttp) return;
    mmu->transTablPA = ttp;
    mmu->flushes++;
    mmuPrvPermChanged(mmu);
}

void mmuSetS(struct ArmMmu *mmu, bool on) {
    if (mmu->S == on) return;
    mmu->S = on;
    mmuPrvArm926Access(mmu);
    mmuPrvPermChanged(mmu);
}

void mmuSetR(struct ArmMmu *mmu, bool on) {
    if (mmu->R == on) return;
    mmu->R = on;
    mmuPrvArm926Access(mmu);
    mmuPrvPermChanged(mmu);
}

bool mmuGetS(struct ArmMmu *mmu) { return mmu->S; }

bool mmuGetR(struct ArmMmu *mmu) { return mmu->R; }

uint32_t mmuGetDomainCfg(struct ArmMmu *mmu) { return mmu->domainCfg; }

void mmuSetDomainCfg(struct ArmMmu *mmu, uint32_t val) {
    if (val == mmu->domainCfg) return;
    bool lost = false;
    for (unsigned d = 0; d < 16; d++)
        if (mmuDomainRank((val >> (2 * d)) & 3) < mmuDomainRank((mmu->domainCfg >> (2 * d)) & 3)) lost = true;
    mmu->domainCfg = val;
    mmuPrvArm926Access(mmu);
    // The host TLB only holds accesses that were allowed, and still are if no domain lost rights.
    if (lost)
        hostTlbFlushDomains(&mmu->mem->hostTlb);
    else
        mmu->mem->hostTlb.gains++;
    if (mmu->permChanged) mmu->permChanged(mmu->permChangedCtx);
}

int mmuPageClientAccess(struct ArmMmu *mmu, uint32_t va, bool privileged) {
    if (mmu->transTablPA == MMU_DISABLED_TTP) return (MMU_DOMAIN_NONE << 2) | 3;
    const struct TlbEntry &entry = mmu->tlb[va >> 12];
    if (entry.gen != mmu->gen) return -1;
    return (entry.domain << 2) | (apAllows(mmu, entry.ap, privileged, false) ? 1 : 0) |
           (apAllows(mmu, entry.ap, privileged, true) ? 2 : 0);
}

///////////////////////////  debugging helpers  ///////////////////////////

static uint32_t mmuPrvDebugRead(struct ArmMmu *mmu, uint32_t addr) {
    uint32_t t;

    if (!memAccess(mmu->mem, addr, 4, false, &t)) t = 0xFFFFFFF0UL;

    return t;
}

static void mmuPrvDumpUpdate(uint32_t va, uint32_t pa, uint32_t len, uint8_t dom, uint8_t ap,
                             bool c, bool b, bool valid) {
    static bool wasValid = false;
    static uint32_t expectPa = 0;
    static uint32_t startVa = 0;
    static uint32_t startPa = 0;
    static uint8_t wasDom = 0;
    static uint8_t wasAp = 0;
    static bool wasB = 0;
    static bool wasC = 0;
    uint32_t va_end;

    va_end = (va || len) ? va - 1 : 0xFFFFFFFFUL;

    if (!wasValid && !valid) return;  // no need to bother...

    if (valid != wasValid || dom != wasDom || ap != wasAp || c != wasC || b != wasB ||
        expectPa != pa) {  // not a continuation of what we've been at...

        if (wasValid)
            fprintf(stderr, "0x%08lx - 0x%08lx -> 0x%08lx - 0x%08lx dom%u ap%u %c %c\n",
                    (unsigned long)startVa, (unsigned long)va_end, (unsigned long)startPa,
                    (unsigned long)(startPa + (va_end - startVa)), wasDom, wasAp,
                    (char)(wasC ? 'c' : ' '), (char)(wasB ? 'b' : ' '));

        wasValid = valid;
        if (valid) {  // start of a new range

            wasDom = dom;
            wasAp = ap;
            wasC = c;
            wasB = b;
            startVa = va;
            startPa = pa;
            expectPa = pa + len;
        }
    } else  // continuation of what we've been up to...
        expectPa += len;
}

void mmuDump(struct ArmMmu *mmu) {
    uint32_t i, j, t, sla, va, psz;
    bool coarse = false;
    uint_fast8_t dom;

    for (i = 0; i < 0x1000; i++) {
        t = mmuPrvDebugRead(mmu, mmu->transTablPA + (i << 2));
        va = i << 20;
        dom = (t >> 5) & 0x0F;
        switch (t & 3) {
            case 0:  // done
                mmuPrvDumpUpdate(va, 0, 1UL << 20, 0, 0, false, false, false);
                continue;

            case 1:  // coarse page table
                coarse = true;
                t &= 0xFFFFFC00UL;
                break;

            case 2:  // section
                mmuPrvDumpUpdate(va, t & 0xFFF00000UL, 1UL << 20, dom, (t >> 10) & 3, !!(t & 8),
                                 !!(t & 4), true);
                continue;

            case 3:  // fine page table
                t &= 0xFFFFF000UL;
                break;
        }

        sla = t;
        psz = coarse ? 4096 : 1024;
        for (j = 0; j < ((1UL << 20) / psz); j++) {
            t = mmuPrvDebugRead(mmu, sla + (j << 2));
            va = (i << 20) + (j * psz);
            switch (t & 3) {
                case 0:  // invalid
                    mmuPrvDumpUpdate(va, 0, psz, 0, 0, false, false, false);
                    break;

                case 1:  // large 64k page
                    mmuPrvDumpUpdate(va + 0 * 16384UL, (t & 0xFFFF0000UL) + 0 * 16384UL, 16384, dom,
                                     (t >> 4) & 3, !!(t & 8), !!(t & 4), true);
                    mmuPrvDumpUpdate(va + 1 * 16384UL, (t & 0xFFFF0000UL) + 1 * 16384UL, 16384, dom,
                                     (t >> 6) & 3, !!(t & 8), !!(t & 4), true);
                    mmuPrvDumpUpdate(va + 2 * 16384UL, (t & 0xFFFF0000UL) + 2 * 16384UL, 16384, dom,
                                     (t >> 8) & 3, !!(t & 8), !!(t & 4), true);
                    mmuPrvDumpUpdate(va + 3 * 16384UL, (t & 0xFFFF0000UL) + 3 * 16384UL, 16384, dom,
                                     (t >> 10) & 3, !!(t & 8), !!(t & 4), true);
                    j += coarse ? 15 : 63;
                    break;

                case 2:  // small 4k page
                    mmuPrvDumpUpdate(va + 0 * 1024, (t & 0xFFFFF000UL) + 0 * 1024, 1024, dom,
                                     (t >> 4) & 3, !!(t & 8), !!(t & 4), true);
                    mmuPrvDumpUpdate(va + 1 * 1024, (t & 0xFFFFF000UL) + 1 * 1024, 1024, dom,
                                     (t >> 6) & 3, !!(t & 8), !!(t & 4), true);
                    mmuPrvDumpUpdate(va + 2 * 1024, (t & 0xFFFFF000UL) + 2 * 1024, 1024, dom,
                                     (t >> 8) & 3, !!(t & 8), !!(t & 4), true);
                    mmuPrvDumpUpdate(va + 3 * 1024, (t & 0xFFFFF000UL) + 3 * 1024, 1024, dom,
                                     (t >> 10) & 3, !!(t & 8), !!(t & 4), true);
                    if (!coarse) j += 3;
                    break;

                case 3:  // tiny 1k page or TEX page on pxa
                    if (coarse)
                        mmuPrvDumpUpdate(va, t & 0xFFFFF000UL, 4096, dom, (t >> 4) & 3, !!(t & 8),
                                         !!(t & 4), true);
                    else
                        mmuPrvDumpUpdate(va, t & 0xFFFFFC00UL, 1024, dom, (t >> 4) & 3, !!(t & 8),
                                         !!(t & 4), true);
                    break;
            }
        }
    }
    mmuPrvDumpUpdate(0, 0, 0, 0, 0, false, false, false);  // finish things off
}

template <typename T>
void mmuSave(struct ArmMmu *mmu, T &savestate) {
    auto chunk = savestate.GetChunk(ChunkType::mmu, SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    mmu->DoSaveLoad(helper);

    // XScale D-cache state, in every XScale save so a reused chunk never keeps old bytes.
    if (mmu->xscale) {
        auto dc = savestate.GetChunk(ChunkType::xscaleDcache, 0);
        if (!dc) ERR("unable to allocate chunk");
        SaveChunkHelper dcHelper(*dc);
        dcHelper.Do8(mmu->dcOn).Do8(mmu->staleOn).Do32(mmu->staleTtb);
    }
}

template <typename T>
void mmuLoad(struct ArmMmu *mmu, T &loader) {
    auto chunk = loader.GetChunkOrFail(ChunkType::mmu, SAVESTATE_VERSION, "mmu");
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    mmu->DoSaveLoad(helper);
    mmuPrvArm926Access(mmu);

    // Sessions from before the D-cache state ran with C on whenever the MMU was, and no window.
    mmu->dcOn = mmu->xscale && mmu->transTablPA != MMU_DISABLED_TTP;
    mmu->staleOn = 0;
    mmu->staleTtb = 0;
    if (mmu->xscale && loader.HasChunk(ChunkType::xscaleDcache)) {
        auto dc = loader.GetChunkOrFail(ChunkType::xscaleDcache, 0, "xscale dcache");
        if (!dc) return;
        LoadChunkHelper dcHelper(*dc);
        uint8_t dcOn = 0, staleOn = 0;
        uint32_t staleTtb = 0;
        dcHelper.Do8(dcOn).Do8(staleOn).Do32(staleTtb);
        if (dc->HasError() || dcOn > 1 || staleOn > 1) {
            loader.NotifyError();
            return;
        }
        mmu->dcOn = dcOn;
        mmu->staleOn = staleOn;
        mmu->staleTtb = staleTtb;
    }

    mmuTlbFlush(mmu);
}

template <typename T>
void ArmMmu::DoSaveLoad(T &chunkHelper) {
    chunkHelper.Do32(transTablPA).Do32(domainCfg).Do(typename T::Pack8() << S << R);
}

template void mmuSave<Savestate<ChunkType>>(ArmMmu *mmu, Savestate<ChunkType> &savestate);
template void mmuSave<SavestateProbe<ChunkType>>(ArmMmu *mmu, SavestateProbe<ChunkType> &savestate);
template void mmuLoad<SavestateLoader<ChunkType>>(ArmMmu *mmu, SavestateLoader<ChunkType> &loader);

void mmuArm920Capture(const ArmMmu* mmu, Arm920SavedState& s) {
    s.transTablPA = mmu->transTablPA;
    s.domainCfg = mmu->domainCfg;
    s.mmuS = mmu->S;
    s.mmuR = mmu->R;
    s.tlbRevision = mmu->revision;
    s.tlbFlushes = mmu->flushes;
    s.tlb.clear();
    for (uint32_t i = 0; i < TLB_SIZE; ++i) {
        const auto& e = mmu->tlb[i];
        if (e.gen != mmu->gen) continue;
        s.tlb.push_back(i);
        s.tlb.push_back(uint32_t(e.pa) | uint32_t(e.ap) << 20 | uint32_t(e.domain) << 22 |
                        uint32_t(e.c) << 26 | uint32_t(e.section) << 27 | uint32_t(e.b) << 28);
    }
}

void mmuArm920Apply(ArmMmu* mmu, const Arm920SavedState& s) {
    mmu->transTablPA = s.transTablPA;
    mmu->domainCfg = s.domainCfg;
    mmu->S = s.mmuS;
    mmu->R = s.mmuR;
    mmuPrvArm926Access(mmu);
    // A new gen leaves every other entry dead.
    mmu->tlbWrites++;
    mmuPrvNextGen(mmu);
    mmu->revision = s.tlbRevision;
    mmu->flushes = s.tlbFlushes;
    for (size_t n = 0; n + 1 < s.tlb.size(); n += 2) {
        const uint32_t packed = s.tlb[n + 1];
        auto& e = mmu->tlb[s.tlb[n] & (TLB_SIZE - 1)];
        e.pa = packed & 0xfffff;
        e.ap = (packed >> 20) & 3;
        e.domain = (packed >> 22) & 15;
        e.c = (packed >> 26) & 1;
        e.section = (packed >> 27) & 1;
        e.b = (packed >> 28) & 1;
        e.x = 0;
        e.gen = mmu->gen;
    }
    mmu->watchedFills += 9;  // more than the ring holds: every live entry counts as filled
    mmuPrvPermChanged(mmu);
}

void mmuEmitDiagnostic(const ArmMmu* mmu, const ArmDiagnosticSink& sink) {
    const uint32_t state[] = {mmu->transTablPA,mmu->domainCfg,mmu->S,mmu->R,mmu->revision,mmu->flushes};
    sink.emit("mmu",state,6);
    for (uint32_t i=0;i<TLB_SIZE;++i) {
        const auto& e=mmu->tlb[i];
        if (e.gen != mmu->gen) continue;
        const uint32_t row[] = {i << 12,uint32_t(e.pa) << 12,e.ap,e.domain,e.section,e.c,e.b};
        sink.emit("tlb",row,7);
    }
}
