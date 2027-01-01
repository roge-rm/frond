// The Windows CE idle loop skip (spin_skip.h).

#include "spin_skip.h"

#include <algorithm>
#ifdef FROND_SPIN_AUDIT
#include <cstdio>
#include <cstdlib>
#endif
#include <cstring>
#include <vector>

#include "CPU_internal.h"
#include "cp15mmu.h"
#include "gles_hle.h"
#include "mem_internal.h"
#include "pxa270_WMMX.h"

#ifdef FROND_DYNARMIC

namespace {

// A pass longer than this isn't looked at: 1/4 ms at 624 MHz.
constexpr uint64_t kMostClocks = 160000;
constexpr uint32_t kMostWords = 8192, kSlots = 4 * kMostWords;
// Refused passes cost interpreted clocks: at most these at once, and one in kRefusedShare over time.
constexpr uint64_t kMostRefused = 4 * kMostClocks, kRefusedShare = 64;
// Late charges: passes let by for a proof's cache lines to come back, and passes noted again for the same reason.
constexpr unsigned kMostCold = 8, kMostWarmups = 4;
constexpr uint32_t kHeads = 16, kProofs = 4, kMostHints = 32, kMostLoose = 256, kMostUpdates = 512;

// Everything a pass can read that isn't memory.
struct State {
    uint32_t regs[16], psr, spsr, banks[6][3], extra[5], cpar, pid, domains, cp15[6], psfs, wcon;
    uint32_t clocks[3];  // the cost model's: a pass takes another number of clocks at others
};

struct Word {
    const uint32_t *host;
    uint32_t value;
};

// One update of a loose word: a value moved or worked out from others that a pass changes.
struct Update {
    enum Kind : uint8_t { compute, load, store } kind;
    uint8_t d;                     // the register it goes to, or a store's
    uint8_t loose;                 // which of n, m and s come from registers: bits 0 to 2
    uint8_t reg[3];
    uint16_t word;                 // load and store: which loose word
    uint32_t instruction, in[3];   // the operands that are the same every pass
};

struct Loose {
    uint32_t *host;
    uint32_t pa;
};

// Late charges (cpuSetLateCharges): a pass makes the same charges as the last one if the cache model holds the same of
// the lines it touches and its bus and write buffer are as busy, seen from the pass's start.
struct Bus {
    uint32_t block[cost::kWriteBufferSlots];
    uint64_t busy, starts[cost::kWriteBufferSlots];
};
struct CacheLine {
    uint32_t va, line;  // line: as DataCacheState has it with its dirty bits, 0 when it isn't there
};

// What makes a pass repeat: the CPU, and words with the same values. Loose words are those a pass changes, or that may
// differ from one time to the next, and that only go into each other: never an address, a flag, a branch or a register
// that lives on. updates is what a pass does to them.
struct Proof {
    bool valid = false;
    State state;
    std::vector<Word> words;
    std::vector<Loose> loose;
    std::vector<Update> updates;
    uint64_t period = 0, used = 0;
    std::vector<CacheLine> cache;  // late charges only, as is bus
    Bus bus;
    unsigned cold = 0;  // times in a row the cache model wasn't as the pass needs
};

struct Head {
    uint32_t pc = 0, wait = 0, failures = 0;
    State state;
    uint64_t clock = 0, used = 0;
};

enum class Use : uint8_t { read, store, table, code };

struct Note {
    const uint32_t *host;
    uint32_t pa, value;
    bool fresh;  // the whole word was stored before anything read it, so its old value doesn't matter
    bool stored, code, table;
};

// A noted instruction, for following the loose words: its registers before it and the words it touched in order.
struct Step {
    uint32_t w, regs[16];
    uint32_t touches;
    uint8_t count;
    bool thumb, fiq, runs, whole, faults;
};

struct Access {
    uint32_t va;
    uint8_t size;
    bool write;
    bool user;
};

}  // namespace

#ifdef FROND_SPIN_AUDIT
// A check for test builds: FROND_SPIN_AUDIT=N runs 16 real passes in place of every Nth skip and compares the CPU, all
// of RAM and the clocks with what the skip would have left. The passes go through the interpreter, or as the engine
// runs them with FROND_SPIN_AUDIT_ENGINE=1 (an interrupt in one then shows as a pass of another length).
struct Audit {
    static constexpr unsigned kRounds = 16;
    uint64_t every = 0, seen = 0, done = 0, cut = 0, badRam = 0, badClocks = 0, rounds = 0;
    bool engine = false, on = false;
    unsigned round = 0;
    uint64_t from = 0;
    Proof proof;
    std::vector<uint8_t> ram;
};
#endif

struct SpinSkip {
#ifdef FROND_SPIN_AUDIT
    Audit audit;
#endif
    Head heads[kHeads];
    Proof proofs[kProofs];
    Proof *held = nullptr;
    uint64_t heldClock = 0;
    bool recheck = false;

    bool recording = false;
    Head *head = nullptr;
    State start;
    uint64_t began = 0, nextClock = 0;
    uint32_t nextPc = 0;
    std::vector<Note> notes;
    const uint32_t *lastTable[2] = {};
    std::vector<uint16_t> slots;
    std::vector<Step> steps;
    std::vector<uint16_t> touches;
    uint64_t noted = 0;     // the clock noting began at, before began if it started again
    bool restarted = false;
    bool waitingForReturn = false;
    // Late charges: the lines the pass touches, and the cache model as it began.
    std::vector<uint32_t> lines;
    std::vector<uint32_t> cacheLines;
    uint8_t victims[sizeof(cost::DataCacheState::victim)] = {};
    Bus bus;
    unsigned warmups = 0;
    // Words a proof failed on with the CPU as it was: tried as loose in the next one.
    std::vector<const uint32_t *> hints;
    // The last calls with their registers, and the one a run stopped at (cpuSpinRepeats).
    struct {
        uint32_t pc = 0, hash = 0;
    } calls[16];
    uint32_t stoppedAt = 0;
    uint64_t phase = 0;  // clocks into the pass a skip has got to
    uint64_t refused = 0, refusedAt = 0;  // clocks of refused passes not yet paid off, as of refusedAt

    uint64_t tick = 0;
    SpinSkipStats stats;
};

