//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The ARM920T interpreter copy (also the StrongARM SA-1100's), Exact's quiet-span runner for it and the
// lean Fast engine.
#include "CPU_exec.inc"

template uint32_t cpuDecodeArm<ARM_MEMORY_SYSTEM_ARM920T>(uint32_t instr);
template uint32_t cpuDecodeThumb<ARM_MEMORY_SYSTEM_ARM920T>(uint16_t instr, uint32_t &translatedInstr);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM920T, true>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM920T, false>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM920T, true>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM920T, false>(struct ArmCpu *cpu);

bool cpuArm920PeekStep(ArmCpu *cpu, uint32_t va, uint32_t *word, uint8_t **note, uint8_t *bit) {
    struct icache *const ic = cpu->ic;
    if (cpu->model != ArmCpuModel::arm920t || cpu->T || ic->arm920Prefetched) return false;
    uint32_t instr, decoded;
    if (!cpuPrvArm920FetchHit(cpu, ic, va, instr, decoded)) return false;
    // The hit's line, found again by its tag (the hit left it the segment's recent line).
    const uint32_t mva = va < 0x02000000u && ic->fcsePid ? va | *ic->fcsePid : va;
    auto &line = ic->arm920Lines[(mva >> 5) & 7][ic->arm920Recent[(mva >> 5) & 7] & 63];
    ic->arm920Prefetched = true;
    ic->arm920PrefetchDecoded = true;
    ic->arm920PrefetchVa = va;
    ic->arm920PrefetchSize = 4;
    ic->arm920PrefetchPrivileged = cpu->privileged;
    ic->arm920PrefetchWord = instr;
    ic->arm920PrefetchLine = &line;
    *word = instr;
    *note = line.armNote;
    *bit = uint8_t(1u << ((mva & 31) / 4));
    return true;
}

uint32_t cpuArm920RunExact(ArmCpu *cpu, uint32_t budget, uint32_t count, const uint32_t *stops, uint32_t stopCount,
                           ArmExactCheck check, void *context, ArmExactRun *run) {
    FROND_COST_GRANT();
    return cpuPrvRunExact<false>(cpu, budget, count, stops, stopCount, 0, 0, check, context, run);
}

static void execFn_leanExit(struct ArmCpu *cpu, uint32_t) { cpu->leanExit = true; }

// Data processing that writes pc: the guard looks at the target, so ask it with the registers the step
// would show it (pc at the instruction).
static void execFn_leanCheckArm(struct ArmCpu *cpu, uint32_t instr) {
    if (!cpuPrvConditionFails(cpu, instr)) {
        const uint32_t next = cpu->regs[REG_NO_PC];
        cpu->regs[REG_NO_PC] = cpu->curInstrPC;
        const bool admitted = cpu->leanGuard &&
            cpu->leanGuard(instr, cpu->regs, cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR),
                           cpuGetRegExternal(cpu, ARM_REG_NUM_SPSR));
        cpu->regs[REG_NO_PC] = next;
        if (!admitted) {
            cpu->leanExit = true;
            return;
        }
    }
    cpuPrvDecoderArm<ARM_MEMORY_SYSTEM_ARM920T, false>(instr)(cpu, instr);
}

// Thumb BX: the guard refuses a halfword-aligned ARM target, except BX PC, which goes to the word below.
template <bool pcS>
static void execFn_leanThumbBx(struct ArmCpu *cpu, uint32_t instr) {
    const unsigned source = (instr >> 3) & 15;
    const uint32_t target = source == 15 ? cpu->curInstrPC + 4 : cpu->regs[source];
    if (!pcS && (target & 3) == 2) {
        cpu->leanExit = true;
        return;
    }
    execFn_thumb_bl_x<ARM_MEMORY_SYSTEM_ARM920T, false, pcS>(cpu, instr);
}

// The raw halfword at va if the decode cache holds its line under the current fetch key.
static bool cpuPrvLeanPeekHalf(const struct ArmCpu *cpu, uint32_t va, uint16_t &half) {
    va = cpuPrvMva(cpu, va);
    const struct icache *ic = cpu->ic;
    const struct icacheline *line = ic->cache + calculateIndex(va);
    if (line->revision != ic->revision || line->tag != calculateTag(va) ||
        line->fetchKey != icacheFetchKey(ic, cpu->privileged)) return false;
    memcpy(&half, line->data + calculateLineIndex(va), sizeof(half));
    return true;
}

