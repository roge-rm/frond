//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The ARM926EJ-S interpreter copy and Exact's quiet-span runner for it.
#include "CPU_exec.inc"
#include "arm926_jit_lines.h"

template uint32_t cpuDecodeArm<ARM_MEMORY_SYSTEM_ARM926EJS>(uint32_t instr);
template uint32_t cpuDecodeThumb<ARM_MEMORY_SYSTEM_ARM926EJS>(uint16_t instr, uint32_t &translatedInstr);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, true>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, false>(struct ArmCpu *cpu, uint32_t cycles);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM926EJS, true>(struct ArmCpu *cpu);
template uint32_t cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM926EJS, false>(struct ArmCpu *cpu);

#ifdef FROND_DYNARMIC
bool jitArm926Plain(uint32_t word, bool thumb, uint32_t pc) {
    if (thumb) {
        const uint16_t half = uint16_t(word >> ((pc & 2) * 8));
        return half < 0x4400 || (half & 0xff00) == 0xb000;
    }
    if (word >> 28 == 15 || (word & 0x0c000000) || (!(word & 0x02000000) && (word & 0x10))) return false;
    const unsigned opcode = (word >> 21) & 15;
    const unsigned dest = (word >> 12) & 15;
    if (opcode >= 8 && opcode <= 11) return (word & (1 << 20)) && dest == 0;
    if ((opcode == 13 || opcode == 15) && ((word >> 16) & 15)) return false;
    return dest != 15;
}

#endif

uint32_t cpuArm926RunExact(ArmCpu *cpu, uint32_t budget, uint32_t count, const uint32_t *stops, uint32_t stopCount,
                           uint32_t rangeStart, uint32_t rangeEnd, ArmExactCheck check, void *context,
                           ArmExactRun *run) {
    FROND_COST_GRANT();
    if (cpu->T)
        return cpuPrvRunExact<true, true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check, context,
                                         run);
    return cpuPrvRunExact<true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check, context, run);
}

uint32_t cpuArm926RunFast(ArmCpu* cpu, uint32_t budget, uint32_t count, const uint32_t* stops, uint32_t stopCount,
                          uint32_t rangeStart, uint32_t rangeEnd, ArmExactCheck check, void* context,
                          ArmExactRun* run) {
    FROND_COST_GRANT();
    // The CLIÉ board still needs stop PCs, instruction limits and the faulting instruction's registers.
    if (stopCount && cpu->arm920DataCache && !cpu->ic->costOn && !cpu->costMemory) {
        auto& cache = *cpu->arm920DataCache;
        const bool resident = cache.arm926ResidentRead;
        const bool boardFast = cache.arm926BoardFast;
        cache.arm926ResidentRead = true;
        cache.arm926BoardFast = true;
        const auto execute = cpu->T ? cpuPrvRunExact<true, true, true, true, true>
                                    : cpuPrvRunExact<true, false, true, true, true>;
        const auto clocks = execute(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check, context, run,
                                    UINT32_MAX, UINT32_MAX, false, nullptr);
        cache.arm926BoardFast = boardFast;
        cache.arm926ResidentRead = resident;
        return clocks;
    }
    if (cpu->T)
        return cpuPrvRunExact<true, true, true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check,
                                                context, run);
    return cpuPrvRunExact<true, false, true>(cpu, budget, count, stops, stopCount, rangeStart, rangeEnd, check,
                                             context, run);
}

uint32_t cpuArm926RunTimedFast(ArmCpu* cpu, uint32_t budget, uint32_t stop, ArmExactCheck check,
                               void* context, ArmExactRun* run) {
    FROND_COST_GRANT();
    if (cpu->T)
        return cpuPrvRunExact<true, true, true, true, false, false, true>(cpu, budget, budget, &stop, 1, 0, 0,
                                                                         check, context, run);
    return cpuPrvRunExact<true, false, true, true, false, false, true>(cpu, budget, budget, &stop, 1, 0, 0,
                                                                      check, context, run);
}