namespace {

// The XScale's power fault status (CP7 c4,c1): the kernel's abort handler turns to its power failure path by it.
bool readsPsfs(const ArmCpu *cpu, uint32_t w) { return (w & 0x0fff0fff) == 0x0e140711 && cpu->coproc[7].regXfer; }

uint32_t psfs(ArmCpu *cpu) {
    const ArmCoprocessor &cp = cpu->coproc[7];
    if (!cpu->xscale || !cp.regXfer) return 0;
    const uint32_t r0 = cpu->regs[0];
    const bool ok = cp.regXfer(cpu, cp.userData, false, true, 0, 0, 4, 1, 0);
    const uint32_t value = ok ? cpu->regs[0] : 0;
    cpu->regs[0] = r0;
    return value;
}

void capture(const ArmCpu *cpu, State &s) {
    std::memcpy(s.regs, cpu->regs, sizeof s.regs);
    s.psr = cpuPrvMaterializeCPSR(const_cast<ArmCpu *>(cpu));
    s.spsr = cpu->SPSR;
    const ArmBankedRegs *banks[] = {&cpu->bank_usr, &cpu->bank_svc, &cpu->bank_abt,
                                    &cpu->bank_und, &cpu->bank_irq, &cpu->bank_fiq};
    for (unsigned i = 0; i < 6; ++i) {
        s.banks[i][0] = banks[i]->R13;
        s.banks[i][1] = banks[i]->R14;
        s.banks[i][2] = banks[i]->SPSR;
    }
    std::memcpy(s.extra, cpu->extra_regs, sizeof s.extra);
    s.cpar = cpu->CPAR;
    s.pid = cpu->pid;
    s.domains = mmuGetDomainCfg(cpu->memorySystem.mmu);
    cp15MMUSpinState(cpu->cp15.cp15mmu, s.cp15);
    s.psfs = psfs(const_cast<ArmCpu *>(cpu));
    s.wcon = 0;
    if (cpu->delayProfile == CpuDelayProfile::x51v && cpu->wmmx)
        pxa270wmmxMrc(cpu->wmmx, true, 0, 1, 0, 0, &s.wcon);
    s.clocks[0] = cpu->costClocks.core;
    s.clocks[1] = cpu->costClocks.bus;
    s.clocks[2] = cpu->costClocks.memory;
}

bool same(const State &a, const State &b) { return !std::memcmp(&a, &b, sizeof a); }

// Native kernel code (wince_hle.h) leaves the supervisor's r14, which the kernel sets before it reads it, as the ROM's
// own code doesn't.
bool sameButReturn(const State &a, State b) {
    b.banks[1][1] = a.banks[1][1];
    return same(a, b);
}

// An ARM920T's Fast engine, which reads plain memory through the board's lean pages.
bool lean920(const ArmCpu *cpu) { return cpu->model == ArmCpuModel::arm920t && cpu->leanPage; }

// The host's copy of the word at pa: RAM, or for reads any other plain memory an ARM920T board has.
const uint8_t *wordHost(ArmCpu *cpu, uint32_t pa, bool write) {
    if (const uint8_t *ram = memRamHost(cpu->mem, pa)) return ram;
    if (write || !lean920(cpu)) return nullptr;
    bool counted = false;
    const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted);
    return page ? page + (pa & 0xfff) : nullptr;
}

// An ARM920T's board handles its own code hooks: a debugger's stops turn the skip off there.
bool plain(const ArmCpu *cpu) {
    return !cpu->waitingIrqs && !cpu->waitingFiqs && !cpu->slowPath && !cpu->nativeCallDepth && !cpu->nativePc[0] &&
           !cpu->modePace && !cpu->debugStub && (!cpu->codeHookCount || lean920(cpu)) && !cpu->saLate &&
           (!cpu->leanPage || lean920(cpu)) &&
           cpu->memorySystem.mmu->transTablPA != MMU_DISABLED_TTP && !cpu->memorySystem.mmu->staleOn;
}

bool holds(const Proof &proof) {
    for (const Word &w : proof.words)
        if (*w.host != w.value) return false;
    return true;
}

// The bus and write buffer from clock on, oldest entry first. What is over by then no longer matters.
Bus busAt(const ArmCpu *cpu, uint64_t clock) {
    const cost::DataCacheState &s = cpu->dcache;
    Bus bus{};
    bus.busy = s.busFreeAt > clock ? s.busFreeAt - clock : 0;
    for (unsigned i = 0; i < cost::kWriteBufferSlots; ++i) {
        const unsigned slot = (s.bufferNext + i) % cost::kWriteBufferSlots;
        if (!s.bufferBlock[slot] || s.bufferStart[slot] < clock) continue;
        bus.block[i] = s.bufferBlock[slot];
        bus.starts[i] = s.bufferStart[slot] - clock;
    }
    return bus;
}

bool sameBus(const Bus &a, const Bus &b) {
    return a.busy == b.busy && !std::memcmp(a.block, b.block, sizeof a.block) &&
           !std::memcmp(a.starts, b.starts, sizeof a.starts);
}

uint32_t cacheLine(const ArmCpu *cpu, uint32_t va) {
    const cost::CacheGeometry &g = cost::cacheGeometry(cost::Core(cpu->costCore));
    const int way = cost::detail::findWay(cpu->dcache, g, va);
    return way < 0 ? 0 : cpu->dcache.line[((va >> 5) & ((1u << g.setBits) - 1)) * g.ways + unsigned(way)];
}

// Whether a pass from clock would make proof's charges.
bool chargesHold(const ArmCpu *cpu, const Proof &proof, uint64_t clock) {
    if (!cpu->lateOn) return true;
    if (!cpuLateSettled(cpu) || !sameBus(busAt(cpu, clock), proof.bus)) return false;
    for (const CacheLine &c : proof.cache)
        if (cacheLine(cpu, c.va) != c.line) return false;
    return true;
}

// The cache model as a noted pass begins. False if it isn't settled.
bool noteCache(ArmCpu *cpu, uint64_t clock) {
    SpinSkip &spin = *cpu->spin;
    if (!cpuLateSettled(cpu)) return false;
    const cost::DataCacheState &s = cpu->dcache;
    spin.cacheLines.assign(s.line, s.line + cost::DataCacheState::kLines);
    std::memcpy(spin.victims, s.victim, sizeof spin.victims);
    spin.bus = busAt(cpu, clock);
    return true;
}

// Whether the noted pass left the cache model as it found it.
bool cacheCameRound(const ArmCpu *cpu, uint64_t clock) {
    const SpinSkip &spin = *cpu->spin;
    const cost::DataCacheState &s = cpu->dcache;
    return cpuLateSettled(cpu) && !std::memcmp(spin.cacheLines.data(), s.line, sizeof s.line) &&
           !std::memcmp(spin.victims, s.victim, sizeof spin.victims) && sameBus(spin.bus, busAt(cpu, clock));
}

Proof *findProof(SpinSkip &spin, const State &state) {
    Proof *near = nullptr;
    for (Proof &proof : spin.proofs)
        if (proof.valid && same(proof.state, state)) {
            if (holds(proof)) return &proof;
            near = &proof;
        }
    if (near) {
        for (const Word &w : near->words)
            if (*w.host != w.value && spin.hints.size() < kMostHints &&
                std::find(spin.hints.begin(), spin.hints.end(), w.host) == spin.hints.end())
                spin.hints.push_back(w.host);
    }
    return nullptr;
}

// Notes the word at pa and gives its number. False when it isn't RAM or the pass touches too much.
bool noteHost(SpinSkip &spin, const uint32_t *host, uint32_t pa, Use use, uint16_t *number) {
    const bool written = use == Use::store;

    uint32_t at = (uint32_t(uintptr_t(host) >> 2) * 2654435761u) >> 17;
    static_assert(kSlots == 1u << 15);
    while (spin.slots[at]) {
        Note &n = spin.notes[spin.slots[at] - 1];
        if (n.host == host) {
            n.code |= use == Use::code;
            n.table |= use == Use::table;
            n.stored |= written;
            if (number) *number = uint16_t(spin.slots[at] - 1);
            // Code the pass stores may run from the decode cache, so it isn't followed.
            return !(n.code && n.stored);
        }
        at = (at + 1) & (kSlots - 1);
    }
    if (spin.notes.size() == kMostWords) return false;
    if (number) *number = uint16_t(spin.notes.size());
    spin.notes.push_back({host, pa & ~3u, *host, written, written, use == Use::code, use == Use::table});
    spin.slots[at] = uint16_t(spin.notes.size());
    return true;
}