// A BL prefix runs here only when its suffix follows, as the step would stop at anything else. The suffix
// runs only straight after its prefix in the same run; others go to the step, which knows interrupted ones.
static void execFn_leanBlPrefix(struct ArmCpu *cpu, uint32_t instr) {
    uint16_t next;
    if (!cpuPrvLeanPeekHalf(cpu, cpu->curInstrPC + 2, next) || (next & 0xf800) != 0xf800) {
        cpu->leanExit = true;
        return;
    }
    execFn_thumb_bl_x_prefix<ARM_MEMORY_SYSTEM_ARM920T>(cpu, instr);
    cpu->leanBlNext = cpu->curInstrPC + 2;
}

static void execFn_leanBlSuffix(struct ArmCpu *cpu, uint32_t instr) {
    if (cpu->leanBlNext != cpu->curInstrPC) {
        cpu->leanExit = true;
        return;
    }
    cpu->leanBlNext = ~0u;
    execFn_thumb_bl_suffix<ARM_MEMORY_SYSTEM_ARM920T>(cpu, instr);
}

static uint32_t cpuPrvLeanDecodeArm(const struct icache *ic, uint32_t instr) {
    // The ARM710T's PC+12 forms go to the step, which runs its own interpreter copy.
    if (ic->arm710 && cpuPrvArm710PcShift(instr)) return cpuPrvCompressExecFn(execFn_leanExit);
    switch (cpuPrvLeanClassArm(instr)) {
        case LeanClass::plain: return cpuDecodeArm<ARM_MEMORY_SYSTEM_ARM920T>(instr);
        case LeanClass::check: return cpuPrvCompressExecFn(execFn_leanCheckArm);
        default: return cpuPrvCompressExecFn(execFn_leanExit);
    }
}

static uint32_t cpuPrvLeanDecodeThumb(uint16_t raw, uint32_t &translated) {
    translated = raw;
    switch (cpuPrvLeanClassThumb(raw)) {
        case LeanClass::plain: return cpuDecodeThumb<ARM_MEMORY_SYSTEM_ARM920T>(raw, translated);
        case LeanClass::thumbBx:
            return ((raw >> 3) & 15) == 15 ? cpuPrvCompressExecFn(execFn_leanThumbBx<true>)
                                           : cpuPrvCompressExecFn(execFn_leanThumbBx<false>);
        case LeanClass::blPrefix: return cpuPrvCompressExecFn(execFn_leanBlPrefix);
        case LeanClass::blSuffix: return cpuPrvCompressExecFn(execFn_leanBlSuffix);
        default: return cpuPrvCompressExecFn(execFn_leanExit);
    }
}

template <int size>
static FORCE_INLINE void cpuPrvLeanDecodeSlot(struct icache *ic, struct icacheline *line, unsigned offset,
                                              uint32_t &instr, uint32_t &decoded, uint32_t &cost) {
    if constexpr (size == 4) {
        memcpy(&instr, line->data + offset, 4);
        decoded = cpuPrvLeanDecodeArm(ic, instr);
        line->decoded[offset >> 1] = (decoded << DECODED_BITS_SHIFT) | DECODED_BITS_ARM;
        line->cost[offset >> 1] = icacheCostOf(ic, instr, false);
    } else {
        uint16_t raw;
        memcpy(&raw, line->data + offset, 2);
        decoded = cpuPrvLeanDecodeThumb(raw, instr);
        line->decoded[offset >> 1] = (decoded << DECODED_BITS_SHIFT) | DECODED_BITS_THUMB;
        line->translatedThumbInstructions[offset >> 1] = instr;
        line->cost[offset >> 1] = icacheCostOf(ic, raw, true);
    }
    cost = line->cost[offset >> 1];
}