uint32_t cpuArm926RunDmaCacheLoop(ArmCpu* cpu, uint32_t budget, bool clean) {
    FROND_COST_GRANT();
    constexpr uint32_t cleared = SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                 SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE;
    auto* ic = cpu->ic;
    auto* cache = cpu->arm920DataCache;
    if (budget < 4 || cpu->model != ArmCpuModel::arm926ejs || cpu->T || !cpu->privileged ||
        cpu->codeHookCount || cpu->exactStopCount || cpu->nativeCallDepth || cpu->nativePc[0] ||
        cpu->debugStub || cpu->modePace || cpu->arm920Waiting || cpu->leanPage || cpu->cyclesInProgress ||
        (cpu->slowPath & ~cleared) || cpu->jitHint.pending || cpu->costMemory || ic->costOn ||
        ic->arm920Prefetched || icacheArm920ContinuationPending(ic) || cache->guard.active ||
        cpuStepInterruptDue(cpuStepView(cpu)) || patchDispatchTailpatchPending(cpu->patchDispatch))
        return 0;
#ifdef FROND_DYNARMIC
    if (cpu->jit && !cpu->jitLoopOnly) return 0;
#endif
    auto& address = cpu->regs[0];
    const uint32_t end = cpu->regs[1];
    if ((address & 31) || address >= end) return 0;
    const uint32_t passes = std::min(budget / 4, (end - address - 1) / 32);
    if (!passes) return 0;

    const uint32_t pc = cpu->regs[REG_NO_PC];
    const uint32_t words[] = {clean ? 0xee070f3au : 0xee070f36u, 0xe2800020, 0xe1500001, 0x3afffffb};
    for (unsigned slot = 0; slot < std::size(words); ++slot) {
        uint32_t word, pa;
        if (!cpuArm920ExactPeekFetch(cpu, pc + slot * 4, &word, &pa) || word != words[slot]) return 0;
    }

    const auto& ram = cpu->mem->regions[REGION_RAM];
    const uint32_t epoch = ic->epoch;
    uint32_t clocks = 0;
    CycleProgress progress(cpu, &clocks);
    for (uint32_t pass = 0; pass < passes; ++pass) {
        const unsigned set = armCacheSet<true>(address);
        const unsigned base = armCacheWayBase<true>(set);
        auto* tags = cache->tags[set & 7] + base;
        const unsigned way = arm926FindTag(tags, address);
        auto* line = way < 4 ? &cache->lines[set & 7][base + way] : nullptr;
        if (clean && line && line->dirty &&
            (!cache->ramSupported || !ram.ub || line->pa < ram.pa || uint64_t(line->pa) + 32 > ram.ub))
            break;

        if (!clocks) cpuClearSlowPath(cpu, cleared);
        cpu->curInstrPC = pc;
        cpu->regs[REG_NO_PC] = pc + 4;
        ++clocks;
        if (line) {
            if (clean) {
                if (!cache->clean(*line)) {
                    execFn_invalid<ARM_MEMORY_SYSTEM_ARM926EJS, false>(cpu, words[0]);
                    break;
                }
            } else {
                cpuArm926ForgetDataLine(cpu, line->va);
                line->valid = false;
                tags[way] = 1;
            }
        }
        if (cpu->slowPath || ic->epoch != epoch) break;

        address += 32;
        const uint32_t diff = address - end;
        cpu->flags = (diff & ARM_SR_N) | (cpuPrvSignedSubtractionOverflows(address, end, diff) ? ARM_SR_V : 0);
        cpu->curInstrPC = pc + 12;
        cpu->regs[REG_NO_PC] = pc;
        clocks += 3;
    }
    cpu->costClock += clocks;
    return clocks;
}