bool note(ArmCpu *cpu, uint32_t pa, Use use, uint16_t *number) {
    const auto *host = reinterpret_cast<const uint32_t *>(wordHost(cpu, pa & ~3u, use == Use::store));
    return host && noteHost(*cpu->spin, host, pa, use, number);
}

// The physical address of mva by the tables as they stand, with the table words noted. mapped is false on a fault.
bool walk(ArmCpu *cpu, uint32_t mva, uint32_t &pa, bool &mapped) {
    mapped = false;
    const auto table = [cpu](unsigned level, uint32_t at, uint32_t &word) {
        const uint8_t *host = wordHost(cpu, at, false);
        if (!host) return false;
        std::memcpy(&word, host, 4);
        // Only the table flag survives a hit. Read the descriptor again on every walk.
        auto &last = cpu->spin->lastTable[level];
        const auto *ptr = reinterpret_cast<const uint32_t *>(host);
        if (last == ptr) return true;
        if (!noteHost(*cpu->spin, ptr, at, Use::table, nullptr)) return false;
        last = ptr;
        return true;
    };
    uint32_t l1, l2, at;
    if (!table(0, (cpu->memorySystem.mmu->transTablPA & ~0x3fffu) + ((mva >> 18) & 0x3ffc), l1)) return false;
    switch (l1 & 3) {
        case 0: return true;
        case 2:
            pa = (l1 & 0xfff00000) | (mva & 0x000fffff);
            mapped = true;
            return true;
        case 1: at = (l1 & 0xfffffc00) + ((mva & 0x000ff000) >> 10); break;
        default: at = (l1 & 0xfffff000) + ((mva & 0x000ffc00) >> 8); break;
    }
    if (!table(1, at, l2)) return false;
    switch (l2 & 3) {
        case 0: return true;
        case 1: pa = (l2 & 0xffff0000) | (mva & 0xffff); break;
        case 2: pa = (l2 & 0xfffff000) | (mva & 0xfff); break;
        default:
            pa = (l1 & 3) == 1 ? (l2 & 0xfffff000) | (mva & 0xfff) : (l2 & 0xfffffc00) | (mva & 0x3ff);
            break;
    }
    mapped = true;
    return true;
}

// The word at va for one access. ok: the access won't fault. False when it can't be followed.
bool translate(ArmCpu *cpu, const Access &a, uint32_t va, uint32_t &pa, bool &ok) {
    const uint32_t mva = cpuPrvMva(cpu, va);
    ArmMmu *mmu = cpu->memorySystem.mmu;
    bool mapped;
    if (!walk(cpu, mva, pa, mapped)) return false;
    // The interpreter's own answer, which may come from an older TLB entry.
    const bool privileged = cpu->privileged && !a.user;
    const MMUTranslateResult r = a.write ? mmuTranslateCached<true>(mmu, mva, privileged)
                                         : mmuTranslateCached<false>(mmu, mva, privileged);
    ok = MMU_TRANSLATE_RESULT_OK(r);
    return !ok || (mapped && MMU_TRANSLATE_RESULT_PA(r) == pa);
}

// Notes an instruction's accesses. A store counts as made only when none of them can fault.
bool noteAccesses(ArmCpu *cpu, const Access *accesses, uint32_t count) {
    struct Part {
        uint32_t va, pa;
        const Access *access;
        bool whole, ok;
    } parts[18];
    uint32_t n = 0;
    bool allOk = true;
    for (uint32_t i = 0; i < count; ++i) {
        const Access &a = accesses[i];
        const uint32_t last = (a.va + a.size - 1) & ~3u;
        const bool whole = a.size >= 4 && !(a.va & 3);
        for (uint32_t va = a.va & ~3u;; va += 4) {
            if (n == 18) return false;
            parts[n++] = {va, 0, &a, whole, false};
            if (va == last) break;
        }
    }
    for (uint32_t i = 0; i < n; ++i) {
        if (!translate(cpu, *parts[i].access, parts[i].va, parts[i].pa, parts[i].ok)) return false;
        allOk = allOk && parts[i].ok;
    }
    Step &step = cpu->spin->steps.back();
    step.whole = allOk;
    step.faults = !allOk;
    for (uint32_t i = 0; i < n; ++i) {
        const Part &p = parts[i];
        step.whole = step.whole && p.whole;
        if (!p.ok) continue;
        uint16_t number;
        // Notes keep a word's first use, so a store that isn't sure to cover it counts as a read too.
        if (!(p.access->write && p.whole && allOk) && !note(cpu, p.pa, Use::read, &number)) return false;
        if (p.access->write && !note(cpu, p.pa, Use::store, &number)) return false;
        cpu->spin->touches.push_back(number);
        ++step.count;
        if (cpu->lateOn) cpu->spin->lines.push_back(cpuPrvMva(cpu, p.va) & ~31u);
    }
    return true;
}

bool armCoprocessor(const ArmCpu *cpu, uint32_t w) {
    // The X51v scheduler reads wCon to decide whether to save iWMMXt. Its writes still end the recording.
    if (w == 0xee111110 && cpu->delayProfile == CpuDelayProfile::x51v && cpu->wmmx &&
        cpu->spin->start.regs[REG_NO_PC] == 0x8c20de88)
        return true;
    if (readsPsfs(cpu, w)) return true;
    // Else only MCR and MRC on CP15, for the registers in State and cache and TLB upkeep.
    if ((w & 0x0f000010) != 0x0e000010 || ((w >> 8) & 15) != 15 || ((w >> 21) & 7)) return false;
    const unsigned crn = (w >> 16) & 15, crm = w & 15;
    // The XScale's CPAR: c15,c1,0, which Windows CE reads as c15,c0,0.
    if (crn == 15) return cpu->xscale && !((w >> 5) & 7) && (crm == 1 || (!crm && (w & (1u << 20))));
    if (w & (1u << 20)) return crn <= 3 || crn == 5 || crn == 6 || crn == 13;
    if (crn == 7) return crm == 5 || crm == 6 || crm == 7 || crm == 10 || crm == 14;
    return crn == 3 || crn == 5 || crn == 6 || crn == 8 || crn == 13;
}