// Notes that the decode cache holds code from the RAM line at pa. A newly noted page loses its lean TLB
// write entries, so every later store to it takes the slow path, which drops the decoded code when the
// store lands on a noted line.
static void cpuPrvLeanNoteCode(struct ArmCpu *cpu, uint32_t pa) {
    pa = cpuPrvArm920FoldPa(cpu, pa);
    if (cpu->leanCode->note(pa)) hostTlbFlush(&cpu->mem->hostTlb);
#ifdef FROND_DYNARMIC
    cpuPrvStoreWordsSync(cpu, pa);
#endif
}

// Fills the decode cache line for va from the host page at pa, as the ARM920T I-cache would fill its line.
static struct icacheline *cpuPrvLeanFillLine(struct ArmCpu *cpu, uint32_t va, bool privileged, uint32_t pa,
                                             const uint8_t *page, bool ram) {
    struct icache *ic = cpu->ic;
    if (ram) cpuPrvLeanNoteCode(cpu, pa);
    struct icacheline *line = ic->cache + calculateIndex(va);
    const uint8_t *data = page + (pa & 0xfe0u);
    // Decoding depends only on the word, so slots whose words are unchanged keep their decode.
    for (unsigned i = 0; i < sizeof(line->data); i += 4) {
        if (memcmp(line->data + i, data + i, 4)) {
            line->decoded[i >> 1] = 0;
            line->decoded[(i >> 1) + 1] = 0;
            memcpy(line->data + i, data + i, 4);
        }
    }
    line->revision = ic->revision;
    line->tag = calculateTag(va);
    line->fetchKey = icacheFetchKey(ic, privileged);
    ic->epoch++;
    return line;
}

// StrongARM late charges: a fetch from a line other than the last one logged, or an uncached fetch, goes to the
// model (cpuSa1100SetLate). mva is the fetch's MVA.
// first is 1 for the lean run's fetches, which come before the instruction's first clock; the step's fetch
// (cpuPrvLeanStepWord) already sees it.
static FORCE_INLINE void cpuPrvSaLateFetch(struct ArmCpu *cpu, uint32_t mva, bool cached, unsigned first = 1) {
    if (likely(!cpu->saLate) || (cached && (mva | 31) == cpu->saLateLine)) return;
    cpu->saLateLine = cached ? mva | 31 : ~0u;
    // A fetch sees the first clock of its instruction, as the step's (cpuCycleArm).
    cpuSa1100LateFetch(cpu, mva, cached, cpuSa1100LateNow(cpu) + first);
}

// The guarded step's fetch in Fast: the word from the decode cache, filling its line from a plain page
// where the I-cache would cache it, or straight from a plain page where it wouldn't. False for anything
// else (faults, pages that aren't plain), which the I-cache model then reads uncached.
bool cpuPrvLeanStepWord(void *ctx, uint32_t va, unsigned size, bool privileged, uint32_t *word) {
    struct ArmCpu *cpu = (struct ArmCpu *)ctx;
    struct icache *ic = cpu->ic;
    struct icacheline *line = ic->cache + calculateIndex(va);
    if (!(line->revision == ic->revision && line->tag == calculateTag(va) &&
          line->fetchKey == icacheFetchKey(ic, privileged))) {
        struct ArmMmu *mmu = cpu->memorySystem.mmu;
        const MMUTranslateResult r = mmuTranslate(mmu, va, privileged, false);
        if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
        const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
        bool ram = false;
        const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &ram);
        if (!page) return false;
        if (!ic->arm920Enabled || (mmuIsOn(mmu) && !MMU_TRANSLATE_RESULT_CACHEABLE(r))) {
            if (size == 2) {
                uint16_t half;
                memcpy(&half, page + (pa & 0xfffu), 2);
                *word = half;
            } else {
                memcpy(word, page + (pa & 0xfffu), 4);
            }
            if (unlikely(cpu->saLate)) cpuSa1100LateMap(cpu, va, pa, true);
            cpuPrvSaLateFetch(cpu, va, false, 0);
            return true;
        }
        if (unlikely(cpu->saLate)) cpuSa1100LateMap(cpu, va, pa, true);
        line = cpuPrvLeanFillLine(cpu, va, privileged, pa, page, ram);
    }
    cpuPrvSaLateFetch(cpu, va, true, 0);
    if (size == 2) {
        uint16_t half;
        memcpy(&half, line->data + calculateLineIndex(va), 2);
        *word = half;
    } else {
        memcpy(word, line->data + calculateLineIndex(va), 4);
    }
    return true;
}