uint32_t cpuArm926RunBoardFast(ArmCpu* cpu, uint32_t budget, ArmExactCheck check, void* context, ArmExactRun* run,
                               uint32_t delayPc, uint32_t blankCheckPc) {
    FROND_COST_GRANT();
    if (cpu->T || (delayPc == UINT32_MAX && blankCheckPc == UINT32_MAX))
        return cpuArm926RunFast(cpu, budget, budget, nullptr, 0, 0, 0, check, context, run);
    return cpuPrvRunExact<true, false, true>(cpu, budget, budget, nullptr, 0, 0, 0, check, context,
                                             run, delayPc, blankCheckPc);
}

uint32_t cpuArm926RunBoardFastCount(ArmCpu* cpu, uint32_t budget, ArmExactCheck check, void* context,
                                   uint32_t& executed, uint32_t delayPc, uint32_t blankCheckPc) {
    FROND_COST_GRANT();
    ArmExactRun run;
    uint32_t clocks;
    if (cpu->ic->costOn || cpu->costMemory) {
        clocks = cpuArm926RunBoardFast(cpu, budget, check, context, &run, delayPc, blankCheckPc);
    } else if (cpu->T) {
        clocks = cpuPrvRunExact<true, true, true, false, true>(cpu, budget, budget, nullptr, 0, 0, 0,
                                                            check, context, &run);
    } else {
        auto* cache = cpu->arm920DataCache;
        const bool resident = cache->arm926ResidentRead;
        cache->arm926BoardFast = true;
        cache->arm926ResidentRead = true;
        clocks = cpuPrvRunExact<true, false, true, false, true>(cpu, budget, budget, nullptr, 0, 0, 0,
                                                             check, context, &run, delayPc, blankCheckPc, true);
        cache->arm926ResidentRead = resident;
        cache->arm926BoardFast = false;
    }
    executed = run.count;
    return clocks;
}

uint32_t cpuArm926RunMixed(ArmCpu* cpu, Arm926MixedState& state, uint32_t budget, ArmExactCheck check, void* context,
                           uint32_t& executed, uint32_t delayPc, uint32_t blankCheckPc) {
    FROND_COST_GRANT();
#ifdef FROND_DYNARMIC
    if (cpu->jitArm926Blocks && cpu->jit && !cpu->T && !cpu->ic->costOn && !cpu->costMemory) {
        ArmExactRun run;
        auto& cache = *cpu->arm920DataCache;
        const bool resident = cache.arm926ResidentRead;
        cache.arm926ResidentRead = true;
        const uint32_t clocks = cpuPrvRunExact<true, false, false, false, true, true>(
            cpu, budget, budget, nullptr, 0, 0, 0, check, context, &run, delayPc, blankCheckPc, true, &state);
        cache.arm926ResidentRead = resident;
        executed = run.count;
        return clocks;
    }
#endif
    return cpuArm926RunExactCount(cpu, budget, check, context, executed, delayPc, blankCheckPc);
}

uint32_t cpuArm926RunExactCount(ArmCpu* cpu, uint32_t budget, ArmExactCheck check, void* context,
                              uint32_t& executed, uint32_t delayPc, uint32_t blankCheckPc) {
    FROND_COST_GRANT();
    ArmExactRun run;
    if (!cpu->ic->costOn) {
        static const bool loopFolds = [] {
            const char* value = std::getenv("FROND_NOKIA770_LOOP_FOLDS");
            return value && std::strcmp(value, "1") == 0;
        }();
        const auto clocks = cpu->T
            ? cpuPrvRunExact<true, true, false, false, true>(cpu, budget, budget, nullptr, 0, 0, 0, check, context, &run)
            : cpuPrvRunExact<true, false, false, false, true>(cpu, budget, budget, nullptr, 0, 0, 0, check,
                                                            context, &run, delayPc, blankCheckPc, loopFolds);
        executed = run.count;
        return clocks;
    }
    const auto clocks = cpu->T ? cpuPrvRunExact<true, true, false, false>(cpu, budget, budget, nullptr, 0, 0, 0, check,
                                                                       context, &run)
                               : cpuPrvRunExact<true, false, false, false>(cpu, budget, budget, nullptr, 0, 0, 0, check,
                                                                        context, &run);
    executed = run.count;
    return clocks;
}