bool noteArm(ArmCpu *cpu, uint32_t pc, uint32_t w) {
    const auto reg = [cpu, pc](unsigned i) { return i == 15 ? pc + 8 : cpu->regs[i]; };
    if (w >> 28 == 15) return (w & 0x0d70f000) == 0x0550f000 || (w & 0x0e000000) == 0x0a000000;  // PLD, BLX
    if (cpuPrvConditionFails(cpu, w)) return true;
    const uint32_t base = reg((w >> 16) & 15);
    const bool up = w & (1u << 23), pre = w & (1u << 24), load = w & (1u << 20);
    switch ((w >> 25) & 7) {
        case 0: {
            if ((w & 0x90) == 0x90) {
                const unsigned kind = (w >> 5) & 3;
                if (!kind) {
                    if (!(w & 0x0f000000)) return true;  // multiplies
                    if ((w & 0x0fb00ff0) != 0x01000090) return false;
                    const uint8_t size = (w & (1u << 22)) ? 1 : 4;  // SWP
                    const Access both[] = {{base, size, false, false}, {base, size, true, false}};
                    return noteAccesses(cpu, both, 2);
                }
                const uint32_t offset = (w & (1u << 22)) ? ((w >> 4) & 0xf0) | (w & 15) : reg(w & 15);
                const uint32_t va = !pre ? base : up ? base + offset : base - offset;
                Access a{va, uint8_t(kind == 2 ? 1 : 2), !load, false};
                if (!load && kind >= 2) a = {va, 8, kind == 3, false};  // LDRD, STRD
                return noteAccesses(cpu, &a, 1);
            }
            if ((w & 0x01900000) == 0x01000000) {
                const unsigned op = (w >> 4) & 15;
                // MRS, MSR, BX, CLZ, BLX, the saturating adds and the halfword multiplies.
                return op == 0 || op == 1 || op == 3 || op == 5 || (op >= 8 && !(op & 1));
            }
            return true;
        }
        case 1: return (w & 0x01900000) != 0x01000000 || (w & (1u << 21));  // MSR, else undefined
        case 3:
            if (w & 0x10) return false;
            [[fallthrough]];
        case 2: {
            uint32_t offset = w & 0xfff;
            if (w & (1u << 25)) {
                const uint32_t v = reg(w & 15);
                const unsigned by = (w >> 7) & 31;
                switch ((w >> 5) & 3) {
                    case 0: offset = v << by; break;
                    case 1: offset = by ? v >> by : 0; break;
                    case 2: offset = uint32_t(int32_t(v) >> (by ? by : 31)); break;
                    default:
                        offset = by ? (v >> by) | (v << (32 - by)) : (v >> 1) | ((cpu->flags & ARM_SR_C) ? 0x80000000u : 0);
                }
            }
            const Access a{!pre ? base : up ? base + offset : base - offset, uint8_t((w & (1u << 22)) ? 1 : 4), !load,
                           !pre && (w & (1u << 21))};
            return noteAccesses(cpu, &a, 1);
        }
        case 4: {
            const uint32_t count = __builtin_popcount(w & 0xffff);
            if (!count) return false;
            uint32_t va = up ? base + (pre ? 4 : 0) : base - 4 * count + (pre ? 0 : 4);
            Access list[16];
            for (uint32_t i = 0; i < count; ++i, va += 4) list[i] = {va & ~3u, 4, !load, false};
            return noteAccesses(cpu, list, count);
        }
        case 5: return true;
        case 6: return false;
        default: return (w & (1u << 24)) || armCoprocessor(cpu, w);
    }
}

bool noteThumb(ArmCpu *cpu, uint32_t pc, uint32_t w) {
    const uint32_t *r = cpu->regs;
    const auto one = [cpu](uint32_t va, uint8_t size, bool write) {
        const Access a{va, size, write, false};
        return noteAccesses(cpu, &a, 1);
    };
    const auto many = [cpu](uint32_t va, uint32_t count, bool write) {
        if (!count) return false;
        Access list[9];
        for (uint32_t i = 0; i < count; ++i, va += 4) list[i] = {va & ~3u, 4, write, false};
        return noteAccesses(cpu, list, count);
    };
    const uint32_t rb = r[(w >> 3) & 7];
    const bool load = w & 0x0800;
    switch (w >> 12) {
        case 4: return load ? one(((pc + 4) & ~3u) + (w & 0xff) * 4, 4, false) : true;
        case 5: {
            static constexpr uint8_t sizes[] = {4, 2, 1, 1, 4, 2, 1, 2};
            const unsigned op = (w >> 9) & 7;
            return one(rb + r[(w >> 6) & 7], sizes[op], op < 3);
        }
        case 6: return one(rb + ((w >> 6) & 31) * 4, 4, !load);
        case 7: return one(rb + ((w >> 6) & 31), 1, !load);
        case 8: return one(rb + ((w >> 6) & 31) * 2, 2, !load);
        case 9: return one(r[13] + (w & 0xff) * 4, 4, !load);
        case 11: {
            if (!(w & 0x0f00)) return true;  // ADD SP
            if ((w & 0x0600) != 0x0400) return false;
            const uint32_t count = __builtin_popcount(w & 0x1ff);
            return many(load ? r[13] : r[13] - 4 * count, count, !load);
        }
        case 12: return many(r[(w >> 8) & 7], __builtin_popcount(w & 0xff), !load);
        case 13: return (w & 0x0f00) != 0x0e00;
        default: return true;
    }
}