// A fetch the decode cache can't answer: translate as the ARM920T I-cache does, and fill the line from the
// host page when Exact's I-cache would cache it. Uncached fetches are read and decoded every time, so they
// see memory as Exact does. False (nothing run) for anything that isn't a plain page or faults.
template <int size>
static __attribute__((noinline)) bool cpuPrvLeanFetchSlow(struct ArmCpu *cpu, uint32_t pc, uint32_t &instr,
                                                         uint32_t &decoded, uint32_t &cost) {
    struct icache *ic = cpu->ic;
    if ((pc & (size - 1)) || icacheArm920ContinuationPending(ic) || !cpu->leanPage) return false;
    struct ArmMmu *mmu = cpu->memorySystem.mmu;
    const MMUTranslateResult r = mmuTranslate(mmu, pc, cpu->privileged, false);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(r);
    bool ram = false;
    const uint8_t *page = cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &ram);
    if (!page) return false;
    // The ARM710T reads memory on every fetch, but keeps decoded lines here too: stores to their RAM lines drop
    // them (cpuPrvLeanNoteCode), and so do its CP15 control, TTB, domain, cache and TLB writes in Fast.
    if ((!ic->arm920Enabled && !ic->arm710) || (mmuIsOn(mmu) && !MMU_TRANSLATE_RESULT_CACHEABLE(r))) {
        if constexpr (size == 4) {
            memcpy(&instr, page + (pa & 0xfffu), 4);
            decoded = cpuPrvLeanDecodeArm(ic, instr);
            cost = icacheCostOf(ic, instr, false);
        } else {
            uint16_t raw;
            memcpy(&raw, page + (pa & 0xfffu), 2);
            decoded = cpuPrvLeanDecodeThumb(raw, instr);
            cost = icacheCostOf(ic, raw, true);
        }
        if (unlikely(cpu->saLate)) cpuSa1100LateMap(cpu, pc, pa, true);
        cpuPrvSaLateFetch(cpu, pc, false);
        return true;
    }
    if (unlikely(cpu->saLate)) cpuSa1100LateMap(cpu, pc, pa, true);
    cpuPrvSaLateFetch(cpu, pc, true);
    struct icacheline *line = cpuPrvLeanFillLine(cpu, pc, cpu->privileged, pa, page, ram);
    cpuPrvLeanDecodeSlot<size>(ic, line, calculateLineIndex(pc), instr, decoded, cost);
    return true;
}

template <int size>
static FORCE_INLINE bool cpuPrvLeanFetch(struct ArmCpu *cpu, uint32_t pc, uint32_t &instr, uint32_t &decoded,
                                         uint32_t &cost) {
    // Lines are by MVA, as the I-cache model keeps them (icacheArm920Word).
    pc = cpuPrvMva(cpu, pc);
    struct icache *ic = cpu->ic;
    struct icacheline *line = ic->cache + calculateIndex(pc);
    if (likely(!(pc & (size - 1)) && line->revision == ic->revision && line->tag == calculateTag(pc) &&
               line->fetchKey == icacheFetchKey(ic, cpu->privileged))) {
        cpuPrvSaLateFetch(cpu, pc, true);
        const unsigned offset = calculateLineIndex(pc);
        const uint32_t cached = line->decoded[offset >> 1];
        constexpr uint32_t kind = size == 4 ? DECODED_BITS_ARM : DECODED_BITS_THUMB;
        if (likely((cached & DECODED_BITS) == kind)) {
            decoded = int32_t(cached) >> DECODED_BITS_SHIFT;
            if constexpr (size == 4) memcpy(&instr, line->data + offset, 4);
            else instr = line->translatedThumbInstructions[offset >> 1];
            cost = line->cost[offset >> 1];
            return true;
        }
        cpuPrvLeanDecodeSlot<size>(ic, line, offset, instr, decoded, cost);
        return true;
    }
    return cpuPrvLeanFetchSlow<size>(cpu, pc, instr, decoded, cost);
}