// The instruction about to run, with all it reads and writes. False when it can't be followed.
bool noteInstruction(ArmCpu *cpu) {
    const uint32_t pc = cpu->regs[REG_NO_PC];
    if (pc & (cpu->T ? 1 : 3)) return false;
    if (gleshle::Armed() && gleshle::InText(pc)) return false;  // may run on the host
    const uint32_t mva = cpuPrvMva(cpu, pc);
    uint32_t pa;
    bool mapped;
    if (!walk(cpu, mva, pa, mapped)) return false;
    const MMUTranslateResult r = mmuTranslateCached<false>(cpu->memorySystem.mmu, mva, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return true;  // a prefetch abort
    uint16_t code;
    if (!mapped || MMU_TRANSLATE_RESULT_PA(r) != pa || !note(cpu, pa, Use::code, &code)) return false;
    uint32_t word;
    std::memcpy(&word, cpu->spin->notes[code].host, 4);
    SpinSkip &spin = *cpu->spin;
    Step step{};
    step.w = word;
    std::memcpy(step.regs, cpu->regs, sizeof step.regs);
    step.touches = uint32_t(spin.touches.size());
    step.thumb = cpu->T;
    step.fiq = (cpuPrvMaterializeCPSR(cpu) & 0x1f) == 0x11;
    step.runs = cpu->T || word >> 28 == 15 || !cpuPrvConditionFails(cpu, word);
    spin.steps.push_back(step);
    return cpu->T ? noteThumb(cpu, pc, (pc & 2) ? word >> 16 : word & 0xffff) : noteArm(cpu, pc, word);
}

uint32_t rotate(uint32_t v, unsigned by) { return by ? v >> by | v << (32 - by) : v; }

// A data processing instruction without flags or carry. in: Rn, Rm and Rs.
uint32_t compute(uint32_t w, const uint32_t in[3]) {
    uint32_t b;
    if (w & (1u << 25))
        b = rotate(w & 0xff, (w >> 7) & 30);
    else {
        const bool byRegister = w & 0x10;
        const unsigned kind = (w >> 5) & 3;
        unsigned by = byRegister ? in[2] & 0xff : (w >> 7) & 31;
        if (!byRegister && !by && kind) by = 32;  // RRX never gets here
        switch (kind) {
            case 0: b = by < 32 ? in[1] << by : 0; break;
            case 1: b = by < 32 ? in[1] >> by : 0; break;
            case 2: b = uint32_t(int32_t(in[1]) >> std::min(by, 31u)); break;
            default: b = rotate(in[1], by & 31); break;
        }
    }
    const uint32_t a = in[0];
    switch ((w >> 21) & 15) {
        case 0: return a & b;
        case 1: return a ^ b;
        case 2: return a - b;
        case 3: return b - a;
        case 4: return a + b;
        case 12: return a | b;
        case 13: return b;
        case 14: return a & ~b;
        default: return ~b;
    }
}

// Runs a pass's updates on the loose words.
void update(const std::vector<Update> &updates, uint32_t *words) {
    uint32_t regs[16];
    for (const Update &u : updates) {
        if (u.kind == Update::load) {
            regs[u.d] = words[u.word];
            continue;
        }
        uint32_t in[3];
        for (unsigned i = 0; i < 3; ++i) in[i] = (u.loose >> i) & 1 ? regs[u.reg[i]] : u.in[i];
        if (u.kind == Update::store) words[u.word] = in[0];
        else regs[u.d] = compute(u.instruction, in);
    }
}

// Follows the loose words through the noted pass and makes its updates. False when anything but themselves would
// notice their values. loose has an entry for every note: the words loose as the pass begins.
struct Follower {
    SpinSkip &spin;
    std::vector<uint8_t> &loose;
    std::vector<uint8_t> now;      // loose at this point
    std::vector<int32_t> number;   // in words
    std::vector<uint16_t> words;   // notes that are ever loose
    std::vector<Update> updates;
    uint32_t held = 0;             // registers with a loose value

    Follower(SpinSkip &spin, std::vector<uint8_t> &loose) : spin(spin), loose(loose), now(loose), number(loose.size(), -1) {
        for (uint32_t i = 0; i < loose.size(); ++i)
            if (loose[i]) take(uint16_t(i));
    }

    uint16_t take(uint16_t note) {
        if (number[note] < 0) {
            number[note] = int32_t(words.size());
            words.push_back(note);
        }
        return uint16_t(number[note]);
    }
    bool has(unsigned reg) const { return (held >> reg) & 1; }
    void drop(unsigned reg) { held &= ~(1u << reg); }

    bool loadTo(unsigned reg, uint16_t note) {
        if (!now[note]) {
            drop(reg);
            return true;
        }
        if (reg >= 13) return false;
        held |= 1u << reg;
        updates.push_back({Update::load, uint8_t(reg), 0, {}, take(note), 0, {}});
        return true;
    }
    void storeFrom(const Step &s, unsigned reg, uint16_t note) {
        const bool from = has(reg);
        if (!from && !now[note]) return;
        now[note] = from;
        updates.push_back({Update::store, 0, from, {uint8_t(reg)}, take(note), 0, {reg == 15 ? 0 : s.regs[reg]}});
    }

    bool step(const Step &s) {
        const uint16_t *touch = spin.touches.data() + s.touches;
        bool touched = false;
        for (unsigned i = 0; i < s.count; ++i) touched = touched || now[touch[i]];
        if (s.thumb || s.fiq || s.faults) return !held && !touched;
        const uint32_t w = s.w;
        if (!s.runs || w >> 28 == 15) return true;
        const unsigned rn = (w >> 16) & 15, rd = (w >> 12) & 15, rs = (w >> 8) & 15, rm = w & 15;
        const bool load = w & (1u << 20);
        switch ((w >> 25) & 7) {
            case 0:
                if ((w & 0x90) == 0x90) {
                    // Multiplies, swaps, halfwords and doublewords: none of them on loose values, except to end one.
                    if (touched || has(rn) || has(rm)) return false;
                    const unsigned kind = (w >> 5) & 3;
                    if (kind && (load || kind == 1)) {
                        if (load) drop(rd);
                        return !has(rd);
                    }
                    return !has(rd) && !has(rs) && !has((rd + 1) & 15);
                }
                if ((w & 0x01900000) == 0x01000000) return !has(rn) && !has(rd) && !has(rs) && !has(rm);
                return process(s);
            case 1: return (w & 0x01900000) == 0x01000000 || process(s);
            case 2:
            case 3:
                if (has(rn) || ((w & (1u << 25)) && has(rm))) return false;
                if (s.count != 1 || !s.whole) {
                    if (touched) return false;
                    if (load) drop(rd);
                    return !has(rd);
                }
                if (load) return loadTo(rd, touch[0]);
                if (rd == 15 && now[touch[0]]) return false;
                storeFrom(s, rd, touch[0]);
                return true;
            case 4: {
                if (has(rn) || s.count != __builtin_popcount(w & 0xffff)) return false;
                for (unsigned reg = 0; reg < 16; ++reg) {
                    if (!(w & (1u << reg))) continue;
                    if (load) {
                        if (!loadTo(reg, *touch)) return false;
                    } else {
                        // A stored pc, another mode's register or a base written back isn't what the step's registers say.
                        if (now[*touch] && !has(reg) &&
                            (reg == 15 || (reg >= 8 && (w & (1u << 22))) || (reg == rn && (w & (1u << 21)))))
                            return false;
                        storeFrom(s, reg, *touch);
                    }
                    ++touch;
                }
                return true;
            }
            case 5: return true;
            default: return (w & (1u << 24)) || !has(rd);
        }
    }

    bool process(const Step &s) {
        const uint32_t w = s.w;
        const unsigned op = (w >> 21) & 15, rd = (w >> 12) & 15;
        const bool immediate = w & (1u << 25), byRegister = !immediate && (w & 0x10);
        const unsigned reg[3] = {(w >> 16) & 15, w & 15, (w >> 8) & 15};
        const bool uses[3] = {op != 13 && op != 15, !immediate, byRegister};
        Update u{Update::compute, uint8_t(rd), 0, {}, 0, w, {}};
        for (unsigned i = 0; i < 3; ++i) {
            u.reg[i] = uint8_t(reg[i]);
            if (!uses[i]) continue;
            if (has(reg[i])) u.loose |= uint8_t(1u << i);
            u.in[i] = reg[i] == 15 ? s.regs[15] + 8 : s.regs[reg[i]];
        }
        if (!u.loose) {
            if (op < 8 || op > 11) drop(rd);
            return true;
        }
        // Not into flags, with the carry or into the stack pointer, a return address or the pc.
        if ((w & (1u << 20)) || (op >= 5 && op <= 11) || rd >= 13) return false;
        if (byRegister && (reg[0] == 15 || reg[1] == 15)) return false;
        if (!immediate && !byRegister && !(w & 0xf80) && ((w >> 5) & 3) == 3) return false;
        held |= 1u << rd;
        updates.push_back(u);
        return true;
    }

    bool run() {
        for (const Step &s : spin.steps)
            if (!step(s) || updates.size() > kMostUpdates || words.size() > kMostLoose) return false;
        if (held) return false;
        for (uint16_t n : words)
            if (spin.notes[n].code || spin.notes[n].table) return false;
        return true;
    }
};

// Makes the loose words and their updates for the pass just noted, with the words in changed or in the hints loose.
bool follow(SpinSkip &spin, bool withHints, Proof &proof, std::vector<uint8_t> &everLoose) {
    std::vector<uint8_t> loose(spin.notes.size());
    for (uint32_t i = 0; i < loose.size(); ++i) {
        const Note &n = spin.notes[i];
        loose[i] = !n.fresh && (*n.host != n.value || (withHints && std::find(spin.hints.begin(), spin.hints.end(), n.host) !=
                                                                        spin.hints.end()));
    }
    for (unsigned round = 0; round < 8; ++round) {
        Follower f(spin, loose);
        if (!f.run()) return false;
        // A word read with its old value and left with a loose one is loose from the start.
        bool more = false;
        for (uint16_t n : f.words)
            if (f.now[n] && !loose[n] && !spin.notes[n].fresh) loose[n] = more = true;
        if (more) continue;
        // The updates have to give what the pass did.
        std::vector<uint32_t> values(f.words.size());
        for (size_t i = 0; i < values.size(); ++i) values[i] = spin.notes[f.words[i]].value;
        update(f.updates, values.data());
        for (size_t i = 0; i < values.size(); ++i)
            if (values[i] != *spin.notes[f.words[i]].host) return false;
        everLoose.assign(loose.size(), 0);
        proof.loose.clear();
        for (uint16_t n : f.words) {
            everLoose[n] = 1;
            proof.loose.push_back({const_cast<uint32_t *>(spin.notes[n].host), spin.notes[n].pa});
        }
        proof.updates = std::move(f.updates);
        return true;
    }
    return false;
}

// The pass came round to the same CPU. Makes its proof, or returns false when a word that matters changed.
bool prove(SpinSkip &spin, Proof &proof, uint64_t clock) {
    std::vector<uint8_t> loose(spin.notes.size());
    proof.valid = false;
    proof.loose.clear();
    proof.updates.clear();
    bool changed = false, hinted = false;
    for (const Note &n : spin.notes) {
        changed = changed || (!n.fresh && *n.host != n.value);
        hinted = hinted || std::find(spin.hints.begin(), spin.hints.end(), n.host) != spin.hints.end();
    }
    if (!hinted || !follow(spin, true, proof, loose)) {
        spin.hints.clear();
        if (changed && !follow(spin, false, proof, loose)) return false;
    }
    proof.words.clear();
    for (size_t i = 0; i < spin.notes.size(); ++i)
        if (!loose[i]) proof.words.push_back({spin.notes[i].host, *spin.notes[i].host});
    std::sort(proof.words.begin(), proof.words.end(), [](const Word &a, const Word &b) { return a.host < b.host; });
    proof.state = spin.start;
    proof.period = clock - spin.began;
    proof.valid = true;
    return true;
}

// Clocks go by in a skip: its passes' updates are made. Parts of a pass carry over to the next call.
void pass(ArmCpu *cpu, const Proof &proof, uint32_t clocks) {
    SpinSkip &spin = *cpu->spin;
    spin.stats.clocks += clocks;
    spin.phase += clocks;
    const uint64_t passes = spin.phase / proof.period;
    spin.phase %= proof.period;
    spin.stats.passes += passes;
    // By the clocks that go by, so the bus stays as far behind the clock when a skip ends partway through a pass.
    if (cpu->lateOn) cpuLateShift(cpu, clocks);
    if (!passes || proof.loose.empty()) return;
    uint32_t values[kMostLoose + 1];
    for (size_t i = 0; i < proof.loose.size(); ++i) values[i] = *proof.loose[i].host;
    for (uint64_t i = 0; i < passes; ++i) update(proof.updates, values);
    for (size_t i = 0; i < proof.loose.size(); ++i)
        if (values[i] != *proof.loose[i].host) memAccess<4, true>(cpu->mem, proof.loose[i].pa, &values[i]);
}

// The head for a call at pc: its own, or the one longest unused. A head keeps its waits while others come and go.
Head &headFor(SpinSkip &spin, uint32_t pc) {
    Head *oldest = spin.heads;
    for (Head &head : spin.heads) {
        if (head.pc == pc) {
            head.used = ++spin.tick;
            return head;
        }
        if (head.used < oldest->used) oldest = &head;
    }
    *oldest = {};
    oldest->pc = pc;
    oldest->used = ++spin.tick;
    return *oldest;
}

// Whether refused passes have been paid off enough to note another.
bool affordable(SpinSkip &spin, uint64_t clock) {
    const uint64_t paid = (clock - spin.refusedAt) / kRefusedShare;
    spin.refused -= std::min(spin.refused, paid);
    spin.refusedAt += paid * kRefusedShare;
    return spin.refused < kMostRefused;
}

void giveUp(ArmCpu *cpu) {
    SpinSkip &spin = *cpu->spin;
    spin.refused += spin.nextClock - spin.noted;
    spin.stats.refusedClocks += spin.nextClock - spin.noted;
    spin.recording = false;
    ++spin.stats.refused;
    // Each failure in a row doubles the calls let by before the next try, to 1024.
    spin.head->failures = std::min(spin.head->failures + 1, 10u);
    spin.head->wait = 1u << spin.head->failures;
}

// The rest of the CPU call, left clocks, is skipped too.
SpinNext hold(ArmCpu *cpu, Proof &proof, uint64_t clock, uint32_t left) {
    SpinSkip &spin = *cpu->spin;
    proof.used = ++spin.tick;
    spin.held = &proof;
    spin.heldClock = clock + left;
    pass(cpu, proof, left);
    spin.recheck = false;
    ++spin.stats.skips;
    return SpinNext::hold;
}

#ifdef FROND_SPIN_AUDIT
const ArmRam &auditRam(const ArmCpu *cpu) { return *static_cast<const ArmRam *>(cpu->mem->regions[REGION_RAM].uD); }

bool auditBegin(ArmCpu *cpu, const Proof &proof, uint64_t clock) {
    Audit &a = cpu->spin->audit;
    // Copying RAM is slow: a small N thins out after 300.
    const uint64_t step = a.every < 50 && a.done + a.cut > 300 ? 200 * a.every : a.every;
    if (!step || ++a.seen % step) return false;
    const ArmRam &ram = auditRam(cpu);
    const uint8_t *bytes = ram.buf.buffer;
    a.ram.assign(bytes, bytes + ram.sz);
    a.proof = proof;
    a.round = 0;
    a.from = clock;
    a.on = true;
    return true;
}

void auditCompare(ArmCpu *cpu) {
    Audit &a = cpu->spin->audit;
    const uint8_t *bytes = auditRam(cpu).buf.buffer;
    uint32_t values[kMostLoose + 1];
    const auto &loose = a.proof.loose;
    for (size_t i = 0; i < loose.size(); ++i)
        std::memcpy(&values[i], &a.ram[reinterpret_cast<const uint8_t *>(loose[i].host) - bytes], 4);
    for (unsigned i = 0; i < Audit::kRounds; ++i) update(a.proof.updates, values);
    for (size_t i = 0; i < loose.size(); ++i)
        std::memcpy(&a.ram[reinterpret_cast<const uint8_t *>(loose[i].host) - bytes], &values[i], 4);
    unsigned off = 0;
    constexpr size_t page = 4096;
    for (size_t from = 0; from < a.ram.size(); from += page) {
        const size_t end = std::min(from + page, a.ram.size());
        if (!std::memcmp(bytes + from, &a.ram[from], end - from)) continue;
        for (size_t at = from; at < end; at += 4)
            if (std::memcmp(bytes + at, &a.ram[at], 4) && ++off <= 4)
                std::fprintf(stderr, "spin audit: RAM +%zx differs after passes at %08x\n", at, a.proof.state.regs[15]);
    }
    a.badRam += off != 0;
    if (cpu->lateOn && !chargesHold(cpu, a.proof, a.from)) {
        ++a.badClocks;
        std::fprintf(stderr, "spin audit: the cache model differs after passes at %08x\n", a.proof.state.regs[15]);
    }
}

// Another look at the CPU, at an instruction or a call. True when the audit is over.
bool auditLook(ArmCpu *cpu, uint64_t clock) {
    Audit &a = cpu->spin->audit;
    if (cpu->regs[REG_NO_PC] != a.proof.state.regs[REG_NO_PC] || clock == a.from) return false;
    State now;
    capture(cpu, now);
    if (!(a.engine && lean920(cpu) ? sameButReturn(now, a.proof.state) : same(now, a.proof.state))) return false;
    ++a.rounds;
    if (clock - a.from != a.proof.period) {
        ++a.badClocks;
        std::fprintf(stderr, "spin audit: a pass of %llu clocks in place of %llu\n", (unsigned long long)(clock - a.from),
                     (unsigned long long)a.proof.period);
    }
    a.from = clock;
    if (++a.round < Audit::kRounds) return false;
    auditCompare(cpu);
    ++a.done;
    a.on = false;
    return true;
}

void auditReport(const Audit &a) {
    if (a.every)
        std::fprintf(stderr, "spin audit: %llu of %llu skips, %llu cut short, %llu with other RAM, %llu of %llu passes of another length\n",
                     (unsigned long long)a.done, (unsigned long long)a.seen, (unsigned long long)a.cut,
                     (unsigned long long)a.badRam, (unsigned long long)a.badClocks, (unsigned long long)a.rounds);
}
#endif

// The rest of the call goes by in a skip of proof's pass, or in an audit's real passes.
SpinNext use(ArmCpu *cpu, Proof &proof, uint64_t clock, uint32_t left) {
#ifdef FROND_SPIN_AUDIT
    SpinSkip &spin = *cpu->spin;
    if (auditBegin(cpu, proof, clock)) {
        if (spin.audit.engine) return SpinNext::run;
        spin.recording = true;
        spin.nextClock = clock;
        spin.nextPc = cpu->regs[REG_NO_PC];
        spin.recheck = false;
        return SpinNext::record;
    }
#endif
    return hold(cpu, proof, clock, left);
}

// Notes a pass from here, with the CPU as in now.
void beginNotes(ArmCpu *cpu, const State &now, uint64_t clock) {
    SpinSkip &spin = *cpu->spin;
    spin.start = now;
    spin.began = clock;
    spin.notes.clear();
    spin.lastTable[0] = spin.lastTable[1] = nullptr;
    spin.steps.clear();
    spin.touches.clear();
    std::memset(spin.slots.data(), 0, kSlots * sizeof spin.slots[0]);
    // So every translation in the pass comes from tables it notes.
    mmuTlbInvalidate(cpu->memorySystem.mmu);
    spin.lines.clear();
    if (cpu->lateOn && !noteCache(cpu, clock)) spin.recheck = true;
}

}  // namespace

SpinSkip *spinCreate() {
    SpinSkip *spin = new SpinSkip;
#ifdef FROND_SPIN_AUDIT
    if (const char *every = std::getenv("FROND_SPIN_AUDIT")) spin->audit.every = std::strtoull(every, nullptr, 0);
    spin->audit.engine = std::getenv("FROND_SPIN_AUDIT_ENGINE");
#endif
    spin->notes.reserve(kMostWords);
    spin->slots.resize(kSlots);
    return spin;
}

void spinDestroy(SpinSkip *spin) {
#ifdef FROND_SPIN_AUDIT
    if (spin) {
        auditReport(spin->audit);
        if (spin->audit.every)
            std::fprintf(stderr, "spin: %llu skips of %llu clocks, %llu proofs, %llu noted, %llu refused\n",
                         (unsigned long long)spin->stats.skips, (unsigned long long)spin->stats.clocks,
                         (unsigned long long)spin->stats.proofs, (unsigned long long)spin->stats.records,
                         (unsigned long long)spin->stats.refused);
    }
#endif
    delete spin;
}

void spinForget(SpinSkip *spin) {
    if (!spin) return;
    for (Head &head : spin->heads) head = {};
    for (Proof &proof : spin->proofs) proof.valid = false;
    spin->held = nullptr;
    spin->recording = false;
#ifdef FROND_SPIN_AUDIT
    spin->audit.on = false;
#endif
    spin->hints.clear();
    spin->stoppedAt = 0;
    spin->phase = spin->refused = spin->refusedAt = 0;
}