// Runs while the clocks charged are under the budget and the instructions under the count. An instruction
// whose charge would pass the budget is left for the step, so the run never passes it.
template <int size>
static uint32_t cpuPrvLeanLoop(struct ArmCpu *cpu) {
    uint32_t done = 0;
    while (cpu->leanDone < cpu->leanBudget && cpu->leanRetired < cpu->leanCount) {
        const uint32_t pc = cpu->regs[REG_NO_PC];
        uint32_t instr, decoded, cost;
        if (unlikely(cpu->codeHookCount) && cpuPrvCodeHookAt(cpu, pc)) break;
        cpu->curInstrPC = pc;
        if (!cpuPrvLeanFetch<size>(cpu, pc, instr, decoded, cost)) break;
        const uint32_t charge = cpuPrvSlotCharge(cpu, cost);
        if (charge > cpu->leanBudget - cpu->leanDone) break;
        cpu->leanCharge = charge;
        cpu->regs[REG_NO_PC] = pc + size;
        cpu->leanInstr = instr;
        // Accesses of an instruction the step runs again are counted there, not here.
        const uint64_t bus = cpu->leanBus;
        cpuPrvDecompressExecFn(decoded)(cpu, instr);
        if (unlikely(cpu->leanExit)) {
            cpu->regs[REG_NO_PC] = pc;
            cpu->leanBus = bus;
            break;
        }
        cpu->leanDone += charge;
        ++cpu->leanRetired;
        ++done;
        if (cpu->slowPath) break;
    }
    return done;
}

uint32_t cpuArm920RunLean(ArmCpu *cpu, uint32_t budget, uint32_t *blNext, uint64_t *busAccesses, uint32_t *clocks) {
    return cpuArm920RunLeanFor(cpu, budget, UINT32_MAX, blNext, busAccesses, clocks);
}

uint32_t cpuArm920RunLeanFor(ArmCpu *cpu, uint32_t budget, uint32_t count, uint32_t *blNext, uint64_t *busAccesses,
                             uint32_t *clocks) {
    FROND_COST_GRANT();
    FROND_COST_SCOPE(kCostLean);
    *blNext = ~0u;
    *busAccesses = 0;
    if (clocks) *clocks = 0;
    if (!cpuPrvFastBlocksModel(cpu) || (cpuPrvArmOnly<ARM_KIND_ANY>(cpu) && !cpu->saLate) || !cpu->leanPage) return 0;
    // As cpuArm920JitCanRun: an armed StrongARM read buffer is the interpreter's.
    if (cpu->saLate && cpu->sa1100ReadBufferActive) return 0;
    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                              SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
    if (cpu->slowPath || cpu->arm920Waiting || cpu->modePace || cpu->nativeCallDepth || cpu->nativePc[0] ||
        cpu->debugStub || icacheArm920ContinuationPending(cpu->ic))
        return 0;
    cpu->leanRun = true;
    cpu->leanExit = false;
    cpu->leanBlNext = ~0u;
    cpu->leanBus = 0;
    cpu->leanDone = 0;
    cpu->leanRetired = 0;
    cpu->leanCharge = 1;
    cpu->leanBudget = budget;
    cpu->leanCount = count;
    uint32_t done = 0;
    for (;;) {
        done += cpu->T ? cpuPrvLeanLoop<2>(cpu) : cpuPrvLeanLoop<4>(cpu);
        // Carry on only past an ARM/Thumb switch; a failed fetch leaves no slow path reason.
        if (cpu->leanDone >= cpu->leanBudget || done >= count || cpu->leanExit || cpu->slowPath != SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE) break;
        cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
    }
    cpu->leanRun = false;
    cpu->leanExit = false;
    // StrongARM late charges: the clock the model's records count from.
    if (cpu->saLate) cpu->costClock += cpu->leanDone;
    *blNext = cpu->leanBlNext;
    *busAccesses = cpu->leanBus;
    if (clocks) *clocks = cpu->leanDone;
    return done;
}