bool spinRecording(const SpinSkip *spin) { return spin->recording; }

SpinNext spinAtTrap(ArmCpu *cpu, uint64_t clock, uint32_t left) {
    SpinSkip &spin = *cpu->spin;
    if (!plain(cpu)) return SpinNext::run;
    const uint32_t pc = cpu->regs[REG_NO_PC];
    State now;
    capture(cpu, now);
#ifdef FROND_SPIN_AUDIT
    if (spin.audit.on && !auditLook(cpu, clock)) {
        if (clock - spin.audit.from <= 8 * spin.audit.proof.period) return SpinNext::run;
        spin.audit.on = false;
        ++spin.audit.cut;
    }
#endif
    if (Proof *proof = findProof(spin, now)) {
        if (chargesHold(cpu, *proof, clock)) {
            proof->cold = 0;
            return use(cpu, *proof, clock, left);
        }
        // Passes run until the lines are back. One that never settles the same way is noted again.
        if (++proof->cold <= kMostCold) return SpinNext::run;
        proof->valid = false;
    }
    Head &head = headFor(spin, pc);
    const bool again = head.clock && clock - head.clock <= kMostClocks && same(head.state, now);
    head.clock = clock;
    if (!again) {
        head.state = now;
        return SpinNext::run;
    }
    if (head.wait) {
        --head.wait;
        return SpinNext::run;
    }
    if (!affordable(spin, clock)) return SpinNext::run;
    spin.recording = true;
    spin.head = &head;
    spin.noted = spin.nextClock = clock;
    spin.nextPc = pc;
    spin.recheck = spin.restarted = false;
    spin.warmups = 0;
    beginNotes(cpu, now, clock);
    // Native kernel code can leave a different supervisor r14. Run the first pass
    // without notes when the return to a known state looks likely.
    spin.waitingForReturn = false;
    if (lean920(cpu)) {
        for (const Proof &p : spin.proofs)
            if (p.valid && !same(now, p.state) && sameButReturn(now, p.state)) {
                spin.waitingForReturn = true;
                break;
            }
    }
    ++spin.stats.records;
    return SpinNext::record;
}

SpinNext spinBeforeInstruction(ArmCpu *cpu, uint64_t clock, uint32_t left) {
    SpinSkip &spin = *cpu->spin;
#ifdef FROND_SPIN_AUDIT
    if (spin.audit.on) {
        const bool whole = plain(cpu) && clock == spin.nextClock && cpu->regs[REG_NO_PC] == spin.nextPc && !spin.recheck;
        if (whole && !auditLook(cpu, clock)) {
            if (clock - spin.audit.from <= spin.audit.proof.period) return SpinNext::record;
            ++spin.audit.badClocks;
        }
        spin.recording = false;
        spin.audit.cut += !whole;
        spin.audit.on = false;
        return SpinNext::run;
    }
#endif
    // An interrupt, instructions run some other way or a write from outside the CPU spoil the notes.
    if (!plain(cpu) || clock != spin.nextClock || cpu->regs[REG_NO_PC] != spin.nextPc || spin.recheck ||
        clock - spin.began > kMostClocks) {
        giveUp(cpu);
        return SpinNext::run;
    }
    if (cpu->regs[REG_NO_PC] == spin.start.regs[REG_NO_PC] && clock != spin.began) {
        State now;
        capture(cpu, now);
        if (spin.waitingForReturn && same(now, spin.start)) {
            // No notes for this pass. Start a full recording before trying to prove one.
            spin.waitingForReturn = false;
            beginNotes(cpu, now, clock);
        } else if (same(now, spin.start) && cpu->lateOn && !cacheCameRound(cpu, clock)) {
            // A pass with other charges than the next one's: noted again from here.
            if (++spin.warmups > kMostWarmups) {
                giveUp(cpu);
                return SpinNext::run;
            }
            beginNotes(cpu, now, clock);
        } else if (same(now, spin.start)) {
            Proof *proof = spin.proofs;
            for (Proof &p : spin.proofs) {
                if (!p.valid) {
                    proof = &p;
                    break;
                }
                if (p.used < proof->used) proof = &p;
            }
            if (!prove(spin, *proof, clock)) {
                giveUp(cpu);
                return SpinNext::run;
            }
            if (cpu->lateOn) {
                std::sort(spin.lines.begin(), spin.lines.end());
                spin.lines.erase(std::unique(spin.lines.begin(), spin.lines.end()), spin.lines.end());
                proof->cache.clear();
                for (const uint32_t va : spin.lines) proof->cache.push_back({va, cacheLine(cpu, va)});
                proof->bus = spin.bus;
                proof->cold = 0;
            }
            spin.recording = false;
            spin.head->failures = 0;
            spin.head->clock = clock;
            ++spin.stats.proofs;
            return use(cpu, *proof, clock, left);
        }
        // The pass began with the r14 native kernel code left: it has a proof from its end, or is noted again from there.
        else if (lean920(cpu) && !spin.restarted && sameButReturn(now, spin.start)) {
            spin.waitingForReturn = false;
            if (Proof *proof = findProof(spin, now)) {
                spin.recording = false;
                spin.head->failures = 0;
                spin.head->clock = clock;
                return use(cpu, *proof, clock, left);
            }
            spin.restarted = true;
            beginNotes(cpu, now, clock);
        }
    }
    if (!spin.waitingForReturn && !noteInstruction(cpu)) {
        giveUp(cpu);
        return SpinNext::run;
    }
    return SpinNext::record;
}

void spinAfterInstruction(ArmCpu *cpu, uint64_t clock) {
    cpu->spin->nextClock = clock;
    cpu->spin->nextPc = cpu->regs[REG_NO_PC];
}

void cpuSetSpinSkip(ArmCpu *cpu, bool on) {
    spinDestroy(cpu->spin);
    cpu->spin = on && (cpu->xscale ? cpuJitOn(cpu) : cpuArm920JitOn(cpu)) ? spinCreate() : nullptr;
}

bool cpuSpinSkipping(ArmCpu *cpu) {
    if (!cpu->spin || !cpu->spin->held) return false;
    SpinSkip &spin = *cpu->spin;
    State now;
    capture(cpu, now);
    if (plain(cpu) && !cpu->lateDebt && cpu->costClock == spin.heldClock && same(now, spin.held->state) &&
        (!spin.recheck || holds(*spin.held))) {
        spin.recheck = false;
        return true;
    }
    spin.held = nullptr;
    return false;
}

void cpuSpinPass(ArmCpu *cpu, uint32_t cycles) {
    cpu->costClock += cycles;
    cpu->spin->heldClock += cycles;
    pass(cpu, *cpu->spin->held, cycles);
}

void cpuSpinForget(ArmCpu *cpu) { spinForget(cpu->spin); }

void cpuSpinRecheck(ArmCpu *cpu) {
    if (cpu->spin) cpu->spin->recheck = true;
}

bool cpuSpinRepeats(ArmCpu *cpu, uint32_t pc, const uint32_t *regs) {
    if (!cpu->spin) return false;
    uint32_t hash = cpu->pid;
    for (unsigned i = 0; i < 15; ++i) hash = (hash ^ regs[i]) * 16777619u;
    auto &call = cpu->spin->calls[(pc >> 2) & 15];
    const bool again = call.pc == pc && call.hash == hash;
    call = {pc, hash};
    if (again) cpu->spin->stoppedAt = pc;
    return again;
}

bool cpuSpinStopped(ArmCpu *cpu, uint32_t pc) {
    if (!cpu->spin || !cpu->spin->stoppedAt || cpu->spin->stoppedAt != pc) return false;
    cpu->spin->stoppedAt = 0;
    return true;
}

bool cpuSpinRecording(const ArmCpu *cpu) { return cpu->spin && cpu->spin->recording; }

SpinNext cpuSpinStep(ArmCpu *cpu, uint64_t clock, uint32_t left) {
    return cpu->spin->recording ? spinBeforeInstruction(cpu, clock, left) : spinAtTrap(cpu, clock, left);
}

void cpuSpinStepped(ArmCpu *cpu, uint64_t clock) {
    if (cpu->spin->recording) spinAfterInstruction(cpu, clock);
}

SpinSkipStats cpuSpinSkipStats(const ArmCpu *cpu) { return cpu->spin ? cpu->spin->stats : SpinSkipStats{}; }

#else
SpinSkip *spinCreate() { return nullptr; }
void spinDestroy(SpinSkip *) {}
void spinForget(SpinSkip *) {}
void cpuSetSpinSkip(ArmCpu *, bool) {}
bool cpuSpinSkipping(ArmCpu *) { return false; }
void cpuSpinPass(ArmCpu *, uint32_t) {}
void cpuSpinRecheck(ArmCpu *) {}
void cpuSpinForget(ArmCpu *) {}
bool cpuSpinRepeats(ArmCpu *, uint32_t, const uint32_t *) { return false; }
bool cpuSpinStopped(ArmCpu *, uint32_t) { return false; }
bool cpuSpinRecording(const ArmCpu *) { return false; }
SpinNext cpuSpinStep(ArmCpu *, uint64_t, uint32_t) { return SpinNext::run; }
void cpuSpinStepped(ArmCpu *, uint64_t) {}
SpinSkipStats cpuSpinSkipStats(const ArmCpu *) { return {}; }
#endif
