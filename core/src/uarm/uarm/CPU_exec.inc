//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The interpreter: instruction handlers, decoders and cycle loops. Each CPU_exec_*.cpp includes this and
// instantiates it for its own kinds, so each kind's handlers build in their own file.
#include "CPU_internal.h"
#include "CeClipboardCall.h"
#include "arm1136_crc.h"
#include <cassert>
#include "gles_hle_interp.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"

template <int memorySystemKind, bool wasT>
static void execFn_invalid(struct ArmCpu *cpu, uint32_t instr);

// On the ARM920T the NV condition forms are undefined, except PLD, which never executes there: the HP
// iPAQ rx1950's bootloader has PLD in its copy loops and runs on the real ARM920T.
template <int memorySystemKind, bool wasT>
void execFn_noop(struct ArmCpu *cpu, uint32_t instr) {
    if (armKindIsArm920(memorySystemKind) && (instr >> 28) == 15 && (instr & 0x0D70F000UL) != 0x0550F000UL)
        execFn_invalid<memorySystemKind, wasT>(cpu, instr);
}

// PACE entrypoint was called from ARM: regular invocation
template <int memorySystemKind>
static void execFn_paceEnter(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t fsr = 0;

    for (uint8_t reg : {REG_NO_LR, 11, 10, 9, 8, 7, 6, 5, 4, 0}) {
        cpu->regs[REG_NO_SP] -= 4;

        if (!cpuPrvMemOp<memorySystemKind, 4, true>(cpu, &cpu->regs[reg], cpu->regs[REG_NO_SP],
                                                    cpu->privileged, &fsr))
            return cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->regs[REG_NO_SP], true, false, fsr);
    }

    paceSetPriviledged(cpu->privileged);
    paceSetStatePtr(cpu->regs[0]);

    if (!paceLoad68kState()) return cpuPrvHandlePaceMemoryFault(cpu, __func__);

    cpu->modePace = true;
    cpu->paceOffset = cpu->curInstrPC - cpu->pacePatch->enterPace;

    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

#ifdef TRACE_PACE
    fprintf(stderr, "enter PACE\n");
#endif

    return;
}

// PACE execution was resumed from ARM: resume after interrupt / exception
static void execFn_paceResume(struct ArmCpu *cpu, uint32_t instr) {
    paceSetPriviledged(cpu->privileged);
    paceSetStatePtr(cpu->regs[0]);

    if (!paceLoad68kState()) return cpuPrvHandlePaceMemoryFault(cpu, __func__);

    cpu->modePace = true;
    cpu->paceOffset = cpu->curInstrPC - 4 - cpu->pacePatch->enterPace;
    cpu->regs[REG_NO_PC] = cpu->paceOffset + cpu->pacePatch->resumePace;

    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

#ifdef TRACE_PACE
    fprintf(stderr, "resume PACE\n");
#endif
}

// PACE was reentered after a callout
template <int memorySystemKind>
static void execFn_paceReturnFromCallout(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t fsr = 0;

    // restore r0 / state pointer from stack
    if (!cpuPrvMemOp<memorySystemKind, 4, false>(cpu, &cpu->regs[0], cpu->regs[REG_NO_SP],
                                                 cpu->privileged, &fsr))
        return cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->regs[REG_NO_SP], false, false, fsr);

    // restore r9 / dispatch table pointer from stack
    if (!cpuPrvMemOp<memorySystemKind, 4, false>(cpu, &cpu->regs[9], cpu->regs[REG_NO_SP] + 24,
                                                 cpu->privileged, &fsr))
        return cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->regs[REG_NO_SP] + 24, false, false, fsr);

    paceSetPriviledged(cpu->privileged);
    paceSetStatePtr(cpu->regs[0]);

    if (!paceLoad68kState()) return cpuPrvHandlePaceMemoryFault(cpu, __func__);

    cpu->modePace = true;
    cpu->paceOffset = cpu->curInstrPC - 8 - cpu->pacePatch->enterPace;
    cpu->regs[REG_NO_PC] = cpu->paceOffset + cpu->pacePatch->resumePace;

    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

#ifdef TRACE_PACE
    fprintf(stderr, "PACE return from callout\n");
#endif
}

// The ROM PACE has finished the instruction native PACE faulted on (cpuPrvPaceRomFallback)
// and is about to dispatch the next one: r10 is its address + 4, r4 the SR, r8 its opcode
// and [sp] the state. Stores them as the ROM PACE's own exit does, then resumes native PACE.
template <int memorySystemKind>
static void execFn_paceDispatch(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t fsr = 0;
    uint32_t state = 0;

    if (!cpuPrvMemOp<memorySystemKind, 4, false>(cpu, &state, cpu->regs[REG_NO_SP], cpu->privileged,
                                                 &fsr))
        return cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->regs[REG_NO_SP], false, false, fsr);

    const struct {
        uint32_t offset, value;
    } stores[] = {{0x44, cpu->regs[10] - 4}, {0x48, cpu->regs[4]}, {0, cpu->regs[8]}};
    for (auto store : stores) {
        if (!cpuPrvMemOp<memorySystemKind, 4, true>(cpu, &store.value, state + store.offset,
                                                    cpu->privileged, &fsr))
            return cpuPrvHandleMemErr<memorySystemKind>(cpu, state + store.offset, true, false, fsr);
    }

    // r9 is the caller's again, as native PACE callouts expect.
    if (!cpuPrvMemOp<memorySystemKind, 4, false>(cpu, &cpu->regs[9], cpu->regs[REG_NO_SP] + 24,
                                                 cpu->privileged, &fsr))
        return cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->regs[REG_NO_SP] + 24, false, false, fsr);

    cpu->regs[0] = state;
    paceSetPriviledged(cpu->privileged);
    paceSetStatePtr(state);

    if (!paceLoad68kState()) return cpuPrvHandlePaceMemoryFault(cpu, __func__);

    cpu->modePace = true;
    cpu->regs[REG_NO_PC] = cpu->paceOffset + cpu->pacePatch->resumePace;

    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);
}

// TG50 automatic library Sleep/Wake, in place of "mov r3, #0" before "bl 200ec798".
// r7 is the 68k state, r1 the library table index. The refnum goes in the free stack word
// below A7; 200de128 then reserves argBytes + 4 under A7, so the library sees it at 8(A6)
// after LINK, and A7 is back where it was when the call returns. If A7 is odd or the write
// fails, the call keeps the firmware's zero-argument form.
template <int memorySystemKind>
static void execFn_tg50LibraryRefnum(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t fsr = 0;
    uint32_t a7 = 0;
    cpu->regs[3] = 0;
    if (!cpuPrvMemOpEx<memorySystemKind, 4, false>(cpu, &a7, cpu->regs[7] + 0x40,
                                                   cpu->privileged, &fsr) ||
        (a7 & 1) || a7 < 2)
        return;
    // 68k memory is big-endian.
    uint16_t refnum = __builtin_bswap16(uint16_t(cpu->regs[1]));
    if (cpuPrvMemOpEx<memorySystemKind, 2, true>(cpu, &refnum, a7 - 2, cpu->privileged, &fsr))
        cpu->regs[3] = 2;
}

// Charges a peephole the clocks of the ADS routine it replaces, less the 1 its own slot charged, and
// runs that routine's loads and stores through the data cache model in order. before: the registers as
// the peephole found them.
template <int memorySystemKind>
static void cpuPrvPeepholeCharge(struct ArmCpu *cpu, uint32_t instr, const uint32_t *before) {
    if (!cpu->ic->costOn) return;
    if (unlikely(cpu->observer != nullptr)) ++cpu->observer->charges.routines;
    size_t count = 0;
    const uint32_t *words = peepholeRoutine(instr, &count);
    uint32_t regs[16];
    std::memcpy(regs, before, sizeof(regs));
    uint32_t flags = cpu->flags & 0xf0000000UL;
    uint32_t owed = 1;
    const auto charge = [cpu, &owed](uint32_t c) {
        const uint32_t taken = c < owed ? c : owed;
        owed -= taken;
        cpu->jitHint.pending += c - taken;
    };
    const auto access = [cpu](uint32_t va, bool store) {
        if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU) {
            uint8_t info;
            if (cpu->costMemory && cpuPrvPeepholeCostInfo(cpu, va, store, &va, &info))
                cpuPrvChargeAccess(cpu, va, info, store);
        } else {
            (void)cpu, (void)va, (void)store;
        }
    };
    size_t from = 0;
    if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU) {
        // A long memcpy's block loop, all but its last pass, at once (Fast only).
        if (instr == INSTR_PEEPHOLE_ADS_MEMCPY && regs[2] >= 64 && cpu->costJitHint && cpuPrvCopyLoopOn) {
            cost::runRoutine(words, count, regs, flags, cost::Core(cpu->costCore), charge, access,
                             PEEPHOLE_MEMCPY_LOOP);
            from = PEEPHOLE_MEMCPY_LOOP;
            cpuPrvCostCopyLoop(cpu, words + from, regs);
        }
    }
    cost::runRoutine(words, count, regs, flags, cost::Core(cpu->costCore), charge, access, 1u << 24, from);
}

static void execFn_peephole_ADC_udiv10(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t before[16];
    std::memcpy(before, cpu->regs, sizeof(before));
    const uint32_t num = cpuPrvGetRegNotPC(cpu, 0);

    cpuPrvSetRegNotPC(cpu, 0, num / 10ul);
    cpuPrvSetRegNotPC(cpu, 1, num % 10ul);

    cpuPrvSetPC(cpu, cpuPrvGetRegNotPC(cpu, REG_NO_LR));
    cpuPrvPeepholeCharge<ARM_MEMORY_SYSTEM_MMU>(cpu, instr, before);
}

static void execFn_peephole_ADC_sdiv10(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t before[16];
    std::memcpy(before, cpu->regs, sizeof(before));
    const int32_t num = cpuPrvGetRegNotPC(cpu, 0);

    cpuPrvSetRegNotPC(cpu, 0, num / 10l);
    cpuPrvSetRegNotPC(cpu, 1, num % 10l);

    cpuPrvSetPC(cpu, cpuPrvGetRegNotPC(cpu, REG_NO_LR));
    cpuPrvPeepholeCharge<ARM_MEMORY_SYSTEM_MMU>(cpu, instr, before);
}

template <int memorySystemKind>
static void execFn_peephole_ADC_memcpy(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t before[16];
    std::memcpy(before, cpu->regs, sizeof(before));
    uint32_t src = cpuPrvGetRegNotPC(cpu, 1);
    uint32_t dest = cpuPrvGetRegNotPC(cpu, 0);
    uint32_t size = cpuPrvGetRegNotPC(cpu, 2);

    // This should not be necessary, but it works around a bug where UDMH fails to
    // invalidate the cache...
    icacheInvalRange(cpu->ic, dest, size);

    MemcpyResult result;
    if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU) {
        memcpy_armToArm(dest, src, size, cpu->privileged, cpu->mem, cpu->memorySystem.mmu, &result);
    } else {
        memcpy_armToArm(dest, src, size, cpu->privileged, cpu->mem, cpu->memorySystem.mpu, &result);
    }

    if (!result.ok) {
        cpuPrvHandleMemErr<memorySystemKind>(cpu, result.faultAddr, result.wasWrite, false, result.fsr);
    } else {
        cpuPrvSetPC<memorySystemKind>(cpu, cpuPrvGetRegNotPC(cpu, REG_NO_LR));
        cpuPrvPeepholeCharge<memorySystemKind>(cpu, instr, before);
    }
}

template <int memorySystemKind, bool wasT>
static void execFn_invalid(struct ArmCpu *cpu, uint32_t instr) {
    // StrongARM falls through unallocated NV words, including CE's abort handler literals.
    if constexpr (!wasT)
        if (cpu->model == ArmCpuModel::sa1100 && (instr >> 28) == 15) return;
    ++cpu->undefinedCount;
    cpu->undefinedPc = cpu->curInstrPC;
    cpu->undefinedInstr = instr;
    if (cpu->undefinedHook) cpu->undefinedHook(cpu->undefinedHookContext, cpu->curInstrPC, instr);
    // A guest whose own handler takes the exception can loop on it, so the log gets the first 16 and then
    // every power of two, with the count.
    static std::atomic<uint64_t> logged{0};
    const uint64_t n = logged.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 16 || !(n & (n - 1)))
        fprintf(stderr, "Invalid instr 0x%08lx seen at 0x%08lx with CPSR 0x%08lx (undefined %llu)\n",
                (unsigned long)instr, (unsigned long)cpu->curInstrPC,
                (unsigned long)cpuPrvMaterializeCPSR(cpu), (unsigned long long)n);

    cpuPrvException<memorySystemKind>(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_UND, cpu->curInstrPC + (wasT ? 2 : 4),
                    ARM_SR_MODE_UND | ARM_SR_I);
}

template <int memorySystemKind, bool wasT>
static void execFn_invalidMedia(struct ArmCpu* cpu, uint32_t instr) {
    // StrongARM treats this space as undefined only when the ARM condition passes.
    if (cpu->model == ArmCpuModel::sa1100 && (instr >> 28) != 15 && cpuPrvConditionFails(cpu, instr))
        return;
    execFn_invalid<memorySystemKind, wasT>(cpu, instr);
}

template <int memorySystemKind, bool wasT, bool align2>
static void execFn_b2thumb(struct ArmCpu *cpu, uint32_t instr) {
    if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    uint32_t ea;

    ea = instr << 8;
    ea = ((int32_t)ea) >> 7;
    ea += 4;
    if (!wasT) ea <<= 1;
    ea += cpu->curInstrPC;

    if (align2) ea += 2;
    cpu->regs[REG_NO_LR] = cpu->curInstrPC + (wasT ? 2 : 4);
    if (!cpu->T) ea |= 1UL;  // set T flag if needed

    cpuPrvSetPC<memorySystemKind>(cpu, ea);
}

template <int memorySystemKind, bool wasT, bool two>
static void execFn_cp_mem2reg(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t addBefore, addAfter;
    uint_fast8_t mode, cpNo;
    uint8_t memVal8;

    if (two && armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);
    if (cpuPrvConditionFails(cpu, instr)) return;

    cpNo = (instr >> 8) & 0x0F;
    if constexpr (armKindIsArm1136(memorySystemKind)) {
        if (!two && (cpNo == 10 || cpNo == 11)) {
            if (!armVfpV2Execute(cpu, cpu->vfpV2, instr)) execFn_invalid<memorySystemKind, wasT>(cpu, instr);
            return;
        }
    }
    mode = cpuPrvArmAdrMode_5(cpu, instr, &addBefore, &addAfter, &memVal8);

    if (cpNo >= 14) {
        // ARM1136 CP15 checks its user-accessible range transfers in the callback.
        if (!cpu->privileged && !(armKindIsArm1136(memorySystemKind) && cpNo == 15 && !two &&
                                 (mode & ARM_MODE_5_RR))) goto invalid_instr;
    } else if (!(cpu->CPAR & (1UL << cpNo)))  // others are access-controlled by CPAR
        goto invalid_instr;

    if (mode & ARM_MODE_5_RR) {  // handle MCRR, MRCC
        if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

        if (!cpu->coproc[cpNo].twoRegF ||
            !cpu->coproc[cpNo].twoRegF(cpu, cpu->coproc[cpNo].userData, !!(instr & 0x00100000UL),
                                       (instr >> 4) & 0x0F, (instr >> 12) & 0x0F,
                                       (instr >> 16) & 0x0F, instr & 0x0F))
            goto invalid_instr;
    } else {  // handle LDC/STC

        if (!cpu->coproc[cpNo].memAccess ||
            !cpu->coproc[cpNo].memAccess(cpu, cpu->coproc[cpNo].userData, two,
                                         !!(instr & 0x00400000UL), !(instr & 0x00100000UL),
                                         (instr >> 12) & 0x0F, mode & ARM_MODE_5_REG, addBefore,
                                         addAfter, (mode & ARM_MODE_5_IS_OPTION) ? &memVal8 : NULL))
            goto invalid_instr;
    }

    return;

invalid_instr:
    execFn_invalid<memorySystemKind, wasT>(cpu, instr);
}

template <int memorySystemKind, bool wasT, bool two>
static void execFn_cp_dp(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t cpNo;

    if (two && armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);
    if (cpuPrvConditionFails(cpu, instr)) return;

    cpNo = (instr >> 8) & 0x0F;
    if constexpr (armKindIsArm1136(memorySystemKind)) {
        if (!two && (cpNo == 10 || cpNo == 11)) {
            if (!armVfpV2Execute(cpu, cpu->vfpV2, instr)) execFn_invalid<memorySystemKind, wasT>(cpu, instr);
            return;
        }
    }

    if (cpNo >= 14) {
        // ARM1136 CP15 checks its user-accessible register transfers itself.
        if (!cpu->privileged && !(armKindIsArm1136(memorySystemKind) && cpNo == 15 && !two &&
                                 (instr & 0x10u))) goto invalid_instr;
    } else if (!(cpu->CPAR & (1UL << cpNo)))  // others are access-controlled by CPAR
        goto invalid_instr;

    if (instr & 0x00000010UL) {  // MCR[2]/MRC[2]

        if (!cpu->coproc[cpNo].regXfer ||
            !cpu->coproc[cpNo].regXfer(cpu, cpu->coproc[cpNo].userData, two,
                                       !!(instr & 0x00100000UL), (instr >> 21) & 0x07,
                                       (instr >> 12) & 0x0F, (instr >> 16) & 0x0F, instr & 0x0F,
                                       (instr >> 5) & 0x07))
            goto invalid_instr;
    } else {  // CDP

        if (!cpu->coproc[cpNo].dataProcessing ||
            !cpu->coproc[cpNo].dataProcessing(
                cpu, cpu->coproc[cpNo].userData, two, (instr >> 20) & 0x0F, (instr >> 12) & 0x0F,
                (instr >> 16) & 0x0F, instr & 0x0F, (instr >> 5) & 0x07))
            goto invalid_instr;
    }

    return;

invalid_instr:
    execFn_invalid<memorySystemKind, wasT>(cpu, instr);
}

template <int memorySystemKind, bool wasT, int tag>
static void execFn_swb(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t op1, ea, memVal32;
    bool ok;
    uint_fast8_t fsr;
    uint8_t memVal8;

    if (cpuPrvConditionFails(cpu, instr)) return;

    if constexpr (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU) {
        if (armKindIsArm920(memorySystemKind) && (tag == 0 || tag == 4)) {
            ea = cpuPrvGetRegNotPC(cpu, (instr >> 16) & 0x0f);
            const unsigned size = tag == 0 ? 4 : 1;
            if (size == 4 && (ea & 3)) {
                if (cp15MMUAlignmentEnabled(cpu->cp15.cp15mmu))
                    return cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, 1);
                ea &= ~3u;
            }
            for (bool writing : {false, true}) {
                const auto translation = mmuTranslate(cpu->memorySystem.mmu, cpuPrvMva(cpu, ea), cpu->privileged, writing);
                if (!MMU_TRANSLATE_RESULT_OK(translation))
                    return cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, writing, false, MMU_TRANSLATE_RESULT_FSR(translation));
                auto* dc = cp15MMUArm920DataCache(cpu->cp15.cp15mmu);
                dc->mem = cpu->mem;
                if (!dc->supported(MMU_TRANSLATE_RESULT_PA(translation), size, writing))
                    return cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, writing, false, 0);
            }
        }
    }

    switch (tag) {
        case 0:  // SWP

            ea = cpuPrvGetRegNotPC(cpu, (instr >> 16) & 0x0F);
            ok = cpuPrvMemOp<memorySystemKind, 4, false>(cpu, &memVal32, ea, cpu->privileged, &fsr);
            if (!ok) {
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                return;
            }
            op1 = (ea & 3) ? cpuPrvROR(memVal32, (ea & 3) * 8) : memVal32;
            memVal32 = cpuPrvGetRegNotPC(cpu, instr & 0x0F);
            ok = cpuPrvMemOp<memorySystemKind, 4, true>(cpu, &memVal32, ea, cpu->privileged, &fsr);
            if (!ok) {
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, true, false, fsr);
                return;
            }
            cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, op1);
            break;

        case 4:  // SWPB

            ea = cpuPrvGetRegNotPC(cpu, (instr >> 16) & 0x0F);
            ok = cpuPrvMemOp<memorySystemKind, 1, false>(cpu, &memVal8, ea, cpu->privileged, &fsr);
            if (!ok) {
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                return;
            }
            op1 = memVal8;
            memVal8 = cpuPrvGetRegNotPC(cpu, instr & 0x0F);
            ok = cpuPrvMemOp<memorySystemKind, 1, true>(cpu, &memVal8, ea, cpu->privileged, &fsr);
            if (!ok) {
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, true, false, fsr);
                return;
            }
            cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, op1);
            break;

        default:
            return execFn_invalid<memorySystemKind, wasT>(cpu, instr);
    }
}

template <int memorySystemKind, bool wasT, int tag, bool flags>
static void execFn_mult(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t op1, op2, res;
    uint64_t res64;

    if (cpuPrvConditionFails(cpu, instr)) return;

    switch (tag) {  // multiplies

        case 0:  // MUL
        case 1:

            res = 0;
#ifdef STRICT_CPU
            if (instr & 0x0000F000UL) goto invalid_instr;
#endif
            goto mul32;

        case 2:  // MLA
        case 3:

            res = cpuPrvGetRegNotPC(cpu, (instr >> 12) & 0x0F);
        mul32:
            res +=
                cpuPrvGetRegNotPC(cpu, (instr >> 8) & 0x0F) * cpuPrvGetRegNotPC(cpu, instr & 0x0F);
            cpuPrvSetRegNotPC(cpu, (instr >> 16) & 0x0F, res);
            if (flags) {  // S

                cpu->flags &= ~(ARM_SR_Z | ARM_SR_N);
                if (!res) cpu->flags |= ARM_SR_Z;
                cpu->flags |= (res & 0x80000000UL);
            }
            return;

        case 8:  // UMULL
        case 9:
        case 12:  // SMULL
        case 13:

            res64 = 0;
            goto mul64;

        case 10:  // UMLAL
        case 11:
        case 14:  // SMLAL
        case 15:

            res64 = cpuPrv64FromHalves(cpuPrvGetRegNotPC(cpu, (instr >> 16) & 0x0F),
                                       cpuPrvGetRegNotPC(cpu, (instr >> 12) & 0x0F));

        mul64:
            op1 = cpuPrvGetRegNotPC(cpu, (instr >> 8) & 0x0F);
            op2 = cpuPrvGetRegNotPC(cpu, instr & 0x0F);

            if (instr & 0x00400000UL)
                res64 += (int64_t)(int32_t)op1 * (int64_t)(int32_t)op2;
            else
                res64 += (uint64_t)(uint32_t)op1 * (uint64_t)(uint32_t)op2;

            cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, res64);
            cpuPrvSetRegNotPC(cpu, (instr >> 16) & 0x0F, res64 >> 32);

            if (flags) {  // S

                cpu->flags &= ~(ARM_SR_Z | ARM_SR_N);
                if (!res64) cpu->flags |= ARM_SR_Z;
                cpu->flags |= (res64 & 0x8000000000000000ULL) >> 32;
            }
            break;

        default:
            return execFn_invalid<memorySystemKind, wasT>(cpu, instr);
    }
}

// The ARM710T's base-updated data abort model: an aborted load or store still writes its base back, before
// the abort switches mode and bank. The other cores leave the base as it was.
template <int memorySystemKind, bool addBefore, bool addAfter>
static FORCE_INLINE void cpuPrvArm710AbortBase(struct ArmCpu *cpu, uint_fast8_t reg, uint32_t ea,
                                               [[maybe_unused]] const uint32_t &increment) {
    if constexpr (armKindIsArm710(memorySystemKind) && addAfter) {
        if (cpu->model == ArmCpuModel::arm610 && !(*cpu->cp15ControlWord & 0x40)) return;
        cpuPrvSetRegNotPC(cpu, reg, addBefore ? ea : ea + increment);
    }
}

template <int memorySystemKind, bool wasT, int mode, bool pc, bool addBefore, bool addAfter,
          bool immediate, bool negate>
static void execFn_load_store_1(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t ea, increment;
    bool ok;
    uint_fast8_t fsr, reg;
    uint16_t memVal16;
    uint8_t memVal8;
    uint32_t doubleMem[2];

    if (cpuPrvConditionFails(cpu, instr)) return;
    if ((mode & ARM_MODE_3_TYPE) == ARM_MODE_3_D && armKindIsV4T(memorySystemKind))
        return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    reg = (instr >> 16) & 0x0F;

    if constexpr (addBefore || addAfter) {
        increment = immediate ? ((instr >> 4) & 0xF0) | (instr & 0x0F)
                              : cpuPrvGetRegNotPC(cpu, instr & 0x0F);

        if constexpr (negate) increment = -increment;
    }

    ea = cpuPrvGetReg<wasT, pc>(cpu, reg);
    if constexpr (addBefore) ea += increment;

    if (mode & ARM_MODE_3_LOAD) {
        switch (mode & ARM_MODE_3_TYPE) {
            case ARM_MODE_3_H:

                ok = cpuPrvMemOp<memorySystemKind, 2, false, true>(cpu, &memVal16, ea, cpu->privileged,
                                                             &fsr);
                if (!ok) {
                    cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, reg, ea, increment);
                    cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                    return;
                }
                cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, memVal16);
                break;

            case ARM_MODE_3_SH:

                ok = cpuPrvMemOp<memorySystemKind, 2, false, true>(cpu, &memVal16, ea, cpu->privileged,
                                                             &fsr);
                if (!ok) {
                    cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, reg, ea, increment);
                    cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                    return;
                }
                cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, (int32_t)(int16_t)memVal16);
                break;

            case ARM_MODE_3_SB:

                ok = cpuPrvMemOp<memorySystemKind, 1, false>(cpu, &memVal8, ea, cpu->privileged,
                                                             &fsr);
                if (!ok) {
                    cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, reg, ea, increment);
                    cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                    return;
                }
                cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, (int32_t)(int8_t)memVal8);
                break;

            case ARM_MODE_3_D:

                ok = cpuPrvMemOp<memorySystemKind, 8, false, true>(cpu, doubleMem, ea, cpu->privileged,
                                                             &fsr);
                if (!ok) {
                    cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, reg, ea, increment);
                    cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                    return;
                }

                cpuPrvSetRegNotPC(cpu, ((instr >> 12) & 0x0F) + 0, doubleMem[0]);
                cpuPrvSetRegNotPC(cpu, ((instr >> 12) & 0x0F) + 1, doubleMem[1]);
                break;
        }
    } else {
        switch (mode & ARM_MODE_3_TYPE) {
            case ARM_MODE_3_H:
                memVal16 = mode & ARM_MDOE_3_PCREL
                               ? cpuPrvGetReg<wasT, true>(cpu, (instr >> 12) & 0x0F)
                               : cpuPrvGetRegNotPC(cpu, (instr >> 12) & 0x0F);
                ok = cpuPrvMemOp<memorySystemKind, 2, true, true>(cpu, &memVal16, ea, cpu->privileged,
                                                            &fsr);
                if (!ok) {
                    cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, reg, ea, increment);
                    cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, true, false, fsr);
                    return;
                }
                break;

            case ARM_MODE_3_SH:
            case ARM_MODE_3_SB:
                return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

            case ARM_MODE_3_D:

                doubleMem[0] = cpuPrvGetRegNotPC(cpu, ((instr >> 12) & 0x0F) + 0);
                doubleMem[1] = cpuPrvGetRegNotPC(cpu, ((instr >> 12) & 0x0F) + 1);
                ok = cpuPrvMemOp<memorySystemKind, 8, true, true>(cpu, doubleMem, ea, cpu->privileged,
                                                            &fsr);
                if (!ok) {
                    cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, reg, ea, increment);
                    cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, true, false, fsr);
                    return;
                }
                break;
        }
    }

    if constexpr (addAfter) {
        if constexpr (addBefore)
            cpuPrvSetRegNotPC(cpu, reg, ea);
        else
            cpuPrvSetRegNotPC(cpu, reg, ea + increment);
    }
}

template <int memorySystemKind, bool wasT>
static void execFn_clz(struct ArmCpu *cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, cpuPrvClz(cpuPrvGetRegNotPC(cpu, instr & 0xF)));
}

template <int memorySystemKind, bool wasT, bool link>
static void execFn_bl_reg(struct ArmCpu *cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    if ((link && armKindIsV4T(memorySystemKind)) || cpuPrvArmOnly<memorySystemKind>(cpu)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    cpuPrvSetPC<memorySystemKind>(cpu, cpuPrvGetReg<wasT>(cpu, instr & 0x0F));

    if (link)
        cpuPrvSetRegNotPC(cpu, REG_NO_LR,
                          cpu->curInstrPC + (wasT ? 3 : 4));  // save return value for BLX
}

template <int memorySystemKind, bool wasT, bool spsr>
static void execFn_psr2reg(struct ArmCpu *cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;

    cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, spsr ? cpu->SPSR : cpuPrvMaterializeCPSR(cpu));
}

template <int memorySystemKind, bool wasT, bool spsr, bool pc>
static void execFn_reg2psr(struct ArmCpu *cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;

    cpuPrvSetPSR<spsr, memorySystemKind>(cpu, (instr >> 16) & 0x0F, cpuPrvGetReg<wasT, pc>(cpu, instr & 0x0F));
}

template <int memorySystemKind, bool wasT, int tag>
static void execFn_dspadd(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t op1, op2, res;

    if (cpuPrvConditionFails(cpu, instr)) return;
    if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    op1 = cpuPrvGetRegNotPC(cpu, instr & 0x0F);          // Rm
    op2 = cpuPrvGetRegNotPC(cpu, (instr >> 16) & 0x0F);  // Rn
    switch (tag) {                                       // what op?

        case 0:  // QADD

            res = op1 + op2;
            if (cpuPrvSignedAdditionOverflows(op1, op2, res)) {
                cpu->Q = 1;
                res = cpuPrvMedia_signedSaturate32(op1);
            }
            break;

        case 1:  // QSUB

            res = op1 - op2;
            if (cpuPrvSignedSubtractionOverflows(op1, op2, res)) {
                cpu->Q = 1;
                res = cpuPrvMedia_signedSaturate32(op1);
            }
            break;
        case 2:  // QDADD

            res = op2 + op2;
            if (cpuPrvSignedAdditionOverflows(op2, op2, res)) {
                cpu->Q = 1;
                res = cpuPrvMedia_signedSaturate32(op2);
            }
            op2 = res;

            res = op1 + op2;
            if (cpuPrvSignedAdditionOverflows(op1, op2, res)) {
                cpu->Q = 1;
                res = cpuPrvMedia_signedSaturate32(op1);
            }
            break;

        case 3:  // QDSUB

            res = op2 + op2;
            if (cpuPrvSignedAdditionOverflows(op2, op2, res)) {
                cpu->Q = 1;
                res = cpuPrvMedia_signedSaturate32(op2);
            }
            op2 = res;

            res = op1 - op2;
            if (cpuPrvSignedSubtractionOverflows(op1, op2, res)) {
                cpu->Q = 1;
                res = cpuPrvMedia_signedSaturate32(op1);
            }
            break;

        default:
            __builtin_unreachable();
    }

    cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, res);
}

template <int memorySystemKind, bool wasT>
static void execFn_softbreak(struct ArmCpu *cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;
    if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    cpuPrvException<memorySystemKind>(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_P_ABT, cpu->curInstrPC + 4,
                    ARM_SR_MODE_ABT | ARM_SR_I);
}

template <int memorySystemKind, bool wasT, int tag>
static void execFn_dspmul(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t op1, op2, res;
    uint64_t res64;

    if (cpuPrvConditionFails(cpu, instr)) return;
    if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, wasT>(cpu, instr);

    op1 = cpuPrvGetRegNotPC(cpu, instr & 0x0F);         // Rm
    op2 = cpuPrvGetRegNotPC(cpu, (instr >> 8) & 0x0F);  // Rs
    switch (tag) {                                      // what op?
        case 0:                                         // SMLAxy
            if (instr & 0x00000020UL)
                op1 >>= 16;
            else
                op1 = (uint16_t)op1;

            if (instr & 0x00000040UL)
                op2 >>= 16;
            else
                op2 = (uint16_t)op2;

            res = (int32_t)(int16_t)op1 * (int32_t)(int16_t)op2;
            op1 = res;
            op2 = cpuPrvGetRegNotPC(cpu, (instr >> 12) & 0x0F);  // Rn
            res = op1 + op2;
            if (cpuPrvSignedAdditionOverflows(op1, op2, res)) cpu->Q = 1;
            cpuPrvSetRegNotPC(cpu, (instr >> 16) & 0x0F, res);
            break;

        case 1:  // SMLAWy/SMULWy

            if (instr & 0x00000040UL)
                op2 >>= 16;
            else
                op2 = (uint16_t)op2;

            res = (((int64_t)(int32_t)op1 * (int64_t)(int16_t)op2) >> 16);

            if ((instr & 0x00000020UL) == 0) {
                op1 = res;
                op2 = cpuPrvGetRegNotPC(cpu, (instr >> 12) & 0x0F);  // Rn
                res = op1 + op2;
                if (cpuPrvSignedAdditionOverflows(op1, op2, res)) cpu->Q = 1;
            }

            cpuPrvSetRegNotPC(cpu, (instr >> 16) & 0x0F, res);
            break;

        case 2:  // SMLALxy

            if (instr & 0x00000020UL)
                op1 >>= 16;
            else
                op1 = (uint16_t)op1;

            if (instr & 0x00000040UL)
                op2 >>= 16;
            else
                op2 = (uint16_t)op2;

            res64 = cpuPrv64FromHalves(cpuPrvGetRegNotPC(cpu, (instr >> 16) & 0x0F),
                                       cpuPrvGetRegNotPC(cpu, (instr >> 12) & 0x0F));
            res64 += (int32_t)(int16_t)op1 * (int32_t)(int16_t)op2;

            cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, res64);
            cpuPrvSetRegNotPC(cpu, (instr >> 16) & 0x0F, res64 >> 32);
            break;

        case 3:  // SMULxy
            if (instr & 0x00000020UL)
                op1 >>= 16;
            else
                op1 = (uint16_t)op1;

            if (instr & 0x00000040UL)
                op2 >>= 16;
            else
                op2 = (uint16_t)op2;

            res = (int32_t)(int16_t)op1 * (int32_t)(int16_t)op2;
            cpuPrvSetRegNotPC(cpu, (instr >> 16) & 0x0F, res);
            break;
    }
}

template <int memorySystemKind, bool wasT, int op, bool setFlags, bool srcPc, bool destPc,
          int tier = 0>
static void execFn_dproc(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t op1, op2, res, sr;
    uint64_t res64;
    bool cOut;

    if (cpuPrvConditionFails(cpu, instr)) return;

    // ARM710T: with a register-specified shift, R15 as an operand reads PC+12 (the shift takes a cycle).
    uint32_t pcExtra = 0;
    if constexpr (memorySystemKind == ARM_KIND_ANY || armKindIsArm710(memorySystemKind))
        if ((instr & 0x02000010UL) == 0x10 && cpuPrvArm710<memorySystemKind>(cpu)) pcExtra = 4;
    op2 = cpuPrvArmAdrMode_1<wasT>(cpu, instr, &cOut, pcExtra);

    switch (op) {
        case 0:  // AND
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 & op2;
            break;

        case 1:  // EOR
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 ^ op2;
            break;

        case 2:  // SUB
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 - op2;
            if (setFlags) {
                cpu->flags &= ~ARM_SR_V;
                if (cpuPrvSignedSubtractionOverflows(op1, op2, res)) cpu->flags |= ARM_SR_V;
                cOut = !__builtin_sub_overflow_u32(op1, op2, &res);
            }
            break;

        case 3:  // RSB
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op2 - op1;
            if (setFlags) {
                cpu->flags &= ~ARM_SR_V;
                if (cpuPrvSignedSubtractionOverflows(op2, op1, res)) cpu->flags |= ARM_SR_V;
                cOut = !__builtin_sub_overflow_u32(op2, op1, &res);
            }
            break;

        case 4:  // ADD
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 + op2;
            if (setFlags) {
                cpu->flags &= ~ARM_SR_V;
                if (cpuPrvSignedAdditionOverflows(op1, op2, res)) cpu->flags |= ARM_SR_V;
                cOut = __builtin_add_overflow_u32(op1, op2, &res);
            }
            break;

        case 5:  // ADC
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = res64 = (uint64_t)op1 + op2 + ((cpu->flags & ARM_SR_C) >> 29);
            if (setFlags) {  // hard to get this right in C in 32 bits so go to 64...
                cOut = res64 >> 32;
                cpu->flags &= ~ARM_SR_V;
                if (cpuPrvSignedAdditionWithPossibleCarryOverflows(op1, op2, res))
                    cpu->flags |= ARM_SR_V;
            }
            break;

        case 6:  // SBC
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = res64 = (uint64_t)op1 - op2 - ((~cpu->flags & ARM_SR_C) >> 29);
            if (setFlags) {  // hard to get this right in C in 32 bits so go to 64...
                cOut = !(res64 >> 32);
                cpu->flags &= ~ARM_SR_V;
                if (cpuPrvSignedSubtractionWithPossibleCarryOverflows(op1, op2, res))
                    cpu->flags |= ARM_SR_V;
            }
            break;

        case 7:  // RSC
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = res64 = (uint64_t)op2 - op1 - ((~cpu->flags & ARM_SR_C) >> 29);
            if (setFlags) {  // hard to get this right in C in 32 bits so go to 64...
                cOut = !(res64 >> 32);
                cpu->flags &= ~ARM_SR_V;
                if (cpuPrvSignedSubtractionWithPossibleCarryOverflows(op2, op1, res))
                    cpu->flags |= ARM_SR_V;
            }
            break;

        case 8:  // TST
            cpu->flags &= ~(ARM_SR_Z | ARM_SR_N | ARM_SR_C);
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 & op2;
            goto dp_flag_set;

        case 9:               // TEQ
            if (!setFlags) {  // MSR CPSR, imm

                cpuPrvSetPSR<false, memorySystemKind>(cpu, (instr >> 16) & 0x0F,
                                    cpuPrvROR(instr & 0xFF, ((instr >> 8) & 0x0F) * 2));
                return;
            }
            cpu->flags &= ~(ARM_SR_Z | ARM_SR_N | ARM_SR_C);
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 ^ op2;
            goto dp_flag_set;

        case 10:  // CMP
            cpu->flags &= ~(ARM_SR_Z | ARM_SR_N | ARM_SR_C | ARM_SR_V);
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 - op2;
            if (cpuPrvSignedSubtractionOverflows(op1, op2, res)) cpu->flags |= ARM_SR_V;
            cOut = !__builtin_sub_overflow_u32(op1, op2, &res);
            goto dp_flag_set;

        case 11:              // CMN
            if (!setFlags) {  // MSR SPSR, imm

                cpuPrvSetPSR<true, memorySystemKind>(cpu, (instr >> 16) & 0x0F,
                                   cpuPrvROR(instr & 0xFF, ((instr >> 8) & 0x0F) * 2));
                return;
            }
            cpu->flags &= ~(ARM_SR_Z | ARM_SR_N | ARM_SR_C | ARM_SR_V);
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 + op2;
            cpu->flags &= ~ARM_SR_V;
            if (cpuPrvSignedAdditionOverflows(op1, op2, res)) cpu->flags |= ARM_SR_V;
            cOut = __builtin_add_overflow_u32(op1, op2, &res);
            goto dp_flag_set;

        case 12:  // ORR
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 | op2;
            break;

        case 13:  // MOV
            res = op2;
            break;

        case 14:  // BIC
            op1 = cpuPrvGetReg<wasT, srcPc>(cpu, (instr >> 16) & 0x0F) + (srcPc ? pcExtra : 0);
            res = op1 & ~op2;
            break;

        case 15:  // MVN
            res = ~op2;
            break;
    }

    if (!setFlags) {
        if constexpr (destPc && armKindIsArm926(memorySystemKind)) {
            // ARM926 ALU writes to PC stay in the current instruction set.
            icacheArm920BranchInline(cpu->ic);
            cpu->regs[REG_NO_PC] = res & (wasT ? ~1u : ~3u);
        } else if constexpr (destPc && armKindIsArm1136(memorySystemKind)) {
            if (!wasT && cpu->model == ArmCpuModel::cortexA8) cpuPrvSetPC<memorySystemKind>(cpu, res);
            else cpu->regs[REG_NO_PC] = res & (wasT ? ~1u : ~3u);
        } else
            cpuPrvSetReg<destPc, memorySystemKind>(cpu, (instr >> 12) & 0x0F, res);
    } else if (destPc) {
        if constexpr (armKindIsArm710(memorySystemKind) || armKindIsArm920(memorySystemKind)) {
            // Voyager's floating-point stubs use MOVS PC,LR in User mode, which has no SPSR.
            if ((cpu->model == ArmCpuModel::arm7100 || cpu->model == ArmCpuModel::sa110) &&
                cpu->M == ARM_SR_MODE_USR) {
                cpuPrvSetReg<destPc, memorySystemKind>(cpu, (instr >> 12) & 0x0f, res);
                return;
            }
        }

        if (armKindIsArm920(memorySystemKind) || armKindIsArm926(memorySystemKind)) icacheArm920BranchInline(cpu->ic);
        sr = cpu->SPSR;
        cpuPrvRestoreCpsr<memorySystemKind>(cpu, sr);
        // Exception return takes the instruction set from SPSR, not the target address.
        cpu->regs[REG_NO_PC] = (armKindIsArm926(memorySystemKind) || armKindIsArm1136(memorySystemKind))
                                  ? res & (cpu->T ? ~1u : ~3u) : res;
    } else {  // store and set flags

        cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, res);
        cpu->flags &= ~(ARM_SR_Z | ARM_SR_N | ARM_SR_C);

    dp_flag_set:
        if (cOut) cpu->flags |= ARM_SR_C;
        if (!res) cpu->flags |= ARM_SR_Z;
        cpu->flags |= (res & 0x80000000UL);
    }
}

template <int memorySystemKind, bool wasT, int mode, bool srcPc, bool destPc, bool addBefore,
          bool addAfter, bool immediate, bool negate>
static void execFn_memop_load_store_2(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t op1, ea, memVal32, increment;
    bool ok;
    uint_fast8_t fsr, sourceReg, destReg;
    uint8_t memVal8;
    bool privileged = cpu->privileged;

    if (cpuPrvConditionFails(cpu, instr)) return;

    sourceReg = (instr >> 16) & 0x0F;
    if constexpr (mode & ARM_MODE_2_T) privileged = false;

    if constexpr (addBefore || addAfter) {
        if (immediate) {
            increment = instr & 0xFFFUL;
        } else {
            increment = cpuPrvGetRegNotPC(cpu, instr & 0x0F);
            uint8_t shift = (instr >> 7) & 0x1F;

            switch ((instr >> 5) & 3) {
                case 0:  // LSL
                    increment <<= shift;
                    break;

                case 1:  // LSR
                    increment = shift ? (increment >> shift) : 0;
                    break;

                case 2:  // ASR
                    if (!shift) shift = 31;
                    increment = (((int32_t)increment) >> shift);
                    break;

                case 3:  // ROR/RRX
                    if (shift)
                        increment = cpuPrvROR(increment, shift);
                    else {  // RRX
                        increment = increment >> 1;
                        increment |= ((cpu->flags & ARM_SR_C) << 2);
                    }
            }
        }

        if (negate) increment = -increment;
    }

    ea = cpuPrvGetReg<wasT, srcPc>(cpu, sourceReg);
    if constexpr (addBefore) ea += increment;

    if (mode & ARM_MODE_2_LOAD) {
        if (mode & ARM_MODE_2_WORD) {
            ok = cpuPrvMemOp<memorySystemKind, 4, false, !destPc>(cpu, &memVal32, ea, privileged, &fsr);
            if (!ok) {
                cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, sourceReg, ea, increment);
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                return;
            }

            const bool oldAlignment = !armKindIsArm1136(memorySystemKind) || !(*cpu->cp15ControlWord & (1u << 22));
            if ((ea & 3) && oldAlignment) memVal32 = cpuPrvROR(memVal32, (ea & 3) * 8);
            destReg = (instr >> 12) & 0x0F;

            // from RePalm:
            //
            // #define CALL_OSCALL(tab,num)	"LDR R12,[R9, #-" #tab "] \nLDR PC,[R12, #"
            // #num "]"
            if constexpr (mode & ARM_MODE_2_SYSCALL) {
                if constexpr (destPc)
                // syscall && destPc -> sourceReg == 9 && destReg == 12
                {
                    cpuPrvSetReg<destPc, memorySystemKind>(cpu, destReg, destPc ? cpuPrvLoadedPc<memorySystemKind>(cpu, memVal32) : memVal32);
                    patchDispatchOnLoadPcFromR12(cpu->patchDispatch, addBefore ? increment : 0,
                                                 cpu->regs);
                } else {
                    // syscall && !destPc -> sourceReg == 12 && destReg == 15
                    cpuPrvSetReg<destPc, memorySystemKind>(cpu, destReg, destPc ? cpuPrvLoadedPc<memorySystemKind>(cpu, memVal32) : memVal32);
                    patchDispatchOnLoadR12FromR9(cpu->patchDispatch, addBefore ? increment : 0);
                }
            } else {
                cpuPrvSetReg<destPc, memorySystemKind>(cpu, destReg, destPc ? cpuPrvLoadedPc<memorySystemKind>(cpu, memVal32) : memVal32);
            }
        } else {
            ok = cpuPrvMemOp<memorySystemKind, 1, false>(cpu, &memVal8, ea, privileged, &fsr);
            if (!ok) {
                cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, sourceReg, ea, increment);
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, false, false, fsr);
                return;
            }
            cpuPrvSetRegNotPC(cpu, (instr >> 12) & 0x0F, memVal8);
        }
    } else {
        op1 = cpuPrvGetReg<wasT, destPc>(cpu, (instr >> 12) & 0x0F);
        if constexpr (!wasT && destPc && (mode & ARM_MODE_2_WORD))
            if (armKindIsV4T(memorySystemKind)) op1 = cpu->curInstrPC + 12;

        if (mode & ARM_MODE_2_WORD) {
            memVal32 = op1;
            ok = cpuPrvMemOp<memorySystemKind, 4, true, true>(cpu, &memVal32, ea, privileged, &fsr);
            if (!ok) {
                cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, sourceReg, ea, increment);
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, true, false, fsr);
                return;
            }
        } else {
            memVal8 = op1;
            ok = cpuPrvMemOp<memorySystemKind, 1, true>(cpu, &memVal8, ea, privileged, &fsr);
            if (!ok) {
                cpuPrvArm710AbortBase<memorySystemKind, addBefore, addAfter>(cpu, sourceReg, ea, increment);
                cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, true, false, fsr);
                return;
            }
        }
    }

    if constexpr (addAfter) {
        if constexpr (addBefore)
            cpuPrvSetRegNotPC(cpu, sourceReg, ea);
        else
            cpuPrvSetRegNotPC(cpu, sourceReg, ea + increment);
    }
}

struct Sa1100StoreTail {
    void* ram = nullptr;
    uint32_t pa = 0;
    Sa1100Bus bus = Sa1100Bus::write;
};

// A write miss does not allocate. The rest of a proved ordinary RAM span misses too, with the same bus charges.
static Sa1100StoreTail cpuPrvSa1100StoreTail(ArmCpu* cpu, uint32_t address) {
    auto* cache = cpu->arm920DataCache;
    if (cache->guard.active || cache->check || (address & 31) == 28) return {};
    auto* mmu = cpu->memorySystem.mmu;
    const uint32_t mva = cpuPrvMva(cpu, address);
    if (!mmuTlbLive(mmu, mva)) return {};
    const auto t = mmuTranslateCached<true>(mmu, mva, cpu->privileged);
    const uint32_t basePa = MMU_TRANSLATE_RESULT_PA(t) & ~31u;
    if (!MMU_TRANSLATE_RESULT_OK(t) || !cpuPrvSa1100DirectRamLine(cpu, basePa) ||
        cpuPrvArm920CodePage(cpu, basePa)) return {};
    const uint32_t* tags = cache->tags[(mva >> 5) & 7];
    const uint32_t base = mva & ~31u;
    if (arm920FindTag<32>(tags, base) != 64 || tags[32] == base || tags[33] == base) return {};
    const bool buffered = (*cpu->cp15ControlWord & 8) && MMU_TRANSLATE_RESULT_BUFFERABLE(t);
    const auto bus = buffered ? Sa1100Bus::bufferedWrite : Sa1100Bus::write;
    const auto& first = cpu->mem->regions[REGION_RAM];
    if (basePa >= first.pa && uint64_t(basePa) + 32 <= first.ub) return {first.uD, basePa, bus};
    for (unsigned i = REGION_BASE; i < NUM_MEM_REGIONS; ++i) {
        const auto& bank = cpu->mem->regions[i];
        if (bank.aF == static_cast<ArmMemAccessF>(ramAccessF) && basePa >= bank.pa &&
            uint64_t(basePa) + 32 <= bank.ub)
            return {bank.uD, basePa, bus};
    }
    return {};
}

// After the normal access, the rest of this cache line has the same translation and permissions.
template <bool load>
static Arm920DataCache::Line* cpuPrvSa1100MultipleLine(ArmCpu* cpu, uint32_t address) {
    auto* cache = cpu->arm920DataCache;
    if (cpu->sa1100ReadBufferActive || cache->guard.active || !cache->usesLines() || (address & 31) == 28)
        return nullptr;
    const uint32_t mva = cpuPrvMva(cpu, address);
    if (!mmuTlbLive(cpu->memorySystem.mmu, mva)) return nullptr;
    const unsigned segment = (mva >> 5) & 7;
    auto& line = cache->lines[segment][cache->recent[segment][0] & 63];
    if (!line.valid || line.va != (mva & ~31u)) return nullptr;
    if constexpr (!load) {
        if (!cpuPrvSa1100WritableLine(cpu, cache, line.pa)) return nullptr;
        // Code and page-table watches use the live translation, not the retained cache tag.
        const auto translation = mmuTranslateCached<true, true>(cpu->memorySystem.mmu, mva, cpu->privileged);
        const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation);
        if (!MMU_TRANSLATE_RESULT_OK(translation) || pa != line.pa + (address & 31) ||
            cpuPrvArm920CodePage(cpu, pa))
            return nullptr;
    }
    return &line;
}

template <bool load>
static __attribute__((noinline)) void cpuPrvSa1100Multiple(ArmCpu* cpu, unsigned list, uint32_t address,
                                                          unsigned base, uint32_t originalBase, uint32_t writeback,
                                                          bool updateBase) {
    const unsigned all = list;
    Arm920DataCache::Line* line = nullptr;
    Sa1100StoreTail tail;
    for (; list; address += 4) {
        const unsigned reg = unsigned(__builtin_ctz(list));
        list &= list - 1;
        const unsigned offset = address & 31;
        if (!offset) {
            line = nullptr;
            tail = {};
        }
        uint32_t value;
        if constexpr (!load)
            value = reg == REG_NO_PC ? cpu->curInstrPC + 12 : cpu->regs[reg];
        if (line) {
            const unsigned consecutive = __builtin_ctz(~((list >> reg) | 1u));
            const unsigned count = std::min({consecutive, (32 - offset) / 4, REG_NO_PC - reg});
            if (count > 1) {
                // These registers and words are contiguous in the already checked cache line.
                if constexpr (load) {
                    std::memcpy(cpu->regs + reg, line->words + offset / 4, 4 * count);
                } else {
                    std::memcpy(line->words + offset / 4, cpu->regs + reg, 4 * count);
                    line->dirty |= uint8_t((1u << (offset / 16)) | (1u << ((offset + 4 * count - 1) / 16)));
                }
                list &= ~(((1u << count) - 1) << reg);
                address += 4 * (count - 1);
                continue;
            }
            if constexpr (load) value = line->words[offset / 4];
            else {
                line->words[offset / 4] = value;
                line->dirty |= uint8_t(1u << (offset / 16));
            }
        } else if (!load && tail.ram) {
            cpuSa1100BusCharge(cpu, tail.bus);
            ramAccessInline<4, true>(tail.ram, tail.pa + offset, &value);
        } else {
            uint_fast8_t fsr;
            if (!cpuPrvMemOp<ARM_MEMORY_SYSTEM_ARM920T, 4, !load>(cpu, &value, address, cpu->privileged, &fsr)) {
                if (all & (1u << base)) cpuPrvSetRegK<ARM_MEMORY_SYSTEM_ARM920T>(cpu, base, originalBase);
                cpuPrvHandleMemErr<ARM_MEMORY_SYSTEM_ARM920T>(cpu, address, !load, false, fsr);
                return;
            }
            if (list) {
                line = cpuPrvSa1100MultipleLine<load>(cpu, address);
                if constexpr (!load)
                    if (!line) tail = cpuPrvSa1100StoreTail(cpu, address);
            }
        }
        if constexpr (load) cpuPrvSetRegK<ARM_MEMORY_SYSTEM_ARM920T>(cpu, reg, value);
    }
    if (updateBase) cpuPrvSetRegNotPC(cpu, base, writeback);
}

// Consecutive aligned transfers within the newest ARM926 data-cache line need one permission check.
template <bool load>
static bool cpuPrvArm926MultipleHit(ArmCpu* cpu, unsigned list, unsigned count, uint32_t address) {
    const unsigned offset = address & 31;
    const unsigned bytes = count * 4;
    auto* cache = cpu->arm920DataCache;
    if (count < 2 || (address & 3) || offset + bytes > 32 || cpu->nativeCallDepth || cpu->leanPage ||
        cpu->costMemory || cache->guard.active || !cache->usesLines() || !(*cpu->cp15ControlWord & 4))
        return false;

    const uint32_t mva = cpuPrvMva(cpu, address);
    const unsigned set = armCacheSet<true>(mva);
    auto& line = cache->lines[set & 7][armCacheWayBase<true>(set) + (cache->recent[set][0] & 3)];
    if (!line.valid || line.va != (mva & ~31u)) return false;
    auto* mmu = cpu->memorySystem.mmu;
    if (!mmuTlbLive(mmu, mva)) return false;
    const auto translation = mmuTranslateCached<!load, true>(mmu, mva, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(translation) || !MMU_TRANSLATE_RESULT_CACHEABLE(translation) ||
        line.bufferable != bool(MMU_TRANSLATE_RESULT_BUFFERABLE(translation)))
        return false;
    if constexpr (!load) {
        const auto& ram = cpu->mem->regions[REGION_RAM];
        const uint32_t pa = line.pa + offset;
        if (!line.bufferable || !cache->ramSupported || !ram.ub || pa < ram.pa || uint64_t(pa) + bytes > ram.ub)
            return false;
    }

    auto* words = line.words + offset / 4;
    const unsigned first = __builtin_ctz(list);
    const unsigned packed = list >> first;
    if (!(packed & (packed + 1))) {
        if constexpr (load) std::memcpy(cpu->regs + first, words, bytes);
        else std::memcpy(words, cpu->regs + first, bytes);
    } else {
        do {
            const unsigned r = __builtin_ctz(list);
            if constexpr (load) cpu->regs[r] = *words++;
            else *words++ = cpu->regs[r];
            list &= list - 1;
        } while (list);
    }
    if constexpr (!load)
        line.dirty |= uint8_t((1u << (offset / 16)) | (1u << ((offset + bytes - 1) / 16)));
    return true;
}

// A resident VIVT line keeps its original physical address after a TLB change.
static FORCE_INLINE Arm920DataCache::Line* cpuPrvArm926FindLine(Arm920DataCache* cache, uint32_t mva,
                                                              uint8_t*& recent, unsigned& way) {
    const unsigned set = armCacheSet<true>(mva), base = armCacheWayBase<true>(set);
    const auto* tags = cache->tags[set & 7] + base;
    const uint32_t lineVa = mva & ~31u;
    recent = &cache->recent[set][0];
    way = *recent & 3;
    if (tags[way] != lineVa) way = arm926FindTag(tags, lineVa);
    return way == 4 ? nullptr : &cache->lines[set & 7][base + way];
}

template <bool load>
static __attribute__((noinline)) bool cpuPrvArm926MultiplePage(ArmCpu* cpu, unsigned list, unsigned count,
                                                             uint32_t address) {
    const unsigned bytes = count * 4;
    auto* cache = cpu->arm920DataCache;
    if (!cache->arm926ResidentRead || count < 2 || (address & 3) || (address & 4095) > 4096 - bytes ||
        cpu->nativeCallDepth || cpu->leanPage || cpu->costMemory || cpu->ic->costOn || cache->guard.active ||
        !cache->usesLines() || !(*cpu->cp15ControlWord & 4))
        return false;
#ifdef FROND_DYNARMIC
    if (cpu->jit && (!cache->arm926BoardFast || !cpu->jitLoopOnly || cpu->jitArm926Blocks)) return false;
#endif
    const auto* mmu = cpu->memorySystem.mmu;
    const uint32_t mva = cpuPrvMva(cpu, address);
    const auto& entry = mmu->tlb[mva >> 12];
    if (mmu->transTablPA == MMU_DISABLED_TTP || entry.gen != mmu->gen || !entry.c ||
        !mmuArm926Allows(mmu, entry, cpu->privileged, !load))
        return false;

    const auto& ram = cpu->mem->regions[REGION_RAM];
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(mmuTlbResult(entry, mva));
    if constexpr (!load) {
        if (!entry.b || !cache->ramSupported || !ram.ub || pa < ram.pa || uint64_t(pa) + bytes > ram.ub)
            return false;
    }
    struct Run {
        Arm920DataCache::Line* line;
        uint8_t* recent;
        unsigned way, offset, words;
    } runs[3];
    unsigned runCount = 0;
    for (unsigned offset = 0; offset < bytes;) {
        const uint32_t at = mva + offset;
        auto& run = runs[runCount++];
        run.line = cpuPrvArm926FindLine(cache, at, run.recent, run.way);
        run.offset = at & 31;
        run.words = std::min(32 - run.offset, bytes - offset) / 4;
        if (run.line && run.line->bufferable != bool(entry.b)) return false;
        if constexpr (load) {
            if (!run.line) return false;
        } else if (run.line) {
            const uint32_t retained = run.line->pa + run.offset;
            if (retained < ram.pa || uint64_t(retained) + run.words * 4 > ram.ub) return false;
        }
        offset += run.words * 4;
    }
    // Every word is proved before changing any architected state.
    uint32_t physical = pa;
    for (unsigned i = 0; i < runCount; ++i) {
        auto& run = runs[i];
        if (run.line) *run.recent = uint8_t(run.way);
        const unsigned offset = run.offset / 4;
        for (unsigned word = 0; word < run.words; ++word, physical += 4) {
            const unsigned reg = unsigned(__builtin_ctz(list));
            list &= list - 1;
            if constexpr (load) {
                const uint32_t value = run.line->words[offset + word];
                if (reg == REG_NO_PC) {
                    constexpr int kind = ARM_MEMORY_SYSTEM_ARM926EJS;
                    cpuPrvSetRegK<kind>(cpu, reg, cpuPrvLoadedPc<kind>(cpu, value));
                } else {
                    cpu->regs[reg] = value;
                }
            } else {
                uint32_t value = cpuPrvGetReg<false>(cpu, reg);
                if (run.line) run.line->words[offset + word] = value;
                else ramAccessInline<4, true>(ram.uD, physical, &value);
            }
        }
        if constexpr (!load) {
            if (run.line)
                run.line->dirty |= uint8_t((1u << (offset / 4)) | (1u << ((offset + run.words - 1) / 4)));
        }
    }
    return true;
}

template <bool load>
static bool cpuPrvArm1136Multiple(ArmCpu* cpu, unsigned list, unsigned count, uint32_t address) {
    if (count < 2 || (address & 3) || (cpu->armv6Status & ARM_SR_E)) return false;
    const unsigned bytes = count * 4;
    if ((address & 4095) > 4096 - bytes) return false;
    auto* mmu = cpu->memorySystem.mmu;
    if (mmu->transTablPA == MMU_DISABLED_TTP) return false;
    const auto mva = cpuPrvMva(cpu, address);
    auto& state = mmu->arm1136;
    auto& recent = state.recent[0];
    uint8_t slot;
    const auto* entry = cpuPrvArm1136DataEntry(state, mva, slot);
    if (!entry || entry->offsetMask < 4095 || entry->subpageShift) return false;
    const auto translation = arm1136Result(mmu, *entry, mva, cpu->privileged, !load, false, true);
    if (!MMU_TRANSLATE_RESULT_OK(translation)) return false;
    const auto begin = MMU_TRANSLATE_RESULT_PA(translation);
    const auto& ram = cpu->mem->regions[REGION_RAM];
    if (begin < ram.pa || uint64_t(begin) + bytes > ram.ub) return false;
    if (recent != slot) recent = slot;
    uint32_t pa = begin;
    do {
        const auto r = __builtin_ctz(list);
        if constexpr (load) {
            uint32_t value;
            ramAccessInline<4, false>(ram.uD, pa, &value);
            if (r == REG_NO_PC) {
                constexpr int arm1136 = ARM_MEMORY_SYSTEM_ARM1136JFS;
                cpuPrvSetRegK<arm1136>(cpu, r, cpuPrvLoadedPc<arm1136>(cpu, value));
            } else {
                cpu->regs[r] = value;
            }
        } else {
            uint32_t value = cpuPrvGetReg<false>(cpu, r);
            ramAccessInline<4, true>(ram.uD, pa, &value);
        }
        pa += 4;
        list &= list - 1;
    } while (list);
    if constexpr (!load) {
        const auto exclusive = cpu->armv6ExclusiveAddress;
        if (cpu->armv6ExclusiveSize && uint64_t(begin) + bytes > exclusive &&
            begin < uint64_t(exclusive) + cpu->armv6ExclusiveSize)
            cpu->armv6ExclusiveSize = 0;
    }
    return true;
}

// The number of registers in a list, without the library call __builtin_popcount makes here.
static FORCE_INLINE unsigned cpuPrvCount16(unsigned list) {
    list -= (list >> 1) & 0x5555;
    list = (list & 0x3333) + ((list >> 2) & 0x3333);
    list = (list + (list >> 4)) & 0x0f0f;
    return (list + (list >> 8)) & 31;
}

// A block inside one page needs one host TLB lookup on the ARM925T, which has no data cache model or access cost.
template <bool load, bool wasT>
static FORCE_INLINE bool cpuPrvArm925Multiple(ArmCpu* cpu, unsigned list, unsigned count, uint32_t address) {
    constexpr int kind = ARM_MEMORY_SYSTEM_ARM925T;
    if (!list || (address & 3) || (address & 4095) > 4096 - count * 4 || cpu->nativeCallDepth || cpu->costMemory)
        return false;
    auto& hostTlb = cpu->mem->hostTlb;
    const auto& entry = (load ? hostTlb.read : hostTlb.write)[(address >> 12) & (HOST_TLB_SIZE - 1)];
    if (entry.key != hostTlbKey(hostTlb.gen, address, cpu->privileged)) return false;
    const uintptr_t addend = entry.addend;
    if constexpr (!load) {
        // Plain RAM, with no decoded code and no screen, takes the block after one check.
        ArmRam* ram = hostTlb.ram;
        const uint32_t offset = address + uint32_t(addend) - ram->adr, bytes = count * 4;
        if (!ram->codeLines && (offset >= ram->framebufferEnd || offset + bytes <= ram->framebufferStart)) {
            MEMORY_BUFFER_MARK_DIRTY(ram->buf, offset);
            MEMORY_BUFFER_MARK_DIRTY(ram->buf, offset + bytes - 4);
            auto* words = reinterpret_cast<uint32_t*>((uint8_t*)ram->buf.buffer + offset);
            do {
                const unsigned r = unsigned(__builtin_ctz(list));
                *words++ = htole32(r == REG_NO_PC && !wasT ? cpu->curInstrPC + 12 : cpuPrvGetReg<wasT>(cpu, r));
                list &= list - 1;
            } while (list);
            return true;
        }
    }
    do {
        const unsigned r = unsigned(__builtin_ctz(list));
        uint32_t value;
        if constexpr (load) {
            cpuPrvHostRead<4>((const uint8_t*)(addend + address), &value);
            if (r == REG_NO_PC) cpuPrvSetRegK<kind>(cpu, r, cpuPrvLoadedPc<kind>(cpu, value));
            else cpu->regs[r] = value;
        } else {
            value = r == REG_NO_PC && !wasT ? cpu->curInstrPC + 12 : cpuPrvGetReg<wasT>(cpu, r);
            ramAccessInline<4, true>(hostTlb.ram, address + uint32_t(addend), &value);
        }
        address += 4;
        list &= list - 1;
    } while (list);
    return true;
}

template <int memorySystemKind, bool wasT, int mode, bool isLoad, bool sBit>
static void execFn_memop_load_store_multi(struct ArmCpu *cpu, uint32_t instr) {
    if (cpuPrvConditionFails(cpu, instr)) return;

    bool userModeRegs = false, copySPSR = false, ok;
    uint32_t loadedPc = 0xfffffffful;
    uint_fast8_t fsr;
    uint_fast16_t regsList = instr & 0xffff;
    uint_fast8_t reg = (instr >> 16) & 0x0f;
    uint32_t memVal32, sr, ea;
    uint32_t origBaseRegVal = ea = cpuPrvGetRegNotPC(cpu, reg);
    // Every mode goes from the lowest register at the lowest address up, as the ARM920T and XScale do,
    // so DA and DB start at the bottom of the block; it matters for which words a transfer across a page
    // edge takes before the abort.
    constexpr bool up = mode & ARM_MODE_4_INC;
    constexpr bool before = ((mode & ARM_MODE_4_BFR) != 0) == up;
    const unsigned transferCount = memorySystemKind == ARM_MEMORY_SYSTEM_ARM925T ? cpuPrvCount16(regsList)
                                                                                 : __builtin_popcount(regsList);
    const uint32_t bottom = origBaseRegVal - 4 * transferCount;
    if (!up) ea = bottom;

    if constexpr (memorySystemKind == ARM_MEMORY_SYSTEM_ARM925T && !sBit) {
        if (reg != REG_NO_PC && (!(mode & ARM_MODE_4_WBK) || !(regsList & (1u << reg))) &&
            cpuPrvArm925Multiple<isLoad, wasT>(cpu, regsList, transferCount, ea + (before ? 4 : 0))) {
            if (mode & ARM_MODE_4_WBK)
                cpuPrvSetRegNotPC(cpu, reg, up ? origBaseRegVal + 4 * transferCount : bottom);
            return;
        }
    }

    if constexpr (armKindIsArm1136(memorySystemKind) && !wasT && !sBit) {
        if (cpu->arm1136ExactRam && reg != REG_NO_PC &&
            (!(mode & ARM_MODE_4_WBK) || !(regsList & (1u << reg))) &&
            cpuPrvArm1136Multiple<isLoad>(cpu, regsList, transferCount, ea + (before ? 4 : 0))) {
            if (mode & ARM_MODE_4_WBK)
                cpuPrvSetRegNotPC(cpu, reg, up ? origBaseRegVal + 4 * transferCount : bottom);
            return;
        }
    }

    if constexpr (armKindIsArm926(memorySystemKind) && !wasT && !sBit) {
        const uint32_t address = ea + (before ? 4 : 0);
        if (reg != REG_NO_PC && (!(mode & ARM_MODE_4_WBK) || !(regsList & (1u << reg))) &&
            ((!(regsList & (1u << REG_NO_PC)) && cpuPrvArm926MultipleHit<isLoad>(cpu, regsList, transferCount, address)) ||
             cpuPrvArm926MultiplePage<isLoad>(cpu, regsList, transferCount, address))) {
            if (mode & ARM_MODE_4_WBK)
                cpuPrvSetRegNotPC(cpu, reg, up ? origBaseRegVal + 4 * transferCount : bottom);
            return;
        }
    }

    if constexpr (armKindIsArm920(memorySystemKind) && !wasT && !sBit) {
        if (cpu->model == ArmCpuModel::sa1100 && (cpuPrvJitBlocks(cpu) || cpu->sa1100ExactBlocks) && !cpu->saLate &&
            !cpu->nativeCallDepth && !(ea & 3) && (regsList & (regsList - 1))) {
            const uint32_t finalBase = up ? origBaseRegVal + 4 * uint32_t(__builtin_popcount(regsList)) : bottom;
            cpuPrvSa1100Multiple<isLoad>(cpu, regsList, ea + (before ? 4 : 0), reg, origBaseRegVal, finalBase,
                                        mode & ARM_MODE_4_WBK);
            return;
        }
    }

    if (sBit &&
        !((cpu->M == ARM_SR_MODE_USR) || (cpu->M == ARM_SR_MODE_SYS))) {  // sort out what "S" means
        if (isLoad && (regsList & (1 << REG_NO_PC)))
            copySPSR = true;
        else
            userModeRegs = true;
    }

#define LOAD_STORE_MULTI_ITER(idx)                                                                 \
    do {                                                                                           \
        constexpr uint8_t regNo = idx;                                                             \
        if (!(regsList & (1 << regNo))) continue;                                                  \
                                                                                                   \
        if (!isLoad) {                                                                             \
            memVal32 = cpuPrvGetReg<wasT>(cpu, regNo);                                             \
            if (!wasT && regNo == REG_NO_PC && armKindIsV4T(memorySystemKind))                    \
                memVal32 = cpu->curInstrPC + 12;                                                   \
            if (unlikely(userModeRegs)) {                                                          \
                if (regNo >= 8 && regNo <= 12 && (cpu->M == ARM_SR_MODE_FIQ))                      \
                    memVal32 = cpu->extra_regs[regNo - 8];                                         \
                else if (regNo == REG_NO_SP)                                                       \
                    memVal32 = cpu->bank_usr.R13;                                                  \
                else if (regNo == REG_NO_LR)                                                       \
                    memVal32 = cpu->bank_usr.R14;                                                  \
            }                                                                                      \
        }                                                                                          \
                                                                                                   \
        if (before) ea += 4;                                                                       \
        ok = cpuPrvMemOp<memorySystemKind, 4, !isLoad>(cpu, &memVal32, ea, cpu->privileged, &fsr); \
        if (!ok) {                                                                                 \
            /* Put a loaded base back before the abort switches mode and bank. */                 \
            if (regsList & (1 << reg)) cpuPrvSetRegK<memorySystemKind>(cpu, reg, origBaseRegVal);                     \
            /* The ARM710T writes the base back all the same (base-updated abort model). */       \
            if (armKindIsArm710(memorySystemKind) && (mode & ARM_MODE_4_WBK))                      \
                cpuPrvSetRegNotPC(cpu, reg, up ? origBaseRegVal + 4 * uint32_t(__builtin_popcount(regsList)) : bottom); \
            cpuPrvHandleMemErr<memorySystemKind>(cpu, ea, !isLoad, false, fsr);                                      \
                                                                                                   \
            return;                                                                                \
        }                                                                                          \
        if (!before) ea += 4;                                                                      \
                                                                                                   \
        if (isLoad) {                                                                              \
            if (unlikely(userModeRegs)) {                                                          \
                if (regNo >= 8 && regNo <= 12 && (cpu->M == ARM_SR_MODE_FIQ)) {                    \
                    cpu->extra_regs[regNo - 8] = memVal32;                                         \
                    continue;                                                                      \
                } else if (regNo == REG_NO_SP) {                                                   \
                    cpu->bank_usr.R13 = memVal32;                                                  \
                    continue;                                                                      \
                } else if (regNo == REG_NO_LR) {                                                   \
                    cpu->bank_usr.R14 = memVal32;                                                  \
                    continue;                                                                      \
                }                                                                                  \
            }                                                                                      \
                                                                                                   \
            if (unlikely(regNo == REG_NO_PC && copySPSR))                                          \
                loadedPc = memVal32;                                                               \
            else                                                                                   \
                cpuPrvSetRegK<memorySystemKind>(cpu, regNo, regNo == REG_NO_PC ? cpuPrvLoadedPc<memorySystemKind>(cpu, memVal32) : memVal32);                                                \
        }                                                                                          \
    } while (0)

    LOAD_STORE_MULTI_ITER(0);
    LOAD_STORE_MULTI_ITER(1);
    LOAD_STORE_MULTI_ITER(2);
    LOAD_STORE_MULTI_ITER(3);
    LOAD_STORE_MULTI_ITER(4);
    LOAD_STORE_MULTI_ITER(5);
    LOAD_STORE_MULTI_ITER(6);
    LOAD_STORE_MULTI_ITER(7);
    LOAD_STORE_MULTI_ITER(8);
    LOAD_STORE_MULTI_ITER(9);
    LOAD_STORE_MULTI_ITER(10);
    LOAD_STORE_MULTI_ITER(11);
    LOAD_STORE_MULTI_ITER(12);
    LOAD_STORE_MULTI_ITER(13);
    LOAD_STORE_MULTI_ITER(14);
    LOAD_STORE_MULTI_ITER(15);

#undef LOAD_STORE_MULTI_ITER

    if (mode & ARM_MODE_4_WBK) cpuPrvSetRegNotPC(cpu, reg, up ? ea : bottom);
    if (copySPSR) {
        if (armKindIsArm920(memorySystemKind) || armKindIsArm926(memorySystemKind)) icacheArm920BranchInline(cpu->ic);
        sr = cpu->SPSR;
        cpuPrvRestoreCpsr<memorySystemKind>(cpu, sr);
        cpu->regs[REG_NO_PC] = loadedPc;  // direct write - yes
        if (cpu->T)
            cpu->regs[REG_NO_PC] &= ~1;
        else
            cpu->regs[REG_NO_PC] &= ~3;
    }
}

template <int memorySystemKind, bool wasT, bool link>
static void execFn_bl(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t ea;

    if (cpuPrvConditionFails(cpu, instr)) return;

    ea = instr << 8;
    ea = ((int32_t)ea) >> 7;
    ea += 4;
    if (!wasT) ea <<= 1;
    ea += cpu->curInstrPC;

    if (instr & 0x01000000UL) {
        uint32_t returnAddress = cpu->curInstrPC + (wasT ? 2 : 4);
        if constexpr (!wasT && armKindIsArm710(memorySystemKind)) {
            if (unlikely(cpuPrvArm610LegacyMode(cpu))) returnAddress = cpuPrvArm610PcStatus(cpu, returnAddress);
        }
        cpu->regs[REG_NO_LR] = returnAddress;
    }
    if (cpu->T) ea |= 1UL;  // keep T flag as needed

    cpuPrvSetPC<memorySystemKind>(cpu, ea);
}

template <int memorySystemKind, bool wasT>
static void execFn_swi(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t fsr;

    if (cpuPrvConditionFails(cpu, instr)) return;

    // The ARM920T and ARM710T always enter the guest SWI vector, for every immediate and operation.
    if (!armKindIsV4T(memorySystemKind) &&
        ((wasT && (instr & 0x00fffffful) == 0xab) ||
         (!wasT && (instr & 0x00fffffful) == 0x123456ul))) {
        if (cpu->regs[0] == 4) {
            // The CE helper prints an empty string when sharing is off.
            if constexpr (!wasT && memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
                auto* call = frondDevice::CeClipboardCall::current;
                if (call && call->cpu == cpu && cpu->regs[2] == 0x46524342) {
                    uint8_t first;
                    if (cpuNativeBuffer(cpu, cpu->regs[1], &first, 1, false, false) && !first) {
                        cpu->regs[2] = call->transfer(call->context, cpu->regs[3], cpu->regs[4], cpu->regs[5]);
                        return;
                    }
                }
            }
            uint32_t addr = cpu->regs[1];
            uint8_t ch;

            while (cpuPrvMemOp<memorySystemKind, 1, false>(cpu, &ch, addr++, true, &fsr) && ch)
                fprintf(stderr, "%c", ch);

            return;
        } else if (cpu->regs[0] == 3) {
            uint8_t ch;

            if (cpuPrvMemOp<memorySystemKind, 1, false>(cpu, &ch, cpu->regs[1], true, &fsr) && ch)
                fprintf(stderr, "%c", ch);

            return;
        } else if (cpu->regs[0] == 0x132 && gdbStubEnabled(cpu->debugStub)) {
            fprintf(stderr, "debug break requested\n");
            gdbStubDebugBreakRequested(cpu->debugStub);

            return;
        }
    }

    cpuPrvException<memorySystemKind>(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_SWI, cpu->curInstrPC + (wasT ? 2 : 4),
                    ARM_SR_MODE_SVC | ARM_SR_I);
}

template <int memorySystemKind>
static void execFn_peephole_ADC_udivmod(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t before[16];
    std::memcpy(before, cpu->regs, sizeof(before));
    const uint32_t num = cpuPrvGetRegNotPC(cpu, 1);
    const uint32_t den = cpuPrvGetRegNotPC(cpu, 0);

    if (den == 0) {
        // mov r2, #0
        execFn_dproc<memorySystemKind, false, 13, false, false, false, 1>(
            cpu, FIRST_INSTRUCTION_ADS_UDIVMOD);
        return;
    }

    cpuPrvSetRegNotPC(cpu, 0, num / den);
    cpuPrvSetRegNotPC(cpu, 1, num % den);

    cpuPrvSetPC<memorySystemKind>(cpu, cpuPrvGetRegNotPC(cpu, REG_NO_LR));
    cpuPrvPeepholeCharge<memorySystemKind>(cpu, instr, before);
}

template <int memorySystemKind>
static void execFn_peephole_ADC_sdivmod(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t before[16];
    std::memcpy(before, cpu->regs, sizeof(before));
    const int32_t num = cpuPrvGetRegNotPC(cpu, 1);
    const int32_t den = cpuPrvGetRegNotPC(cpu, 0);

    if (den == 0) {
        // ands r2, r0, #128, #8
        execFn_dproc<memorySystemKind, false, 0, true, false, false, 1>(
            cpu, FIRST_INSTRUCTION_ADS_SDIVMOD);
        return;
    }

    cpuPrvSetRegNotPC(cpu, 0, num / den);
    cpuPrvSetRegNotPC(cpu, 1, num % den);

    cpuPrvSetPC<memorySystemKind>(cpu, cpuPrvGetRegNotPC(cpu, REG_NO_LR));
    cpuPrvPeepholeCharge<memorySystemKind>(cpu, instr, before);
}

template <bool thumb>
static ExecFn cpuPrvArmv6Decode(uint32_t instr);

template <int memorySystemKind, bool wasT>
static ExecFn ATTR_EMCC_NOINLINE cpuPrvDecoderArm(uint32_t instr) {
    if constexpr (armKindIsArm1136(memorySystemKind) && !wasT)
        if (auto exec = cpuPrvArmv6Decode<false>(instr)) return exec;
    if ((instr >> 28) == 0x0f) {
        // ARMv4 NV: never runs on the ARM710T, so BLX immediate and PLD do nothing there.
        if constexpr (armKindIsArm710(memorySystemKind) && !wasT)
            return PREFIX_EXEC_FN(execFn_noop<memorySystemKind, wasT>);
        if constexpr (memorySystemKind == ARM_MEMORY_SYSTEM_ARM925T && !wasT) {
            if ((instr & 0xfe000000u) == 0xfa000000u)
                return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
            return PREFIX_EXEC_FN(execFn_noop<memorySystemKind, wasT>);
        }
        switch ((instr >> 24) & 0x0f) {
            case 5:
            case 7:
                return (instr & 0x0D70F000UL) == 0x0550F000UL
                           ? PREFIX_EXEC_FN(execFn_noop<memorySystemKind, wasT>)
                           : PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

            case 10:
            case 11:
                return (instr & 0x01000000UL)
                           ? PREFIX_EXEC_FN(execFn_b2thumb<memorySystemKind, wasT, true>)
                           : PREFIX_EXEC_FN(execFn_b2thumb<memorySystemKind, wasT, false>);

            case 12:
            case 13:
                return PREFIX_EXEC_FN(execFn_cp_mem2reg<memorySystemKind, wasT, true>);

            case 14:
                return PREFIX_EXEC_FN(execFn_cp_dp<memorySystemKind, wasT, true>);
        }

        if (!wasT) {
            switch (instr) {
                case INSTR_PACE_ENTER:
                    return PREFIX_EXEC_FN(execFn_paceEnter<memorySystemKind>);

                case INSTR_PACE_RESUME:
                    return PREFIX_EXEC_FN(execFn_paceResume);

                case INSTR_PACE_RETURN_FROM_CALLOUT:
                    return PREFIX_EXEC_FN(execFn_paceReturnFromCallout<memorySystemKind>);

                case INSTR_TG50_LIBRARY_REFNUM:
                    return PREFIX_EXEC_FN(execFn_tg50LibraryRefnum<memorySystemKind>);

                case INSTR_PACE_DISPATCH:
                    return PREFIX_EXEC_FN(execFn_paceDispatch<memorySystemKind>);

                case INSTR_PEEPHOLE_ADS_UDIVMOD:
                    return PREFIX_EXEC_FN(execFn_peephole_ADC_udivmod<memorySystemKind>);

                case INSTR_PEEPHOLE_ADS_SDIVMOD:
                    return PREFIX_EXEC_FN(execFn_peephole_ADC_sdivmod<memorySystemKind>);

                case INSTR_PEEPHOLE_ADS_UDIV10:
                    return PREFIX_EXEC_FN(execFn_peephole_ADC_udiv10);

                case INSTR_PEEPHOLE_ADS_SDIV10:
                    return PREFIX_EXEC_FN(execFn_peephole_ADC_sdiv10);

                case INSTR_PEEPHOLE_ADS_MEMCPY:
                    return PREFIX_EXEC_FN(execFn_peephole_ADC_memcpy<memorySystemKind>);
            }
        }

        return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
    }

    switch ((instr >> 24) & 0x0F) {
        case 0:
        case 1:
            if ((instr & 0x00000090UL) == 0x00000090) {  // multiplies, extra load/stores
                                                         // (table 3.2)

                if ((instr & 0x00000060UL) == 0x00000000) {  // swp[b], mult(acc), mult(acc) long

                    if (instr & 0x01000000UL) {  // SWB/SWPB

                        switch ((instr >> 20) & 0x0F) {
                            case 0:  // SWP
                                return PREFIX_EXEC_FN(execFn_swb<memorySystemKind, wasT, 0>);

                            case 4:  // SWPB
                                return PREFIX_EXEC_FN(execFn_swb<memorySystemKind, wasT, 4>);

                            default:
                                return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
                        }

                    } else {
                        const bool flags = instr & 0x00100000UL;

#define EXEC_MULT(tag)                                                            \
    return flags ? PREFIX_EXEC_FN(execFn_mult<memorySystemKind, wasT, tag, true>) \
                 : PREFIX_EXEC_FN(execFn_mult<memorySystemKind, wasT, tag, false>);

                        switch ((instr >> 20) & 0x0F) {  // multiplies

                            case 0:  // MUL
                            case 1:
                                EXEC_MULT(0);

                            case 2:  // MLA
                            case 3:
                                EXEC_MULT(2);

                            case 8:  // UMULL
                            case 9:
                            case 12:  // SMULL
                            case 13:
                                EXEC_MULT(8);

                            case 10:  // UMLAL
                            case 11:
                            case 14:  // SMLAL
                            case 15:
                                EXEC_MULT(10);

                            default:
                                return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
                        }

#undef EXEC_MULT
                    }
                } else {  // load/store signed/unsigned byte/halfword/two_words
                    uint_fast8_t mode = cpuPrvArmAdrModeDecode_3(instr);
                    const bool pc = ((instr >> 16) & 0x0f) == REG_NO_PC;
                    const bool addAfter = !(instr & 0x01000000UL) || (instr & 0x00200000UL);
                    const bool addBefore = (instr & 0x01000000UL);
                    const bool negate = !(instr & 0x00800000UL);
                    const bool immediate = instr & 0x00400000UL;

                    if (mode & ARM_MODE_2_INV)
                        return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

#define EXEC_LOAD_STORE_1_IMMEDIATE(mode, pc, addBefore, addAfter, immediate)                 \
    (negate ? PREFIX_EXEC_FN(execFn_load_store_1<memorySystemKind, wasT, mode, pc, addBefore, \
                                                 addAfter, immediate, true>)                  \
            : PREFIX_EXEC_FN(execFn_load_store_1<memorySystemKind, wasT, mode, pc, addBefore, \
                                                 addAfter, immediate, false>))

#define EXEC_LOAD_STORE_1_ADD_AFTER(mode, pc, addBefore, addAfter)                         \
    ((addBefore || addAfter)                                                               \
         ? (immediate ? EXEC_LOAD_STORE_1_IMMEDIATE(mode, pc, addBefore, addAfter, true)   \
                      : EXEC_LOAD_STORE_1_IMMEDIATE(mode, pc, addBefore, addAfter, false)) \
         : PREFIX_EXEC_FN(execFn_load_store_1<memorySystemKind, wasT, mode, pc, addBefore, \
                                              addAfter, false, false>))

#define EXEC_LOAD_STORE_1_ADD_BEFORE(mode, pc, addBefore)              \
    (addAfter ? EXEC_LOAD_STORE_1_ADD_AFTER(mode, pc, addBefore, true) \
              : EXEC_LOAD_STORE_1_ADD_AFTER(mode, pc, addBefore, false))

#define EXEC_LOAD_STORE_1_PC(mode, pc)                        \
    (addBefore ? EXEC_LOAD_STORE_1_ADD_BEFORE(mode, pc, true) \
               : EXEC_LOAD_STORE_1_ADD_BEFORE(mode, pc, false))

#define EXEC_LOAD_STORE_1(mode) \
    return (pc ? EXEC_LOAD_STORE_1_PC(mode, true) : EXEC_LOAD_STORE_1_PC(mode, false))

                    if (mode & ARM_MODE_3_LOAD) {
                        switch (mode & ARM_MODE_3_TYPE) {
                            case ARM_MODE_3_H:
                                EXEC_LOAD_STORE_1(ARM_MODE_3_LOAD | ARM_MODE_3_H);

                            case ARM_MODE_3_SH:
                                EXEC_LOAD_STORE_1(ARM_MODE_3_LOAD | ARM_MODE_3_SH);

                            case ARM_MODE_3_SB:
                                EXEC_LOAD_STORE_1(ARM_MODE_3_LOAD | ARM_MODE_3_SB);

                            case ARM_MODE_3_D:
                                EXEC_LOAD_STORE_1(ARM_MODE_3_LOAD | ARM_MODE_3_D);
                        }
                    } else {
                        switch (mode & ARM_MODE_3_TYPE) {
                            case ARM_MODE_3_H:
                                if (((instr >> 12) & 0x0f) == REG_NO_PC)
                                    EXEC_LOAD_STORE_1(ARM_MODE_3_H | ARM_MDOE_3_PCREL);
                                else
                                    EXEC_LOAD_STORE_1(ARM_MODE_3_H);

                            case ARM_MODE_3_SH:
                            case ARM_MODE_3_SB:
                                return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

                            case ARM_MODE_3_D:
                                EXEC_LOAD_STORE_1(ARM_MODE_3_D);
                        }
                    }
#undef EXEC_LOAD_STORE_1_ADD_BEFORE
#undef EXEC_LOAD_STORE_1_ADD_AFTER
#undef EXEC_LOAD_STORE_1_IMMEDIATE
#undef EXEC_LOAD_STORE_1_PC
#undef EXEC_LOAD_STORE_1
                }
            } else if ((instr & 0x01900000UL) == 0x01000000UL) {  // misc instrs (table 3.3)
                switch ((instr >> 4) & 0x0F) {
                    case 0:  // move reg to PSR or move PSR to reg

                        if ((instr & 0x00BF0FFFUL) == 0x000F0000UL) {  // move PSR to reg
                            return (instr & 0x00400000UL)
                                       ? PREFIX_EXEC_FN(
                                             execFn_psr2reg<memorySystemKind, wasT, true>)
                                       : PREFIX_EXEC_FN(
                                             execFn_psr2reg<memorySystemKind, wasT, false>);
                        } else if ((instr & 0x00B0FFF0UL) == 0x0020F000UL) {  // move reg to PSR
                            if ((instr & 0x0f) == 0x0f)
                                return (instr & 0x00400000UL)
                                           ? PREFIX_EXEC_FN(
                                                 execFn_reg2psr<memorySystemKind, wasT, true, true>)
                                           : PREFIX_EXEC_FN(execFn_reg2psr<memorySystemKind, wasT,
                                                                           false, true>);
                            else
                                return (instr & 0x00400000UL)
                                           ? PREFIX_EXEC_FN(execFn_reg2psr<memorySystemKind, wasT,
                                                                           true, false>)
                                           : PREFIX_EXEC_FN(execFn_reg2psr<memorySystemKind, wasT,
                                                                           false, false>);

                        } else
                            return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

                    case 5:  // enhanced DSP adds/subtracts
                        if (instr & 0x00000F00UL)
                            return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

                        switch ((instr >> 21) & 3) {  // what op?
                            case 0:                   // QADD
                                return PREFIX_EXEC_FN(execFn_dspadd<memorySystemKind, wasT, 0>);

                            case 1:  // QSUB
                                return PREFIX_EXEC_FN(execFn_dspadd<memorySystemKind, wasT, 1>);

                            case 2:  // QDADD
                                return PREFIX_EXEC_FN(execFn_dspadd<memorySystemKind, wasT, 2>);

                            case 3:  // QDSUB
                                return PREFIX_EXEC_FN(execFn_dspadd<memorySystemKind, wasT, 3>);

                            default:
                                __builtin_unreachable();
                        }

                    case 7:  // soft breakpoint
                        return PREFIX_EXEC_FN(execFn_softbreak<memorySystemKind, wasT>);

                    case 8:
                    case 9:
                    case 10:
                    case 11:
                    case 12:
                    case 13:
                    case 14:
                    case 15:
                        switch ((instr >> 21) & 3) {  // what op?
                            case 0:                   // SMLAxy
                                return PREFIX_EXEC_FN(execFn_dspmul<memorySystemKind, wasT, 0>);

                            case 1:  // SMLAWy/SMULWy
                                if ((instr & 0x00000020UL) && (instr & 0x0000F000UL))
                                    return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

                                return PREFIX_EXEC_FN(execFn_dspmul<memorySystemKind, wasT, 1>);

                            case 2:  // SMLALxy
                                return PREFIX_EXEC_FN(execFn_dspmul<memorySystemKind, wasT, 2>);

                            case 3:  // SMULxy
                                if (instr & 0x0000F000UL)
                                    return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
                                return PREFIX_EXEC_FN(execFn_dspmul<memorySystemKind, wasT, 3>);

                            default:
                                __builtin_unreachable();
                        }

                    case 1:  // BLX/BX/BXJ or CLZ
                    case 3:
                        if (instr & 0x00400000UL) {  // CLZ
                            return PREFIX_EXEC_FN(execFn_clz<memorySystemKind, wasT>);
                        } else {
                            if ((instr & 0x0FFFFF00UL) != 0x012FFF00UL)
                                return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

                            return (instr & 0x00000030UL) == 0x00000030UL
                                       ? PREFIX_EXEC_FN(execFn_bl_reg<memorySystemKind, wasT, true>)
                                       : PREFIX_EXEC_FN(
                                             execFn_bl_reg<memorySystemKind, wasT, false>);
                        }

                    default:
                        return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
                }

                // fall through to data processing;
            }

            [[fallthrough]];

        case 2:
        case 3:  // data process immediate val, move imm to SR
        {
            const bool setFlags = !!(instr & 0x00100000UL);
            const bool srcPc = ((instr >> 16) & 0x0F) == 0x0f;
            const bool destPc = ((instr >> 12) & 0x0F) == 0x0f;

#define EXEC_DPROC(op)                                                                          \
    if (setFlags) {                                                                             \
        if (srcPc)                                                                              \
            return destPc ? PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, true, true, true>)     \
                          : PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, true, true, false>);   \
        else                                                                                    \
            return destPc ? PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, true, false, true>)    \
                          : PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, true, false, false>);  \
    } else {                                                                                    \
        if (srcPc)                                                                              \
            return destPc ? PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, false, true, true>)    \
                          : PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, false, true, false>);  \
        else                                                                                    \
            return destPc ? PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, false, false, true>)   \
                          : PREFIX_EXEC_FN(                                                     \
                                execFn_dproc<memorySystemKind, wasT, op, false, false, false>); \
    }

            switch ((instr >> 21) & 0x0F) {
                case 0:  // AND
                    EXEC_DPROC(0);

                case 1:  // EOR
                    EXEC_DPROC(1);

                case 2:  // SUB
                    EXEC_DPROC(2);

                case 3:  // RSB
                    EXEC_DPROC(3);

                case 4:  // ADD
                    EXEC_DPROC(4);

                case 5:  // ADC
                    EXEC_DPROC(5);

                case 6:  // SBC
                    EXEC_DPROC(6);

                case 7:  // RSC
                    EXEC_DPROC(7);

                case 8:  // TST
                    if (!setFlags) return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
                    EXEC_DPROC(8);

                case 9:  // TEQ
                    EXEC_DPROC(9);

                case 10:  // CMP
                    if (!setFlags) return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
                    EXEC_DPROC(10);

                case 11:  // CMN
                    EXEC_DPROC(11);

                case 12:  // ORR
                    EXEC_DPROC(12);

                case 13:  // MOV
                    EXEC_DPROC(13);

                case 14:  // BIC
                    EXEC_DPROC(14);

                case 15:  // MVN
                    EXEC_DPROC(15);

                default:
                    __builtin_unreachable();
            }
#undef EXEC_DPROC
        } break;

        case 4:
        case 5:  // load/store imm offset

            goto load_store_mode_2;
            break;

        case 6:
        case 7:                        // load/store reg offset
            if (instr & 0x00000010UL)  // media and undefined instrs
                return PREFIX_EXEC_FN(execFn_invalidMedia<memorySystemKind, wasT>);

        load_store_mode_2: {
            const uint_fast8_t mode = cpuPrvArmAdrModeDecode_2(instr);
            const uint8_t regSrc = (instr >> 16) & 0x0f;
            const uint8_t regDst = (instr >> 12) & 0x0f;
            const bool srcPc = regSrc == 15;
            const bool destPc = regDst == 15;
            const bool addAfter = !(instr & 0x01000000UL) || (instr & 0x00200000UL);
            const bool addBefore = (instr & 0x01000000UL);
            const bool negate = !(instr & 0x00800000UL);
            const bool immediate = !(instr & 0x02000000UL);
            const bool syscall = (regSrc == 9 && regDst == 12) || (regSrc == 12 && destPc);

#define EXEC_LOAD_STORE_2_IMMEDIATE(mode, srcPc, destPc, addBefore, addAfter, immediate)         \
    (negate                                                                                      \
         ? PREFIX_EXEC_FN(execFn_memop_load_store_2<memorySystemKind, wasT, mode, srcPc, destPc, \
                                                    addBefore, addAfter, immediate, true>)       \
         : PREFIX_EXEC_FN(execFn_memop_load_store_2<memorySystemKind, wasT, mode, srcPc, destPc, \
                                                    addBefore, addAfter, immediate, false>))

#define EXEC_LOAD_STORE_2_ADD_AFTER(mode, srcPc, destPc, addBefore, addAfter)                     \
    ((addBefore || addAfter)                                                                      \
         ? (immediate                                                                             \
                ? EXEC_LOAD_STORE_2_IMMEDIATE(mode, srcPc, destPc, addBefore, addAfter, true)     \
                : EXEC_LOAD_STORE_2_IMMEDIATE(mode, srcPc, destPc, addBefore, addAfter, false))   \
         : (PREFIX_EXEC_FN(execFn_memop_load_store_2<memorySystemKind, wasT, mode, srcPc, destPc, \
                                                     addBefore, addAfter, false, false>)))

#define EXEC_LOAD_STORE_2_ADD_BEFORE(mode, srcPc, destPc, addBefore)              \
    (addAfter ? EXEC_LOAD_STORE_2_ADD_AFTER(mode, srcPc, destPc, addBefore, true) \
              : EXEC_LOAD_STORE_2_ADD_AFTER(mode, srcPc, destPc, addBefore, false))

#define EXEC_LOAD_STORE_2_DEST_PC(mode, srcPc, destPc)                   \
    (addBefore ? EXEC_LOAD_STORE_2_ADD_BEFORE(mode, srcPc, destPc, true) \
               : EXEC_LOAD_STORE_2_ADD_BEFORE(mode, srcPc, destPc, false))

#define EXEC_LOAD_STORE_2_SRC_PC(mode, srcPc)              \
    (destPc ? EXEC_LOAD_STORE_2_DEST_PC(mode, srcPc, true) \
            : EXEC_LOAD_STORE_2_DEST_PC(mode, srcPc, false))

#define EXEC_LOAD_STORE_2(mode) \
    return (srcPc ? EXEC_LOAD_STORE_2_SRC_PC(mode, true) : EXEC_LOAD_STORE_2_SRC_PC(mode, false))

            if (mode & ARM_MODE_2_INV)
                return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);

            if (mode & ARM_MODE_2_LOAD) {
                if (mode & ARM_MODE_2_WORD) {
                    if (mode & ARM_MODE_2_T) {
                        if (syscall)
                            EXEC_LOAD_STORE_2(ARM_MODE_2_LOAD | ARM_MODE_2_WORD | ARM_MODE_2_T |
                                              ARM_MODE_2_SYSCALL);
                        else
                            EXEC_LOAD_STORE_2(ARM_MODE_2_LOAD | ARM_MODE_2_WORD | ARM_MODE_2_T);
                    } else {
                        if (syscall)
                            EXEC_LOAD_STORE_2(ARM_MODE_2_LOAD | ARM_MODE_2_WORD |
                                              ARM_MODE_2_SYSCALL);
                        else
                            EXEC_LOAD_STORE_2(ARM_MODE_2_LOAD | ARM_MODE_2_WORD);
                    }
                } else {
                    if (mode & ARM_MODE_2_T) {
                        EXEC_LOAD_STORE_2(ARM_MODE_2_LOAD | ARM_MODE_2_T);
                    } else {
                        EXEC_LOAD_STORE_2(ARM_MODE_2_LOAD);
                    }
                }
            } else {
                if (mode & ARM_MODE_2_WORD) {
                    if (mode & ARM_MODE_2_T) {
                        EXEC_LOAD_STORE_2(ARM_MODE_2_WORD | ARM_MODE_2_T);
                    } else {
                        EXEC_LOAD_STORE_2(ARM_MODE_2_WORD);
                    }
                } else {
                    if (mode & ARM_MODE_2_T) {
                        EXEC_LOAD_STORE_2(ARM_MODE_2_T);
                    } else {
                        EXEC_LOAD_STORE_2(0);
                    }
                }
            }
#undef EXEC_LOAD_STORE_2_IMMEDIATE
#undef EXEC_LOAD_STORE_2_SHIFT_MODE
#undef EXEC_LOAD_STORE_2_ADD_AFTER
#undef EXEC_LOAD_STORE_2_ADD_BEFORE
#undef EXEC_LOAD_STORE_2_DEST_PC
#undef EXEC_LOAD_STORE_2_SRC_PC
#undef EXEC_LOAD_STORE_2
        }

#define EXEC_LOAD_STORE_MULTI(wasT, mode, isLoad)                                         \
    ((instr & 0x00400000UL)                                                               \
         ? PREFIX_EXEC_FN(                                                                \
               execFn_memop_load_store_multi<memorySystemKind, wasT, mode, isLoad, true>) \
         : PREFIX_EXEC_FN(                                                                \
               execFn_memop_load_store_multi<memorySystemKind, wasT, mode, isLoad, false>))

        case 8:
        case 9:  // load/store multiple
        {
            const uint_fast8_t mode = cpuPrvArmAdrModeDecode_4(instr);
            const bool isLoad = !!(instr & 0x00100000UL);

            if (mode & ARM_MODE_4_WBK) {
                if (mode & ARM_MODE_4_INC) {
                    if (mode & ARM_MODE_4_BFR)
                        return isLoad ? EXEC_LOAD_STORE_MULTI(
                                            wasT, ARM_MODE_4_WBK | ARM_MODE_4_INC | ARM_MODE_4_BFR,
                                            true)
                                      : EXEC_LOAD_STORE_MULTI(
                                            wasT, ARM_MODE_4_WBK | ARM_MODE_4_INC | ARM_MODE_4_BFR,
                                            false);
                    else
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_WBK | ARM_MODE_4_INC,
                                                              true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_WBK | ARM_MODE_4_INC,
                                                              false);
                } else {
                    if (mode & ARM_MODE_4_BFR)
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_WBK | ARM_MODE_4_BFR,
                                                              true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_WBK | ARM_MODE_4_BFR,
                                                              false);
                    else
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_WBK, true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_WBK, false);
                }
            } else {
                if (mode & ARM_MODE_4_INC) {
                    if (mode & ARM_MODE_4_BFR)
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_INC | ARM_MODE_4_BFR,
                                                              true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_INC | ARM_MODE_4_BFR,
                                                              false);
                    else
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_INC, true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_INC, false);
                } else {
                    if (mode & ARM_MODE_4_BFR)
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_BFR, true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, ARM_MODE_4_BFR, false);
                    else
                        return isLoad ? EXEC_LOAD_STORE_MULTI(wasT, 0, true)
                                      : EXEC_LOAD_STORE_MULTI(wasT, 0, false);
                }
            }
        }
#undef EXEC_LOAD_STORE_MULTI

        case 10:
        case 11:  // B/BL/BLX(if cond=0b1111)
            return (instr & 0x01000000UL)
                       ? PREFIX_EXEC_FN(execFn_bl<memorySystemKind, wasT, true>)
                       : PREFIX_EXEC_FN(execFn_bl<memorySystemKind, wasT, false>);

        case 12:
        case 13:  // coprocessor load/store and double register transfers
                  // coproc_mem_2reg:
            return PREFIX_EXEC_FN(execFn_cp_mem2reg<memorySystemKind, wasT, false>);

        case 14:  // coprocessor data processing and register transfers
            // coproc_dp:
            return PREFIX_EXEC_FN(execFn_cp_dp<memorySystemKind, wasT, false>);

        case 15:  // SWI
            return PREFIX_EXEC_FN(execFn_swi<memorySystemKind, wasT>);
    }

    return PREFIX_EXEC_FN(execFn_invalid<memorySystemKind, wasT>);
}

template <int memorySystemKind>
static void execFn_thumb_3_ldr(struct ArmCpu *cpu, uint32_t instr) {
    const uint32_t pc = cpuPrvGetReg<true>(cpu, REG_NO_PC) & ~0x03UL;
    const uint32_t addr = pc + ((instr & 0xff) << 2);
    uint32_t memVal32;
    uint_fast8_t fsr;

    bool ok = cpuPrvMemOp<memorySystemKind, 4, false>(cpu, &memVal32, addr, cpu->privileged, &fsr);
    if (!ok)
        cpuPrvHandleMemErr<memorySystemKind>(cpu, addr, false, false, fsr);
    else
        cpuPrvSetRegNotPC(cpu, (instr >> 8) & 0x07, memVal32);
}

template <int memorySystemKind, bool pcD, bool pcS>
static void execFn_thumb_4_add(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t vD = (instr & 7) | ((instr >> 4) & 0x08);
    uint_fast8_t v8 = (instr >> 3) & 0xF;

    uint32_t v32 = cpuPrvGetReg<true, pcD>(cpu, vD) + cpuPrvGetReg<true, pcS>(cpu, v8);
    if constexpr (pcD) v32 |= 1;

    cpuPrvSetReg<pcD, memorySystemKind>(cpu, vD, v32);
}

template <int memorySystemKind, bool pcD, bool pcS>
static void execFn_thumb_3_mov(struct ArmCpu *cpu, uint32_t instr) {
    uint_fast8_t vD = (instr & 7) | ((instr >> 4) & 0x08);
    uint_fast8_t v8 = (instr >> 3) & 0xF;

    uint32_t v32 = cpuPrvGetReg<true, pcS>(cpu, v8);
    if constexpr (pcD) v32 |= 1;

    cpuPrvSetReg<pcD, memorySystemKind>(cpu, vD, v32);
}

template <int memorySystemKind, bool blx, bool pcS>
static void execFn_thumb_bl_x(struct ArmCpu *cpu, uint32_t instr) {
    if (blx && armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, true>(cpu, instr);

    if constexpr (blx) cpu->regs[REG_NO_LR] = cpu->regs[REG_NO_PC] + 1;

    if constexpr (pcS)
        cpuPrvSetPC<memorySystemKind>(cpu, (cpu->regs[REG_NO_PC] + 2) & ~3UL);
    else
        cpuPrvSetPC<memorySystemKind>(cpu, cpu->regs[(instr >> 3) & 0xF]);
}

template <int memorySystemKind, bool sp>
static void execFn_thumb_load_addr(struct ArmCpu *cpu, uint32_t instr) {
    cpuPrvSetReg<false, memorySystemKind>(
        cpu, (instr >> 8) & 0x07,
        (sp ? cpuPrvGetRegNotPC(cpu, REG_NO_SP) : (cpuPrvGetReg<true>(cpu, REG_NO_PC) & ~0x03UL)) +
            ((instr & 0xff) << 2));
}

template <int memorySystemKind>
static void execFn_thumb_bl_x_prefix(struct ArmCpu *cpu, uint32_t instr) {
    uint32_t offsetHi = instr & 0x7FF;

    if (instr & 0x0400) offsetHi |= 0x000FF800UL;
    cpu->regs[REG_NO_LR] = cpu->regs[REG_NO_PC] + 2 + (offsetHi << 12);
}

template <int memorySystemKind>
static void execFn_thumb_bl_suffix(struct ArmCpu *cpu, uint32_t instr) {
    const uint32_t lr = cpu->regs[REG_NO_PC] | 1ul;
    const uint32_t offsetLo = instr & 0x7FF;

    cpu->regs[REG_NO_PC] = cpu->regs[REG_NO_LR] + (offsetLo << 1);
    cpu->regs[REG_NO_LR] = lr;
    if (unlikely(cpu->earlyAudioHook!=nullptr) &&
        (cpu->curInstrPC==cpu->earlyAudioFrom[0] || cpu->curInstrPC==cpu->earlyAudioFrom[1]))
        cpu->earlyAudioHook(cpu,cpu->earlyAudioContext,cpu->regs[REG_NO_PC]|1u,cpu->curInstrPC);
}

template <int memorySystemKind>
static void execFn_thumb_blx_suffix(struct ArmCpu *cpu, uint32_t instr) {
    if (armKindIsV4T(memorySystemKind)) return execFn_invalid<memorySystemKind, true>(cpu, instr);

    const uint32_t lr = cpu->regs[REG_NO_PC] | 1ul;
    const uint32_t offsetLo = instr & 0x7FF;

    if (cpu->T) cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

    cpu->regs[REG_NO_PC] = (cpu->regs[REG_NO_LR] + (offsetLo << 1)) & ~3ul;
    cpu->regs[REG_NO_LR] = lr;
    cpu->T = 0;
}

template <int memorySystemKind>
static ExecFn ATTR_EMCC_NOINLINE cpuPrvDecoderThumb(uint32_t instr) {
    switch (instr >> 12) {
        case 4:  // LDR(3) ADD(4) CMP(3) MOV(3) BX MVN CMP(2) CMN TST ADC SBC NEG MUL LSL(2)
                 // LSR(2) ASR(2) ROR AND EOR ORR BIC

            if (instr & 0x0800) {  // LDR(3)
                return PREFIX_EXEC_FN(execFn_thumb_3_ldr<memorySystemKind>);
            } else if (instr & 0x0400) {
                const bool pcD = ((instr & 7) | ((instr >> 4) & 0x08)) == 15;
                const bool pcS = ((instr >> 3) & 0xF) == 15;
                const bool blx = instr & 0x80;

                switch ((instr >> 8) & 0x03) {
                    case 0:
                        return (
                            pcS ? (pcD ? PREFIX_EXEC_FN(
                                             execFn_thumb_4_add<memorySystemKind, true, true>)
                                       : PREFIX_EXEC_FN(
                                             execFn_thumb_4_add<memorySystemKind, false, true>))
                                : (pcD ? PREFIX_EXEC_FN(
                                             execFn_thumb_4_add<memorySystemKind, true, false>)
                                       : PREFIX_EXEC_FN(
                                             execFn_thumb_4_add<memorySystemKind, false, false>)));

                    case 2:
                        return (
                            pcS ? (pcD ? PREFIX_EXEC_FN(
                                             execFn_thumb_3_mov<memorySystemKind, true, true>)
                                       : PREFIX_EXEC_FN(
                                             execFn_thumb_3_mov<memorySystemKind, false, true>))
                                : (pcD ? PREFIX_EXEC_FN(
                                             execFn_thumb_3_mov<memorySystemKind, true, false>)
                                       : PREFIX_EXEC_FN(
                                             execFn_thumb_3_mov<memorySystemKind, false, false>)));

                    case 3:
                        return blx ? (pcS ? PREFIX_EXEC_FN(
                                                execFn_thumb_bl_x<memorySystemKind, true, true>)
                                          : PREFIX_EXEC_FN(
                                                execFn_thumb_bl_x<memorySystemKind, true, false>))
                                   : (pcS ? PREFIX_EXEC_FN(
                                                execFn_thumb_bl_x<memorySystemKind, false, true>)
                                          : PREFIX_EXEC_FN(
                                                execFn_thumb_bl_x<memorySystemKind, false, false>));
                }
            }

            break;

        case 10:
            return (instr & 0x0800)
                       ? PREFIX_EXEC_FN(execFn_thumb_load_addr<memorySystemKind, true>)
                       : PREFIX_EXEC_FN(execFn_thumb_load_addr<memorySystemKind, false>);

        case 14:
        case 15:
            switch ((instr >> 11) & 3) {
                case 1:
                    return PREFIX_EXEC_FN(execFn_thumb_blx_suffix<memorySystemKind>);

                case 2:
                    return PREFIX_EXEC_FN(execFn_thumb_bl_x_prefix<memorySystemKind>);

                case 3:
                    return PREFIX_EXEC_FN(execFn_thumb_bl_suffix<memorySystemKind>);
            }
    }

    ERR("thumb opcode should be transcoded:" __FILE__ ":" str(__LINE__));
    __builtin_unreachable();
}

template <int memorySystemKind>
uint32_t cpuDecodeArm(uint32_t instr) {
    return cpuPrvCompressExecFn(cpuPrvDecoderArm<memorySystemKind, false>(instr));
}

template <int memorySystemKind>
uint32_t cpuDecodeThumb(uint16_t instr, uint32_t &translatedInstr) {
    if constexpr (armKindIsArm1136(memorySystemKind)) {
        if (auto exec = cpuPrvArmv6Decode<true>(instr)) {
            translatedInstr = instr;
            return cpuPrvCompressExecFn(exec);
        }
    }
    translatedInstr = table_thumb2arm[instr];

    if (translatedInstr) {
        return cpuPrvCompressExecFn(cpuPrvDecoderArm<memorySystemKind, true>(translatedInstr));
    } else {
        translatedInstr = instr;
        return cpuPrvCompressExecFn(cpuPrvDecoderThumb<memorySystemKind>(instr));
    }
}

// icacheFetchCached for a va in the same 32-byte line as the previous fetch. The line
// was valid for lineVa when ic->epoch was lineEpoch, and the epoch moves on every
// invalidation and refill, so an unchanged epoch means the line still holds lineVa.
// The ARM920T copy never uses it: it fetches every instruction through icacheFetch.
// The decoded slot is still checked, since execFns can decode other slots of the line.
template <int size>
static FORCE_INLINE bool cpuPrvFetchSameLine(const struct icache* ic, const struct icacheline* line,
                                             uint32_t lineVa, uint32_t lineEpoch, uint32_t va,
                                             uint32_t& instr, uint32_t& decoded, uint32_t& cost) {
    // lineVa is line aligned, so this also requires va to be aligned to size.
    if ((va & ~uint32_t((1u << CACHE_LINE_WIDTH_BITS) - size)) != lineVa) return false;
    if (ic->epoch != lineEpoch) return false;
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

// After a fetch outside the fast path: remember pc's line for cpuPrvFetchSameLine if the
// cache holds it now, otherwise make the fast path miss until the next slow fetch.
static FORCE_INLINE void cpuPrvRememberLine(const struct icache* ic, uint32_t pc, uint32_t key,
                                            const struct icacheline*& line, uint32_t& lineVa,
                                            uint32_t& lineEpoch) {
    line = ic->cache + calculateIndex(pc);
    lineVa = line->revision == ic->revision && line->tag == calculateTag(pc) && line->fetchKey == key
                 ? maskLine(pc)
                 : 0xffffffff;
    lineEpoch = ic->epoch;
}

// The fetch memo is live only while the guest TLB and its permissions still agree with it.
static FORCE_INLINE bool cpuPrvArm710FetchMemo(const ArmCpu* cpu, uint32_t pc) {
    const auto* ic = cpu->ic;
    const auto* mmu = cpu->memorySystem.mmu;
    const auto& memo = ic->armV4Translation;
    return memo.valid && memo.page == pc >> 12 && memo.privileged == cpu->privileged &&
           memo.tlbWrites == mmu->tlbWrites && memo.permGen == ic->permGen &&
           memo.ttp == mmu->transTablPA;
}

// The ARM710A uses the decode lines for immutable ROM, keyed by physical address.
// The ordinary fetch handles TLB fills, prefetch aborts and the MMU switch continuation.
static __attribute__((noinline)) bool cpuPrvArm710FetchRomMiss(ArmCpu* cpu, uint32_t pc, uint_fast8_t* fsr,
                                                               uint32_t& instr, uint32_t& decoded) {
    auto* ic = cpu->ic;
    const bool continuation = ic->arm920ContinuationCount;
    if (!icacheFetch<ARM_MEMORY_SYSTEM_ARM710T, 4, false>(ic, pc, cpu->privileged, fsr, instr, decoded)) return false;
    if (continuation || !cpuPrvArm710FetchMemo(cpu, pc)) return true;

    const uint32_t page = ic->armV4Translation.paPage << 12;
    bool ram;
    if (!cpu->leanPage(cpu->leanContext, page, false, &ram) || ram) return true;

    const uint32_t pa = page | (pc & 0xfff);
    auto& line = ic->cache[calculateIndex(pa)];
    if (line.revision != ic->revision || line.tag != calculateTag(pa) || line.fetchKey != 0) {
        std::memset(line.decoded, 0, sizeof(line.decoded));
        line.tag = calculateTag(pa);
        line.revision = ic->revision;
        line.fetchKey = 0;
    }
    const unsigned offset = calculateLineIndex(pa);
    std::memcpy(line.data + offset, &instr, sizeof(instr));
    line.decoded[offset >> 1] = (decoded << DECODED_BITS_SHIFT) | DECODED_BITS_ARM;
    line.cost[offset >> 1] = ic->lastCost;
    return true;
}

static FORCE_INLINE bool cpuPrvArm710FetchRom(ArmCpu* cpu, uint32_t pc, uint32_t clocks, uint_fast8_t* fsr,
                                              uint32_t& instr, uint32_t& decoded) {
    auto* const ic = cpu->ic;
    if (likely(!(pc & 3) && !ic->arm920ContinuationCount && cpuPrvArm710FetchMemo(cpu, pc))) {
        const auto& memo = ic->armV4Translation;
        const uint32_t pa = (memo.paPage << 12) | (pc & 0xfff);
        const auto& line = ic->cache[calculateIndex(pa)];
        const unsigned offset = calculateLineIndex(pa);
        const uint32_t slot = line.decoded[offset >> 1];
        if (likely(line.revision == ic->revision && line.tag == calculateTag(pa) &&
                   line.fetchKey == 0 && (slot & DECODED_BITS) == DECODED_BITS_ARM)) {
            std::memcpy(&instr, line.data + offset, sizeof(instr));
            decoded = int32_t(slot) >> DECODED_BITS_SHIFT;
            ic->lastCost = line.cost[offset >> 1];
            if (cpu->arm710Cost) {
                const bool cached = memo.cacheable && (*cpu->cp15ControlWord & 4);
                const uint32_t line = pc >> 4;
                const uint32_t want = line | cost::Arm710Cache::kValid;
                // Keep the four-way hit check inline for the common cached fetch.
                const auto& ways = cpu->arm710Cache.tag[line & (cost::Arm710Cache::kSets - 1)];
                if (!cached || (ways[0] != want && ways[1] != want && ways[2] != want && ways[3] != want)) {
                    const uint64_t now = cpu->costClock + clocks + cpu->jitHint.pending;
                    cpu->jitHint.pending += cpu->arm710Cache.read(pc, cached, now, cost::kArm710Charges);
                }
            }
            return true;
        }
    }
    return cpuPrvArm710FetchRomMiss(cpu, pc, fsr, instr, decoded);
}

template <bool thumb, bool unitCost = false>
static FORCE_INLINE bool cpuPrvArmCacheSlot(struct icache* ic, const icache::Arm920Line& line, uint32_t pc,
                                             uint32_t& instr, uint32_t& decoded) {
    constexpr unsigned size = thumb ? 2 : 4;
    const unsigned slot = (pc & 31) / size;
    if constexpr (thumb) {
        if (!(line.thumbDecoded & (1u << slot))) return false;
        instr = line.thumbInstr[slot];
        decoded = line.thumbExec[slot];
        if constexpr (!unitCost) ic->lastCost = line.thumbCost[slot];
    } else {
        if (!(line.armDecoded & (1u << slot))) return false;
        instr = line.words[slot];
        decoded = line.armExec[slot];
        if constexpr (!unitCost) ic->lastCost = line.armCost[slot];
    }
    return true;
}

// The decoded hit through the translation memo and the most recent or hinted line. On a miss icacheFetch fills it.
template <bool arm926 = false, bool thumb = false, bool unitCost = false>
static FORCE_INLINE bool cpuPrvArm920FetchHit(const struct ArmCpu *cpu, struct icache *ic, uint32_t pc, uint32_t &instr,
                                             uint32_t &decoded, icache::Arm920Line **hitLine = nullptr) {
    if (ic->arm920Prefetched) {
        if constexpr (thumb) return false;
        // cpuArm920PeekStep's hit, taken as icacheFetch would take that prefetch: its word, and the decode and charge
        // of the slot it came from. Any other prefetch, or one for another fetch, goes to icacheFetch as before.
        if (!ic->arm920PrefetchDecoded || pc != ic->arm920PrefetchVa || ic->arm920PrefetchSize != 4 ||
            cpu->privileged != ic->arm920PrefetchPrivileged)
            return false;
        ic->arm920Prefetched = false;
        const auto &line = *ic->arm920PrefetchLine;
        const unsigned slot = (pc & 31) / 4;
        instr = ic->arm920PrefetchWord;
        decoded = line.armExec[slot];
        ic->lastCost = line.armCost[slot];
        return true;
    }
    constexpr unsigned alignment = thumb ? 1 : 3;
    if ((pc & alignment) || ic->arm920ContinuationCount || ic->arm920LeanWord || !ic->arm920Enabled)
        return false;
    const uint32_t mva = pc < 0x02000000u && ic->fcsePid ? pc | *ic->fcsePid : pc;
    const ArmMmu *const mmu = ic->memorySystem.mmu;
    const auto &memo = ic->armV4Translation;
    if (!(memo.valid && memo.page == mva >> 12 && memo.privileged == cpu->privileged &&
          memo.tlbWrites == mmu->tlbWrites && memo.permGen == ic->permGen && memo.ttp == mmu->transTablPA &&
          memo.cacheable))
        return false;
    constexpr unsigned wayMask = arm926 ? 3 : 63;
    const unsigned set = armCacheSet<arm926>(mva);
    const unsigned wayBase = armCacheWayBase<arm926>(set);
    const uint32_t base = mva & ~31u;
    const auto* tags = ic->arm920Tags[set & 7] + wayBase;
    unsigned index = ic->arm920Recent[set] & wayMask;
    if (tags[index] != base) {
        const unsigned hint = ic->arm920Hint[(mva >> 5) & 2047] & wayMask;
        if (tags[hint] != base) return false;
        ic->arm920Recent[set] = uint8_t(hint);
        index = hint;
    }
    auto& line = ic->arm920Lines[set & 7][wayBase + index];
    if (!cpuPrvArmCacheSlot<thumb, unitCost>(ic, line, pc, instr, decoded)) return false;
    if (hitLine) *hitLine = &line;
    return true;
}

// Exact's quiet-span runner: cpuCycleLine's loop for ARM920T and ARM926EJ-S, one instruction at a time from the inline
// fetch hit, with each instruction's checks first. Every instruction it runs is one a cpuCycle(cpu, 1) call would run
// the same way: the per-call work cpuPrvCycleBody does before the loop has nothing to do here (no interrupt due, which
// the caller checks, no MMU switch lag, no tail patch, PACE, native call or debugger), and the reasons it clears are
// cleared before the first instruction, as that call would; any reason set after an instruction ends the run there.
// Each instruction's memory charges join the count after it as cpuPrvTakeCharge adds them, so the data cache model
// sees costClock + the count as a call per instruction shows it. Stops before: a pc in stops, a fetch the inline hit
// doesn't answer, a word the slot's run note doesn't clear and check refuses (check may set the note). Stops after:
// the clocks reach budget, count instructions, an exception entry, an instruction-set switch, or run->stopAfter.
#ifdef FROND_DYNARMIC
template <bool thumb>
static uint32_t cpuPrvArm926JitLength(icache::Arm920Line& line, uint32_t pc) {
    constexpr uint32_t size = thumb ? 2 : 4;
    constexpr uint32_t shift = thumb ? 8 : 0;
    constexpr uint32_t mask = thumb ? 0xffff : 0xff;
    constexpr uint32_t valid = 1u << (thumb ? 31 : 30);
    auto& slots = line.arm926JitSlots;
    if (!(slots & valid)) {
        uint32_t bits = 0;
        const auto base = pc & ~31u;
        for (unsigned i = 0; i < 32 / size; ++i)
            if (jitArm926Plain(line.words[i * size / 4], thumb, base + i * size)) bits |= 1u << i;
        slots |= valid | (bits << shift);
    }
    const auto remaining = ((slots >> shift) & mask) >> ((pc & 31) / size);
    return __builtin_ctz(~remaining);
}

#endif

static FORCE_INLINE bool cpuPrvArm926ResidentTransfer(ArmCpu* cpu, uint32_t w) {
    // Unconditional pre-indexed LDR/STR without writeback, PC operands or patch dispatch.
    if ((w & 0xfd200000u) != 0xe5000000u) return false;
    const unsigned base = (w >> 16) & 15;
    const unsigned data = (w >> 12) & 15;
    if (base == 15 || data == 15 || (base == 9 && data == 12)) return false;
    uint32_t offset = w & 4095;
    if (w & (1u << 25)) {
        if (offset >= 15) return false;
        offset = cpu->regs[offset];
    }
    const uint32_t va = cpu->regs[base] + ((w & (1u << 23)) ? offset : -offset);
    const bool byte = (w & (1u << 22)) != 0, load = (w & (1u << 20)) != 0;
    if (!byte && (va & 3)) return false;
    auto* cache = cpu->arm920DataCache;
    const auto* mmu = cpu->memorySystem.mmu;
    if (!cache->arm926BoardFast || cache->guard.active || !cache->usesLines() ||
        !(*cpu->cp15ControlWord & 4) || mmu->transTablPA == MMU_DISABLED_TTP)
        return false;
    const uint32_t mva = cpuPrvMva(cpu, va);
    const auto& entry = mmu->tlb[mva >> 12];
    if (entry.gen != mmu->gen || !entry.c || !mmuArm926Allows(mmu, entry, cpu->privileged, !load)) return false;
    const auto set = armCacheSet<true>(mva);
    const auto way = cache->recent[set][0] & 3;
    auto& line = cache->lines[set & 7][armCacheWayBase<true>(set) + way];
    if (!line.valid || line.va != (mva & ~31u) || line.bufferable != bool(entry.b)) return false;
    if (load) {
        const uint32_t value = line.words[(mva & 31) / 4];
        cpu->regs[data] = byte ? uint8_t(value >> (8 * (mva & 3))) : value;
    } else {
        const auto& ram = cpu->mem->regions[REGION_RAM];
        // A dirty line keeps the physical address it was filled from.
        const uint32_t pa = line.pa + (mva & 31);
        if (!line.bufferable || !cache->ramSupported || !ram.ub || pa < ram.pa ||
            uint64_t(pa) + (byte ? 1 : 4) > ram.ub) return false;
        const uint32_t value = cpu->regs[data];
        if (byte) {
            const uint8_t low = uint8_t(value);
            cpuPrvWriteCachedWord<1>(line, mva & 31, &low);
        } else {
            cpuPrvWriteCachedWord<4>(line, mva & 31, &value);
        }
    }
    return true;
}

// Enter with a live code line and an approved, decoded prefix bounded by the remaining clocks.
template <bool fast = false>
static bool cpuPrvArm926ExecuteResident(ArmCpu* cpu, const icache::Arm920Line& initial, uint32_t pc, unsigned length,
                                       uint32_t& acc, uint32_t& done, uint32_t& cycleAcc, uint32_t budget = 0) {
    const auto* ic = cpu->ic;
    const auto* mmu = ic->memorySystem.mmu;
    const auto epoch = ic->epoch;
    const auto tlb = mmu->tlbWrites;
    const auto privileged = cpu->privileged;
    const auto sequence = cpu->exceptionSequence;
    const auto* active = &initial;
    for (;;) {
        const auto& line = *active;
        const unsigned first = (pc & 31) / 4;
        const unsigned last = first + length;
        const unsigned quiet = line.arm926Quiet;
        unsigned slot = first;
        for (; slot < last; ++slot, pc += 4) {
            cpu->regs[REG_NO_PC] = pc + 4;
            if (quiet & (1u << slot)) {
                cpuPrvDecompressExecFn(line.armExec[slot])(cpu, line.words[slot]);
                ++acc;
                ++done;
                continue;
            }

            if constexpr (fast) {
                const uint32_t w = line.words[slot];
                if ((w >> 28) != 15 && (w & 0x0e000000) == 0x0a000000) {
                    ++acc;
                    ++done;
                    if (cpuPrvConditionFails(cpu, w)) continue;
                    cpu->curInstrPC = pc;
                    if (w & (1u << 24)) cpu->regs[REG_NO_LR] = pc + 4;
                    const uint32_t target = pc + 8 + uint32_t(int32_t(w << 8) >> 6);
                    cpuPrvSetPC<ARM_MEMORY_SYSTEM_ARM926EJS>(cpu, target);
                    break;
                }
                if (cpuPrvArm926ResidentTransfer(cpu, w)) {
                    ++acc;
                    ++done;
                    continue;
                }
            }
            cpu->curInstrPC = pc;
            const uint32_t charged = ++acc;
            cycleAcc = charged;
            ++done;
            cpuPrvDecompressExecFn(line.armExec[slot])(cpu, line.words[slot]);
            cpuPrvTakeCharge(cpu, acc, cycleAcc);
            if (cpu->slowPath || cpu->T || cpu->exceptionSequence != sequence) return true;
            if (acc != charged || ic->epoch != epoch || mmu->tlbWrites != tlb || cpu->privileged != privileged ||
                ic->arm920Prefetched || ic->arm920ContinuationCount)
                return false;
            if (cpu->regs[REG_NO_PC] != pc + 4) break;
        }
        if (slot == last) cpu->curInstrPC = pc - 4;
        cycleAcc = acc;
        if constexpr (!fast) return false;

        pc = cpu->regs[REG_NO_PC];
        if (acc >= budget || (pc & 3) || cpu->jitHint.pending || cpu->codeHookCount || cpu->slowPath) return false;
        // Recheck the translation even for a branch within the line. No fetch or fill on a miss.
        const uint32_t mva = cpuPrvMva(cpu, pc);
        const auto& memo = ic->armV4Translation;
        if (!memo.valid || !memo.cacheable || memo.page != (mva >> 12) || memo.privileged != privileged ||
            memo.tlbWrites != tlb || memo.permGen != ic->permGen || memo.ttp != mmu->transTablPA ||
            !ic->arm920Enabled || ic->arm920LeanWord)
            return false;
        if (active->base != (mva & ~31u)) {
            const unsigned set = armCacheSet<true>(mva);
            const unsigned index = armCacheWayBase<true>(set) + (ic->arm920Recent[set] & 3);
            if (ic->arm920Tags[set & 7][index] != (mva & ~31u)) return false;
            active = &ic->arm920Lines[set & 7][index];
        }
        const unsigned next = (pc & 31) / 4;
        const unsigned ready = (active->armDecoded & active->armNote[2]) >> next;
        if (!(ready & 1)) return false;
        const uint32_t left = budget - acc;
        if (next < 3 && left >= 6) {
            // Every six-word JIT run on this line includes slots 2 through 5.
            const unsigned bits = active->arm926JitSlots;
            if (!(bits & (1u << 30)) || (bits & 0x3c) == 0x3c) return false;
        }
        length = std::min(unsigned(__builtin_ctz(~ready)), left);
    }
}

constexpr uint32_t arm926DelayBranch = 0x8afffffd, arm926EraseBranch = 0x3afffff2;

static FORCE_INLINE uint32_t cpuPrvArm926DelayPasses(ArmCpu* cpu, const icache::Arm920Line& line,
                                                   uint32_t pc, uint32_t instr, uint32_t clocks) {
    // SUBS r0,#1; BHI head must both be in this valid cache line.
    const unsigned slot = (pc & 31) / 4;
    if (slot >= 7 || instr != 0xe2500001 || line.words[slot + 1] != arm926DelayBranch || cpu->regs[0] <= 2)
        return 0;
    const uint32_t passes = std::min(clocks / 2, cpu->regs[0] - 1);
    if (passes < 2) return 0;

    const auto value = cpu->regs[0] -= passes;
    cpu->flags = ARM_SR_C | (value & ARM_SR_N) | (value == 0x7fffffffu ? ARM_SR_V : 0);
    cpu->curInstrPC = pc + 4;
    return passes * 2;
}

// A fold may use an ordinary buffered line after proving both the translation
// and the retained physical range. The newest way needs no replacement update.
static Arm920DataCache::Line* cpuPrvArm926LoopDataLine(ArmCpu* cpu, uint32_t va, unsigned bytes, bool write) {
    auto* cache = cpu->arm920DataCache;
    if (cache->guard.active || !cache->usesLines() || !(*cpu->cp15ControlWord & 4)) return nullptr;
    const auto* mmu = cpu->memorySystem.mmu;
    const uint32_t mva = cpuPrvMva(cpu, va);
    const auto& entry = mmu->tlb[mva >> 12];
    if (mmu->transTablPA == MMU_DISABLED_TTP || entry.gen != mmu->gen || !entry.c ||
        !mmuArm926Allows(mmu, entry, cpu->privileged, false))
        return nullptr;
    const unsigned set = armCacheSet<true>(mva);
    const unsigned index = armCacheWayBase<true>(set) + (cache->recent[set][0] & 3);
    if (cache->tags[set & 7][index] != (mva & ~31u)) return nullptr;
    auto& line = cache->lines[set & 7][index];
    if (line.bufferable != bool(entry.b)) return nullptr;
    if (write) {
        const auto& ram = cpu->mem->regions[REGION_RAM];
        const uint32_t pa = line.pa + (mva & 31);
        if (!entry.b || !mmuArm926Allows(mmu, entry, cpu->privileged, true) ||
            !cache->ramSupported || !ram.ub || pa < ram.pa || uint64_t(pa) + bytes > ram.ub)
            return nullptr;
    }
    return &line;
}

template <size_t count>
static bool cpuPrvArm926LoopCode(ArmCpu* cpu, uint32_t pc, const uint32_t (&words)[count]) {
    for (unsigned i = 0; i < std::size(words); ++i) {
        uint32_t word, pa;
        if (!cpuArm920ExactPeekFetch(cpu, pc + i * 4, &word, &pa) || word != words[i]) return false;
    }
    return true;
}

static FORCE_INLINE uint8_t cpuPrvArm926CachedByte(const Arm920DataCache::Line& line, uint32_t va) {
    return uint8_t(line.words[(va & 31) / 4] >> ((va & 3) * 8));
}

// The stock ECC loop shifts one source byte and writes its low bit on each pass.
static uint32_t cpuPrvArm926EccUnpack(ArmCpu* cpu, uint32_t pc, uint32_t instr, uint32_t clocks) {
    const unsigned sourceReg = (instr >> 16) & 15, sourceOffset = instr & 4095;
    const uint32_t remaining = cpu->regs[1], dest = cpu->regs[0];
    if ((instr & 0xfff0f000) != 0xe5d03000 || (sourceReg != 5 && sourceReg != 6) || sourceOffset > 2 ||
        remaining < 2 || remaining > 7)
        return 0;
    const unsigned count = std::min({clocks / 7, remaining, 32 - (dest & 31)});
    if (count < 2) return 0;
    const uint32_t source = cpu->regs[sourceReg] + sourceOffset;
    auto* from = cpuPrvArm926LoopDataLine(cpu, source, 1, true);
    auto* to = cpuPrvArm926LoopDataLine(cpu, dest, count, true);
    if (!from || !to) return 0;

    const uint32_t store = instr & ~((1u << 20) | (1u << 12));
    const uint32_t code[] = {instr, 0xe2511001, 0xe1a020a3, 0xe2033001, 0xe4c03001, store, 0x5afffff8};
    if (!cpuPrvArm926LoopCode(cpu, pc, code)) return 0;

    const uint8_t sourceByte = cpuPrvArm926CachedByte(*from, source);
    for (unsigned i = 0; i < count; ++i) {
        const uint8_t bit = (sourceByte >> i) & 1;
        cpuPrvWriteCachedWord<1>(*to, (dest & 31) + i, &bit);
    }
    // The final source store runs after every destination store, including on an alias.
    const uint8_t value = sourceByte >> count;
    cpuPrvWriteCachedWord<1>(*from, source & 31, &value);
    cpu->regs[0] = dest + count;
    cpu->regs[1] = remaining - count;
    cpu->regs[2] = value;
    cpu->regs[3] = (sourceByte >> (count - 1)) & 1;
    cpu->flags = (cpu->flags & 0x0fffffffu) | ARM_SR_C | (remaining == count ? ARM_SR_Z : 0);
    cpu->curInstrPC = pc + 24;
    return count * 7;
}

// The three ECC XOR loops differ only in their stack offsets.
static uint32_t cpuPrvArm926EccXor(ArmCpu* cpu, uint32_t pc, uint32_t instr, uint32_t clocks) {
    const uint32_t cursor = cpu->regs[1], end = cpu->regs[0];
    if ((instr & 0xfffff000) != 0xe5513000 || cursor >= end || end - cursor > 8) return 0;
    uint32_t second, store, pa;
    if (!cpuArm920ExactPeekFetch(cpu, pc + 4, &second, &pa) || (second & 0xfffff000) != 0xe5512000 ||
        !cpuArm920ExactPeekFetch(cpu, pc + 12, &store, &pa) || (store & 0xfffff000) != 0xe5413000)
        return 0;
    const uint32_t left = cursor - (instr & 4095), right = cursor - (second & 4095), dest = cursor - (store & 4095);
    const unsigned count = std::min({clocks / 7, end - cursor, 32 - (left & 31), 32 - (right & 31),
                                     32 - (dest & 31)});
    if (count < 2) return 0;
    const auto* a = cpuPrvArm926LoopDataLine(cpu, left, count, false);
    const auto* b = cpuPrvArm926LoopDataLine(cpu, right, count, false);
    auto* out = cpuPrvArm926LoopDataLine(cpu, dest, count, true);
    if (!a || !b || !out) return 0;
    const uint32_t code[] = {instr, second, 0xe0233002, store, 0xe2811001, 0xe1510000, 0x9afffff8};
    if (!cpuPrvArm926LoopCode(cpu, pc, code)) return 0;

    uint8_t value = 0, rhs = 0;
    for (unsigned i = 0; i < count; ++i) {
        rhs = cpuPrvArm926CachedByte(*b, right + i);
        value = cpuPrvArm926CachedByte(*a, left + i) ^ rhs;
        cpuPrvWriteCachedWord<1>(*out, (dest & 31) + i, &value);
    }
    const uint32_t next = cursor + count, diff = next - end;
    cpu->regs[1] = next;
    cpu->regs[2] = rhs;
    cpu->regs[3] = value;
    cpu->flags = (cpu->flags & 0x0fffffffu) | (diff & ARM_SR_N) | (next == end ? ARM_SR_Z | ARM_SR_C : 0) |
                 (cpuPrvSignedSubtractionOverflows(next, end, diff) ? ARM_SR_V : 0);
    cpu->curInstrPC = pc + 24;
    return count * 7;
}

// Maemo calibrates its delay against a resident jiffies word. The board
// already limits this slice to the next event that can change the word.
static uint32_t cpuPrvArm926JiffyWait(ArmCpu* cpu, uint32_t pc, uint32_t instr, uint32_t clocks) {
    const uint32_t address = cpu->regs[5];
    if (instr != 0xe5953000 || clocks < 6 || (address & 3)) return 0;
    const auto* line = cpuPrvArm926LoopDataLine(cpu, address, 4, false);
    if (!line || line->words[(address & 31) / 4] != cpu->regs[4]) return 0;
    constexpr uint32_t code[] = {0xe5953000, 0xe1540003, 0x0afffffc};
    if (!cpuPrvArm926LoopCode(cpu, pc, code)) return 0;

    cpu->regs[3] = cpu->regs[4];
    cpu->flags = (cpu->flags & 0x0fffffffu) | ARM_SR_Z | ARM_SR_C;
    cpu->curInstrPC = pc + 8;
    return clocks - clocks % 3;
}

struct Arm926LoopCodeProof {
    uint32_t pc = UINT32_MAX;
    uint32_t epoch, permissions, tlbWrites, ttp, pid;
    bool privileged;

    bool current(const ArmCpu* cpu, uint32_t at) const {
        const auto* ic = cpu->ic;
        const auto* mmu = ic->memorySystem.mmu;
        return pc == at && ic->arm920Enabled && !ic->arm920Prefetched && !ic->arm920ContinuationCount &&
               !ic->arm920LeanWord && mmu->transTablPA != MMU_DISABLED_TTP && epoch == ic->epoch && permissions == ic->permGen && tlbWrites == mmu->tlbWrites &&
               ttp == mmu->transTablPA && pid == cpu->pid && privileged == cpu->privileged;
    }

    void remember(const ArmCpu* cpu, uint32_t at) {
        const auto* ic = cpu->ic;
        const auto* mmu = ic->memorySystem.mmu;
        *this = {at, ic->epoch, ic->permGen, mmu->tlbWrites, mmu->transTablPA, cpu->pid, cpu->privileged};
    }
};

// Read whole taken passes of Maemo's erased-block check from the newest D-cache way.
static uint32_t cpuPrvArm926BlankCheckPasses(ArmCpu* cpu, uint32_t pc, uint32_t instr, uint32_t clocks,
                                              Arm926LoopCodeProof* proof) {
    const uint32_t cursor = cpu->regs[1], limit = cpu->regs[5];
    if (instr != 0xe7993001 || clocks < 12 || cursor >= limit) return 0;
    const uint32_t va = cpu->regs[9] + cursor;
    if ((va & 3) || !(*cpu->cp15ControlWord & 4)) return 0;
    const uint32_t mva = cpuPrvMva(cpu, va);
    const auto* cache = cpu->arm920DataCache;
    if (cache->guard.active || !cache->usesLines()) return 0;
    const unsigned set = armCacheSet<true>(mva), offset = mva & 31;
    const unsigned way = cache->recent[set][0] & 3;
    const auto& line = cache->lines[set & 7][armCacheWayBase<true>(set) + way];
    if (!line.valid || line.va != (mva & ~31u)) return 0;
    MMUTranslateResult translation;
    if (!cpuPrvExactTranslate(cpu, mva, translation) || !MMU_TRANSLATE_RESULT_CACHEABLE(translation) ||
        line.bufferable != bool(MMU_TRANSLATE_RESULT_BUFFERABLE(translation)))
        return 0;

    const auto limitPasses = std::min({clocks / 6, (32 - offset) / 4, (limit - cursor - 1) / 4});
    unsigned passes = 0;
    while (passes < limitPasses && line.words[offset / 4 + passes] == UINT32_MAX) ++passes;
    if (passes < 2) return 0;

    // LDR/CMN/BEQ read an erased word, skip the error path and reach ADD/CMP/BLO.
    constexpr unsigned instructionOffsets[] = {0, 4, 8, 40, 44, 48};
    constexpr uint32_t instructionWords[] = {0xe7993001, 0xe3730001, 0x0a000006, 0xe2811004, 0xe1510005, arm926EraseBranch};
    if (!proof || !proof->current(cpu, pc)) {
        for (unsigned i = 0; i < std::size(instructionOffsets); ++i) {
            uint32_t word, pa;
            if (!cpuArm920ExactPeekFetch(cpu, pc + instructionOffsets[i], &word, &pa) || word != instructionWords[i])
                return 0;
        }
        if (proof) proof->remember(cpu, pc);
    }

    const uint32_t next = cursor + passes * 4;
    const uint32_t diff = next - limit;
    cpu->regs[1] = next;
    cpu->regs[3] = UINT32_MAX;
    cpu->flags = (diff & ARM_SR_N) | (cpuPrvSignedSubtractionOverflows(next, limit, diff) ? ARM_SR_V : 0);
    cpu->curInstrPC = pc + instructionOffsets[5];
    return passes * 6;
}

// Cover successive words of an erased block while keeping every real cache fill.
static uint32_t cpuPrvArm926BlankBlock(ArmCpu* cpu, uint32_t pc, uint32_t instr, uint32_t clocks,
                                       Arm926LoopCodeProof& proof, uint32_t& cycleAcc) {
    const uint32_t start = cpu->regs[1], limit = cpu->regs[5], base = cpu->regs[9];
    if (instr != 0xe7993001 || clocks < 12 || start >= limit || ((base + start) & 3)) return 0;
    auto* cache = cpu->arm920DataCache;
    if (!cache->ramSupported || cache->guard.active || !cache->usesLines() || !(*cpu->cp15ControlWord & 4))
        return 0;

#ifdef FROND_DYNARMIC
    if (cpu->jit && (!cache->arm926BoardFast || !cpu->jitLoopOnly || cpu->jitArm926Blocks)) return 0;
#endif
    const auto& ram = cpu->mem->regions[REGION_RAM];
    if (!ram.ub) return 0;
    auto* mmu = cpu->memorySystem.mmu;
    uint32_t cursor = start, charged = 0;
    const uint32_t maxPasses = std::min(clocks / 6, (limit - start - 1) / 4);
    while ((cursor - start) / 4 < maxPasses) {
        const uint32_t mva = cpuPrvMva(cpu, base + cursor);
        const auto& entry = mmu->tlb[mva >> 12];
        if (mmu->transTablPA == MMU_DISABLED_TTP || entry.gen != mmu->gen || !entry.c ||
            !mmuArm926Allows(mmu, entry, cpu->privileged, false))
            break;
        uint8_t* recent;
        unsigned way;
        auto* line = cpuPrvArm926FindLine(cache, mva, recent, way);
        if (line && line->bufferable != bool(entry.b)) break;
        if (!charged && !proof.current(cpu, pc)) {
            constexpr unsigned offsets[] = {0, 4, 8, 40, 44, 48};
            constexpr uint32_t words[] = {0xe7993001, 0xe3730001, 0x0a000006, 0xe2811004, 0xe1510005, arm926EraseBranch};
            for (unsigned i = 0; i < std::size(offsets); ++i) {
                uint32_t word, pa;
                if (!cpuArm920ExactPeekFetch(cpu, pc + offsets[i], &word, &pa) || word != words[i]) return 0;
            }
            proof.remember(cpu, pc);
        }

        if (!line) {
            const auto translation = mmuTlbResult(entry, mva);
            const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation) & ~31u;
            if (pa < ram.pa || uint64_t(pa) + 32 > ram.ub) break;
            const bool roundRobin = *cpu->cp15ControlWord & 0x4000;
            const unsigned set = armCacheSet<true>(mva);
            const unsigned victim = (roundRobin ? cache->victim[set] : (cache->random * 1664525u + 1013904223u) >> 24) & 3;
            const auto& replaced = cache->lines[set & 7][armCacheWayBase<true>(set) + victim];
            if (replaced.valid && replaced.dirty &&
                (replaced.pa < ram.pa || uint64_t(replaced.pa) + 32 > ram.ub))
                break;
            cache->mem = cpu->mem;
            cpu->curInstrPC = pc;
            cpu->regs[REG_NO_PC] = pc + 4;
            cycleAcc += 1;
            uint32_t word;
            const auto read = cache->access<true>(mva, translation, 4, false, &word, true, roundRobin);
            assert(read == Arm920DataResult::ok);
            (void)read;
            if (word != UINT32_MAX || cpu->slowPath) {
                cpu->regs[1] = cursor;
                cpu->regs[3] = word;
                return charged + 1;
            }
            --cycleAcc;
            cpu->regs[REG_NO_PC] = pc;
            line = cpuPrvArm926FindLine(cache, mva, recent, way);
            assert(line);
        }
        const unsigned offset = (mva & 31) / 4;
        const unsigned passes = std::min(8 - offset, maxPasses - (cursor - start) / 4);
        unsigned erased = 0;
        while (erased < passes && line->words[offset + erased] == UINT32_MAX) ++erased;
        if (!erased) break;
        *recent = uint8_t(way);
        cursor += erased * 4;
        charged += erased * 6;
        cycleAcc += erased * 6;
        const uint32_t diff = cursor - limit;
        cpu->flags = (diff & ARM_SR_N) | (cpuPrvSignedSubtractionOverflows(cursor, limit, diff) ? ARM_SR_V : 0);
        if (erased != passes) break;
    }
    if (!charged) return 0;
    cpu->regs[1] = cursor;
    cpu->regs[3] = UINT32_MAX;
    cpu->curInstrPC = pc + 48;
    return charged;
}

#include "arm926_mixed.h"

template <bool arm926, bool thumb = false, bool fast = false, bool observe = true, bool unitCost = false,
          bool mixed = false, bool timedStop = false>
static uint32_t cpuPrvRunExact(ArmCpu *cpu, uint32_t budget, uint32_t count, const uint32_t *stops, uint32_t stopCount,
                               uint32_t rangeStart, uint32_t rangeEnd, ArmExactCheck check, void *context,
                               ArmExactRun *run, uint32_t delayPc = UINT32_MAX, uint32_t blankCheckPc = UINT32_MAX,
                               bool loopFolds = false, Arm926MixedState* mixedState = nullptr) {
    static_assert(!mixed || (arm926 && !thumb && !fast && !observe && unitCost));
    static_assert(observe || !fast || unitCost);
    static_assert(!unitCost || (arm926 && (!observe || fast)));
    static_assert(!timedStop || (arm926 && fast && observe && !unitCost));
    run->count = 0;
    if constexpr (observe) run->stopAfter = false;
    if constexpr (timedStop) run->stretch = 0;
    struct icache *const ic = cpu->ic;
    constexpr auto model = arm926 ? ArmCpuModel::arm926ejs : ArmCpuModel::arm920t;
    if (cpu->model != model || cpu->T != thumb || cpu->leanPage || !budget || !count || ic->arm920Prefetched ||
        cpu->arm920Waiting || cpu->modePace || cpu->nativeCallDepth || cpu->nativePc[0] || cpu->debugStub ||
        (cpu->slowPath & SLOW_PATH_REASON_CP15) || icacheArm920ContinuationPending(ic) ||
        patchDispatchTailpatchPending(cpu->patchDispatch))
        return 0;
#ifdef FROND_DYNARMIC
    if (cpu->jit && !cpu->jitLoopOnly) return 0;
#endif
    uint32_t cycleAcc = 0;
    uint32_t acc = 0;
    CycleProgress progress(cpu, &cycleAcc);
    const uint64_t sequence = cpu->exceptionSequence;
    uint32_t done = 0;
    // Group nearby board stops so sequential fetches usually skip the exact stop list.
    constexpr unsigned stopShift = unitCost && observe ? 9 : 2;
    uint64_t stopMask = 0;
    constexpr unsigned size = thumb ? 2 : 4;
    uint32_t lineVa = 0, lineEpoch = 0, lineTlb = 0;
    bool linePrivileged = false;
    Arm926LoopCodeProof blankProof{};
    icache::Arm920Line* recentLine = nullptr;
    const auto* mmu = ic->memorySystem.mmu;
    const uint32_t stopPc = timedStop ? stops[0] : 0;
    if constexpr (arm926 && observe && !timedStop) {
        for (uint32_t i = 0; i < stopCount; ++i) stopMask |= uint64_t(1) << ((stops[i] >> stopShift) & 63);
    }
    constexpr uint32_t jitMinLength = 6;
#ifdef FROND_DYNARMIC
    const bool jitOn = fast && cpu->jitLoopOnly && !ic->costOn && !cpu->costMemory;
#else
    constexpr bool jitOn = false;
#endif
    while (acc < budget && ((unitCost && !observe) || done < count)) {
        const uint32_t pc = cpu->regs[REG_NO_PC];
        if constexpr (timedStop) {
            if (pc == stopPc) break;
        } else if constexpr (observe) {
            if constexpr (arm926) {
                if (pc >= rangeStart && pc < rangeEnd) break;
            }
            if (!arm926 || ((stopMask >> ((pc >> stopShift) & 63)) & 1)) {
                bool stop = false;
                for (uint32_t i = 0; i < stopCount; ++i) stop |= stops[i] == pc;
                if (stop) break;
            }
        }
        uint32_t instr, decoded;
        icache::Arm920Line *line = nullptr;
        [[maybe_unused]] bool openedLine = false;
        [[maybe_unused]] bool heldFetch = false;
        if constexpr (arm926) {
            // A decoded slot on the same line needs no new lookup while the cache, TLB and privilege still agree.
            if (recentLine && (pc & ~(32u - size)) == lineVa && lineEpoch == ic->epoch &&
                lineTlb == mmu->tlbWrites && linePrivileged == cpu->privileged &&
                cpuPrvArmCacheSlot<thumb, unitCost>(ic, *recentLine, pc, instr, decoded)) {
                line = recentLine;
            } else {
                if (!cpuPrvArm920FetchHit<true, thumb, unitCost>(cpu, ic, pc, instr, decoded, &line)) {
                    if constexpr (!unitCost && !timedStop) break;
                    if (!icacheArm926FetchHeld(ic, pc, thumb, cpu->privileged, &instr, &decoded, &line,
                                              unitCost && observe)) break;
                    if constexpr (timedStop) {
                        // Exact runs this instruction on its own and starts a new run after it.
                        heldFetch = true;
                        run->stretch = acc;
                    }
                }
                openedLine = true;
                recentLine = line;
                lineVa = pc & ~31u;
                lineEpoch = ic->epoch;
                lineTlb = mmu->tlbWrites;
                linePrivileged = cpu->privileged;
#ifdef FROND_DYNARMIC
                if constexpr (mixed) {
                    constexpr unsigned minimumRun = 24;
                    constexpr unsigned probeWords = 3;
                    const unsigned slot = (pc & 31) / 4;
                    const unsigned left = budget - acc;
                    if (left >= minimumRun && slot + probeWords <= 8 && !cpu->jitHint.pending && !cpu->codeHookCount) {
                        const uint32_t key = pc >> 2;
                        auto& entry = mixedState->entries[(key ^ (key >> 12)) & 1023];
                        const uint32_t word = line->words[slot];
                        if (entry.pc != pc || entry.word != word) entry = {pc, word, 0};

                        if (entry.skip) {
                            --entry.skip;
                        } else if (const bool cacheRuns = cpuArm926JitCacheRuns();
                                   cpuArm926JitBlockWord(word, cacheRuns) &&
                                   cpuArm926JitBlockWord(line->words[slot + 1], cacheRuns) &&
                                   cpuArm926JitBlockWord(line->words[slot + 2], cacheRuns)) {
                            ++mixedState->attempts;
                            const auto clocks = cpuArm926RunOpenedBlocks(cpu, left);
                            if (clocks < minimumRun) entry.skip = 15;
                            if (clocks) {
                                mixedState->translated += clocks;
                                cycleAcc = acc += clocks;
                                done += clocks;
                                recentLine = nullptr;
                                if (cpu->slowPath || cpu->T || cpu->exceptionSequence != sequence) break;
                                continue;
                            }
                        } else {
                            entry.skip = 15;
                        }
                    }
                }
#endif
                if constexpr (unitCost && !thumb && !fast) {
                    const unsigned slot = (pc & 31) / 4;
                    const unsigned ready = (line->armDecoded & line->armNote[2]) >> slot;
                    const unsigned length = std::min(unsigned(__builtin_ctz(~ready)), budget - acc);
                    if (length >= 2 && !cpu->jitHint.pending && !cpu->codeHookCount) {
                        if (!done)
                            cpuClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                                      SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
                        if (cpuPrvArm926ExecuteResident(cpu, *line, pc, length, acc, done, cycleAcc)) break;
                        continue;
                    }
                }
            }
        } else if (!cpuPrvArm920FetchHit(cpu, ic, pc, instr, decoded, &line) &&
                   !icacheArm920FetchHeld(ic, pc, cpu->privileged, &instr, &decoded, &line)) {
            break;
        }
#ifdef FROND_DYNARMIC
        if constexpr (fast) {
            const auto left = std::min(budget - acc, count - done);
            bool fits = (pc & 31) + jitMinLength * size <= 32;
            if constexpr (unitCost && observe && !thumb) {
                // Every six-word ARM run includes slots 2 to 5. jitArm926Plain rejects bits 27 or 26.
                static_assert(jitMinLength == 6);
                const auto middle = line->words[2] | line->words[3] | line->words[4] | line->words[5];
                fits = unlikely(fits && !(middle & 0x0c000000));
            }
            if (fits && jitOn && left >= jitMinLength && !cpu->jitHint.pending) {
                const auto length = cpuPrvArm926JitLength<thumb>(*line, pc);
                // Dynarmic may finish a whole block at a deadline. Admit only
                // complete straight-line runs that fit before every boundary.
                if (length >= jitMinLength && length <= left) {
                    const auto end = uint64_t(pc) + length * size;
                    bool blocked;
                    if constexpr (timedStop) {
                        blocked = pc <= stopPc && stopPc < end;
                    } else {
                        blocked = rangeStart < rangeEnd && pc < rangeEnd && rangeStart < end;
                        for (uint32_t i = 0; i < stopCount; ++i) blocked |= pc <= stops[i] && stops[i] < end;
                    }
                    if (!blocked && !thumb) {
                        for (uint64_t at = pc; at < end && !blocked; at += size) {
                            const unsigned slot = (at & 31) / size;
                            const uint8_t bit = uint8_t(1u << slot);
                            blocked = !(line->armNote[2] & bit) && !check(context, line->words[slot], line->armNote, bit);
                        }
                    }
                    if (!blocked) {
                        if (!done)
                            cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                                      SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
                        const uint32_t before = cpuPrvMaterializeCPSR(cpu);
                        uint32_t cpsr = before;
                        const auto clocks = jitArm926Run(cpu->jit, cpu->regs, cpsr, length, pc & ~31u, line->words);
                        if (clocks) {
                            cpu->flags = cpsr & 0xf0000000u;
                            cpu->Q = (cpsr & ARM_SR_Q) != 0;
                            cpu->curInstrPC = pc + (clocks - 1) * size;
                            if constexpr (observe) {
                                if constexpr (!timedStop) {
                                    run->pc = cpu->curInstrPC;
                                    const uint32_t word = line->words[(run->pc & 31) / 4];
                                    run->instr = thumb ? uint16_t(word >> ((run->pc & 2) * 8)) : word;
                                    run->flags = before;
                                }
                                run->accBefore = acc + clocks - 1;
                            }
                            if constexpr (timedStop) {
                                if (heldFetch) run->stretch = acc + 1;
                            }
                            cycleAcc = acc += clocks;
                            done += clocks;
                            if constexpr (observe && !timedStop) run->count = done;
                            continue;
                        }
                    }
                }
            }
        }
#endif
        if constexpr (unitCost && fast && !thumb && !observe) {
            // A resident span must not pass a slot that can start the existing six-instruction JIT run.
            constexpr unsigned firstShortSlot = 32 / size - jitMinLength + 1;
            const unsigned slot = (pc & 31) / size;
            const uint32_t left = budget - acc;
            // The current JIT attempt declined. Only later slots with a complete
            // six-word run need their own dispatch before the next line.
            const unsigned bits = line->arm926JitSlots;
            constexpr unsigned runMask = (1u << jitMinLength) - 1;
            static_assert(firstShortSlot == 3);
            const bool laterJit = jitOn && left > jitMinLength &&
                ((slot == 0 && ((bits >> 1) & runMask) == runMask) ||
                 (slot < 2 && left >= jitMinLength + 2 - slot && ((bits >> 2) & runMask) == runMask));
            if ((openedLine || slot == firstShortSlot) && !laterJit) {
                const unsigned ready = (line->armDecoded & line->armNote[2]) >> slot;
                const unsigned length = std::min(unsigned(__builtin_ctz(~ready)), left);
                if (length >= 2 && !cpu->jitHint.pending && !cpu->codeHookCount) {
                    if (!done)
                        cpuClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                                  SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
                    if (cpuPrvArm926ExecuteResident<true>(cpu, *line, pc, length, acc, done, cycleAcc, budget)) break;
                    recentLine = nullptr;
                    continue;
                }
            }
        }
        if constexpr (thumb) {
            const auto half = uint16_t(line->words[(pc & 31) / 4] >> ((pc & 2) * 8));
            if ((half & 0xff00) == 0xdf00) break;  // SWI runs in the single step path.
        } else {
            const uint8_t bit = uint8_t(1u << ((pc & 31) / 4));
            if (!(line->armNote[2] & bit)) {
                if (!check(context, instr, line->armNote, bit)) {
                    if constexpr (!timedStop) break;
                    // MSR CPSR stays in the run. Exact steps it alone and starts a new run after it.
                    const bool msrCpsr = (instr & 0x0ff0fff0) == 0x0120f000 || (instr & 0x0ff0f000) == 0x0320f000;
                    if (instr >> 28 == 15 || !msrCpsr) break;
                    heldFetch = true;
                }
                if constexpr (arm926 && (!observe || fast) && !timedStop) {
                    const bool delay = pc == delayPc;
                    const bool blank = pc == blankCheckPc;
                    const bool canFold = loopFolds && !cpu->costMemory && !cpu->codeHookCount &&
                                         (!fast || (unitCost && cpu->arm920DataCache->arm926BoardFast));
                    const bool ecc = canFold && pc >= 0xc015c7c0 && pc <= 0xc015c8e0 &&
                        (pc == 0xc015c7c0 || pc == 0xc015c7e4 || pc == 0xc015c808 || pc == 0xc015c82c ||
                         pc == 0xc015c850 || pc == 0xc015c874 || pc == 0xc015c898 || pc == 0xc015c8bc ||
                         pc == 0xc015c8e0);
                    const bool jiffyWait = canFold && (pc == 0xc001f7b8 || pc == 0xc001f810);
                    if (delay || blank || ecc || jiffyWait) {
                        // Recheck only the recognised loop head each time it is reached.
                        line->armNote[2] &= uint8_t(~bit);
                        if (!ic->costOn && !cpu->jitHint.pending &&
                            (!observe || (!stopCount && rangeStart == rangeEnd && !run->stopAfter))) {
                            const uint32_t left = unitCost ? budget - acc : std::min(budget - acc, count - done);
                            uint32_t passed;
                            if (delay) {
                                passed = cpuPrvArm926DelayPasses(cpu, *line, pc, instr, left);
                            } else if (blank) {
                                if (canFold && cpu->arm920DataCache->arm926ResidentRead && (done || !cpu->slowPath))
                                    passed = cpuPrvArm926BlankBlock(cpu, pc, instr, left, blankProof, cycleAcc);
                                else
                                    passed = cpuPrvArm926BlankCheckPasses(cpu, pc, instr, left,
                                                                        canFold ? &blankProof : nullptr);
                            } else if (jiffyWait) {
                                passed = cpuPrvArm926JiffyWait(cpu, pc, instr, left);
                            } else {
                                passed = pc < 0xc015c898 ? cpuPrvArm926EccUnpack(cpu, pc, instr, left)
                                                         : cpuPrvArm926EccXor(cpu, pc, instr, left);
                            }
                            if (passed) {
                                if (!done)
                                    cpuClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE |
                                                              SLOW_PATH_REASON_RESCHEDULE |
                                                              SLOW_PATH_REASON_PACE_SYSCALL_BREAK |
                                                              SLOW_PATH_REASON_INJECTED_CALL_DONE);
                                cycleAcc = acc += passed;
                                done += passed;
                                if constexpr (observe) {
                                    run->pc = cpu->curInstrPC;
                                    run->instr = delay ? arm926DelayBranch : arm926EraseBranch;
                                    run->flags = cpuPrvMaterializeCPSR(cpu);
                                    run->accBefore = acc - 1;
                                    run->count = done;
                                }
                                if (canFold && cpu->slowPath) break;
                                continue;
                            }
                        }
                    }
                }
            }
        }
        if (!done)
            cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                      SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE);
        if constexpr (observe) {
            if constexpr (!timedStop) {
                run->pc = pc;
                run->instr = instr;
                if constexpr (arm926)
                    run->flags = cpu->flags | (cpu->Q ? ARM_SR_Q : 0) | (cpu->I ? ARM_SR_I : 0) |
                                 (cpu->F ? ARM_SR_F : 0) | (thumb ? ARM_SR_T : 0) | cpu->M;
                else
                    run->flags = cpu->flags;
            }
            run->accBefore = acc;
        }
        cpu->curInstrPC = pc;
        if constexpr (unitCost) ++acc;
        else acc += cpuPrvSlotCharge(cpu, ic->lastCost);
        cycleAcc = acc;
        cpu->regs[REG_NO_PC] = pc + size;
        cpuPrvDecompressExecFn(decoded)(cpu, instr);
        cpuPrvTakeCharge(cpu, acc, cycleAcc);
        ++done;
        if constexpr (observe && !timedStop) run->count = done;
        if constexpr (timedStop) {
            if (heldFetch) run->stretch = acc;
        }
        if (cpu->slowPath || (observe && run->stopAfter) || cpu->T != thumb || cpu->exceptionSequence != sequence) break;
    }
    if constexpr (!observe || timedStop) run->count = done;
    // As cpuPrvEndBatch.
    acc += cpu->jitHint.pending;
    cpu->jitHint.pending = 0;
    cpu->costClock += acc;
    return acc;
}

static FORCE_INLINE bool cpuPrvExactStopAt(const struct ArmCpu *cpu, uint32_t pc) {
    for (uint32_t i = 0; i < cpu->exactStopCount; ++i)
        if (cpu->exactStops[i] == pc) return true;
    return false;
}


static bool cpuPrvSa1100SweepHead(uint32_t pc) {
    switch (pc) {
        case 0x5000c3fc:  // Series 7
        case 0x5000e3fc:  // netBook boot flash
        case 0x5000d884:  // netBook OS in DRAM
        case 0x5000dec8:  // netPad
            return true;
        default:
            return false;
    }
}

constexpr uint32_t sa1100SectorCopyHead = 0x5005c144;

// Keep the real load so fills, dirty writeback and bus costs still occur.
static bool cpuPrvSa1100Sweep(ArmCpu* cpu, uint32_t head, uint32_t cycles, uint32_t& acc, uint32_t& shown) {
    static const bool enabled = [] {
        const char* value = std::getenv("FROND_POLL_SKIP");
        return !value || std::strcmp(value, "0");
    }();
    if (!enabled && head != 0x5000c3fc) return false;
    const uint32_t basePa = head == 0x5000d884 ? 0xc8000000 : 0;
    constexpr uint32_t code[] = {0xe4902020, 0xe1310000, 0x1afffffc};
    auto* cache = cpu->arm920DataCache;
    const auto control = *cpu->cp15ControlWord;
    if (cpu->regs[REG_NO_PC] != head || !cpuPrvJitBlocks(cpu) || cpu->nativeCallDepth || cpu->exactStopCount ||
        cpu->sa1100ReadBufferActive || cpu->leanRun || !cache->sa1100BurstZeroBank ||
        cache->guard.active || !cache->usesLines() || !(control & 4))
        return false;
    uint16_t charge[3];
    for (unsigned i = 0; i < 3; ++i) {
        uint32_t word, pa;
        const uint32_t pc = head + 4 * i;
        if (!cpuArm920ExactPeekFetch(cpu, pc, &word, &pa) || pa != basePa + (pc - 0x50000000) || word != code[i]) return false;
        charge[i] = icacheCostOf(cpu->ic, word, false);
    }
    uint32_t* regs = cpu->regs;
    const auto* mmu = cpu->memorySystem.mmu;
    const auto currentTlb = mmu->tlbWrites;
    const uint32_t end = regs[1];
    if ((regs[0] & 31) || end <= regs[0] || end - regs[0] > 8192 || (end & 31)) return false;

    bool ran = false;
    uint32_t verifiedSubpage = UINT32_MAX;
    MMUTranslateResult translation = 0;
    cache->mem = cpu->mem;
    do {
        const uint32_t address = regs[0], mva = cpuPrvMva(cpu, address);
        if (verifiedSubpage != mva >> 10) {
            if (!cpuPrvExactTranslate(cpu, mva, translation) || !MMU_TRANSLATE_RESULT_CACHEABLE(translation) ||
                MMU_TRANSLATE_RESULT_PA(translation) < 0xe0000000 || MMU_TRANSLATE_RESULT_PA(translation) >= 0xe8000000)
                break;
            verifiedSubpage = mva >> 10;
        }
        ran = true;
        cpu->curInstrPC = head;
        regs[15] = head + 4;
        shown = acc += cpuPrvSlotCharge(cpu, charge[0]);
        uint32_t data;
        // The cache still performs each fill and dirty writeback within the live translation.
        translation = (translation & ~1023ull) | (mva & 1023);
        if (!cache->readRecent<4>(mva, translation, &data)) {
            const auto outcome = cache->accessSa1100Word<false>(mva, translation, &data, true, control & 8);
            if (outcome != Arm920DataResult::ok &&
                (outcome == Arm920DataResult::unsupported ||
                 !memAccessRamInline<4, false>(cpu->mem, MMU_TRANSLATE_RESULT_PA(translation), &data))) {
                const uint_fast8_t fsr = outcome == Arm920DataResult::unsupported ? 0 : 10;
                cpuPrvHandleMemErr<ARM_MEMORY_SYSTEM_ARM920T>(cpu, address, false, false, fsr);
                cpuPrvTakeCharge(cpu, acc, shown);
                break;
            }
        }
        regs[2] = data;
        regs[0] += 32;
        cpuPrvTakeCharge(cpu, acc, shown);
        if (cpu->slowPath || acc >= cycles || currentTlb != mmu->tlbWrites) break;
        cpu->curInstrPC = head + 4;
        regs[15] = head + 8;
        shown = acc += cpuPrvSlotCharge(cpu, charge[1]);
        const uint32_t result = regs[1] ^ regs[0];
        cpu->flags = (cpu->flags & ~(ARM_SR_N | ARM_SR_Z)) | (result & ARM_SR_N) | (result ? 0 : ARM_SR_Z);
        if (acc >= cycles) break;
        cpu->curInstrPC = head + 8;
        shown = acc += cpuPrvSlotCharge(cpu, charge[2]);
        regs[15] = result ? head : head + 12;
    } while (regs[15] == head && acc < cycles);
    return ran;
}

// CMP r5,r2 in the netBook loader's CF loop.
static bool cpuPrvSa1100CopyContinues(ArmCpu* cpu) {
    const uint32_t cursor = cpu->regs[5], limit = cpu->regs[2];
    const uint32_t result = cursor - limit;
    const bool carry = cursor >= limit;
    cpu->flags = (cpu->flags & ~(ARM_SR_N | ARM_SR_Z | ARM_SR_C | ARM_SR_V)) |
                 (result & ARM_SR_N) | (!result ? ARM_SR_Z : 0) | (carry ? ARM_SR_C : 0) |
                 (cpuPrvSignedSubtractionOverflows(cursor, limit, result) ? ARM_SR_V : 0);
    return !carry;
}

// The ATA cursor and the cached destination can move together inside a sector and a cache line.
// A cached store has no bus charge. The read costs one bus access after an already drained buffer.
static bool cpuPrvSa1100SectorBurst(ArmCpu* cpu, const uint16_t* charges, uint32_t cycles,
                                    uint32_t& acc, uint32_t& shown) {
    const uint64_t now = cpu->costClock + acc;
    if (cpu->sa1100FullClock != cpu->sa1100ClockSwitch || cpu->sa1100WriteBuffer.drainedAt(now) != now)
        return false;

    const uint32_t va = cpu->regs[5], mva = cpuPrvMva(cpu, va);
    const auto* cache = cpu->arm920DataCache;
    const unsigned segment = (mva >> 5) & 7, offset = mva & 31;
    const unsigned way = cache->recent[segment][0] & 63;
    auto& line = cpu->arm920DataCache->lines[segment][way];
    if (cache->guard.active || cache->check || !cache->usesLines() || way >= 32 ||
        !line.valid || line.va != (mva & ~31u) || !cpuPrvSa1100DirectRamLine(cpu, line.pa))
        return false;
    auto* mmu = cpu->memorySystem.mmu;
    if (!mmuTlbLive(mmu, mva)) return false;
    const auto translation = mmuTranslateCached<true, true>(mmu, mva, cpu->privileged);
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation);
    if (!MMU_TRANSLATE_RESULT_OK(translation) || !MMU_TRANSLATE_RESULT_CACHEABLE(translation) ||
        line.bufferable != bool(MMU_TRANSLATE_RESULT_BUFFERABLE(translation)) || pa != line.pa + offset ||
        cpuPrvArm920CodePage(cpu, pa))
        return false;

    uint32_t pass = cpuSa1100FetchClocks(cpu);
    const uint32_t scale = cpuSa1100JitIssueScale(cpu);
    for (unsigned i = 0; i < 7; ++i) pass += scale * (charges[i] & 0xffu);
    // Keep the last ARM pass and the last ATA halfword on the ordinary path.
    unsigned count = std::min({(32 - offset) / 2, (cpu->regs[2] - va - 1) / 2, (cycles - acc) / pass});
    if (count < 2) return false;
    uint16_t data[16];
    count = cpu->sa1100ReadCf(cpu->sa1100CfContext, data, count);
    if (!count) return false;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned at = offset + i * 2, shift = (at & 2) * 8;
        auto& word = line.words[at / 4];
        word = (word & ~(0xffffu << shift)) | (uint32_t(data[i]) << shift);
    }
    line.dirty |= uint8_t((1u << (offset / 16)) | (1u << ((offset + count * 2 - 1) / 16)));
    cpu->regs[3] = 0xffffff00u | (data[count - 1] >> 8);
    cpu->regs[5] += count * 2;
    cpuPrvSa1100CopyContinues(cpu);
    cpu->curInstrPC = sa1100SectorCopyHead + 24;
    shown = acc += count * pass;
    return true;
}

// Run the netBook loader's cached CF data loop, falling back to timed reads and stores
// at buffer boundaries or if a burst cannot prove its cache, bus and event state.
static bool cpuPrvSa1100SectorCopy(ArmCpu* cpu, uint32_t cycles, uint32_t& acc, uint32_t& shown) {
    if (!cpu->sa1100ReadCf || cpu->exactStopCount || cpu->sa1100ReadBufferActive || cpu->leanRun ||
        cpu->regs[5] >= cpu->regs[2] || cpu->regs[2] - cpu->regs[5] > 512 ||
        (cpu->regs[5] & 1) || !cpuSa1100PeekUncachedWord(cpu, cpu->regs[0], 0x30000000))
        return false;

    constexpr uint32_t head = sa1100SectorCopyHead;
    constexpr uint32_t code[] = {0xe5903000, 0xe5c53000, 0xe1a03443, 0xe5c53001,
                                 0xe2855002, 0xe1550002, 0x3afffff8};
    uint16_t charges[std::size(code)];
    for (unsigned slot = 0; slot < std::size(code); ++slot) {
        uint32_t word, pa;
        const uint32_t address = head + 4 * slot;
        if (!cpuArm920ExactPeekFetch(cpu, address, &word, &pa) ||
            pa != address - 0x50000000 || word != code[slot])
            return false;
        charges[slot] = icacheCostOf(cpu->ic, word, false);
    }
    const uint32_t epoch = cpu->ic->epoch;
    const auto* mmu = cpu->memorySystem.mmu;
    const auto tlbWrites = mmu->tlbWrites;
    uint32_t* const regs = cpu->regs;
    const auto issue = [&](unsigned slot) {
        cpu->curInstrPC = head + 4 * slot;
        regs[REG_NO_PC] = cpu->curInstrPC + 4;
        shown = acc += cpuPrvSlotCharge<true>(cpu, charges[slot]);
    };
    const auto ready = [&] {
        cpuPrvTakeCharge(cpu, acc, shown);
        return regs[REG_NO_PC] == cpu->curInstrPC + 4 && !cpu->slowPath && acc < cycles &&
               cpu->ic->epoch == epoch && mmu->tlbWrites == tlbWrites;
    };
    do {
        if (cpuPrvSa1100SectorBurst(cpu, charges, cycles, acc, shown)) continue;
        issue(0);
        execFn_memop_load_store_2<ARM_MEMORY_SYSTEM_ARM920T, false, ARM_MODE_2_LOAD | ARM_MODE_2_WORD,
                                   false, false, true, false, true, false>(cpu, code[0]);
        if (!ready()) break;
        issue(1);
        execFn_memop_load_store_2<ARM_MEMORY_SYSTEM_ARM920T, false, 0,
                                   false, false, true, false, true, false>(cpu, code[1]);
        if (!ready()) break;
        issue(2);
        regs[3] = uint32_t(int32_t(regs[3]) >> 8);
        if (acc >= cycles) break;
        issue(3);
        execFn_memop_load_store_2<ARM_MEMORY_SYSTEM_ARM920T, false, 0,
                                   false, false, true, false, true, false>(cpu, code[3]);
        if (!ready()) break;
        issue(4);
        regs[5] += 2;
        if (acc >= cycles) break;
        issue(5);
        const bool continues = cpuPrvSa1100CopyContinues(cpu);
        if (acc >= cycles) break;
        issue(6);
        if (!continues) break;
        regs[REG_NO_PC] = head;
    } while (acc < cycles);
    return true;
}

// Before the switch to 32-bit space, the Newton reset stub uses only these forms.
static FORCE_INLINE bool cpuPrvArm610Bootstrap(const ArmCpu* cpu, uint32_t instr) {
    if (likely((*cpu->cp15ControlWord & 0x30) == 0x30) || cpu->model != ArmCpuModel::arm610) return true;
    const bool branch = (instr & 0xff000000) == 0xea000000;
    const bool mov = (instr & 0xffff0000) == 0xe3a00000 && (instr >> 12 & 15) != 15;
    const bool control = (instr & 0xffff0ff0) == 0xee010f10 && (instr >> 12 & 15) != 15 &&
                         (cpu->regs[instr >> 12 & 15] & 0x30) == 0x30;
    return branch || mov || control;
}

// True if the instruction at curInstrPC was a call to the guest tools, which then took its place.
template <bool observed>
static FORCE_INLINE bool cpuPrvObservedCall(struct ArmCpu *cpu, bool thumb) {
    if constexpr (!observed) return false;
    else return unlikely(cpu->regs[0] == armChannelMagic) && cpu->observer->channel && cpu->observer->call(cpu->curInstrPC, thumb);
}

// Whether the condition of an instruction with this slot cost holds.
static inline bool cpuPrvSlotPasses(const struct ArmCpu *cpu, uint32_t slot) {
    const uint32_t cond = slot >> 8;
    return cond == 14 || !table_conditions[((cpu->flags & 0xf0000000UL) >> 24) | cond];
}

// cpuCycleArm and cpuCycleThumb without a debugger, injected call or native PC break.
// After a fetch from a valid icache line it runs on through that line for as long as
// each instruction leaves the PC at the next one, the epoch holds and the next slot is
// decoded. Per instruction it keeps the general loop's order: curInstrPC and the cycle
// count, then the PC, the execFn and the slow path check.
// ARMv4T uses its own fetch paths, including the ARM710A Fast ROM shortcut.
// observed is the guest tools' copy (cpu_observer.h). It only looks: every instruction does and costs the same.
template <int memorySystemKind, int size, bool fastRom = false, bool strongArm = false, bool follow = false, bool oneClock = false,
          bool observed = false>
ATTR_EMCC_NOINLINE static uint32_t cpuCycleLine(struct ArmCpu *cpu, uint32_t cycles) {
    ArmObserver *const observer = observed ? cpu->observer : nullptr;
    // The ARM925T keeps its code in ic->cache, as the MMU cores do.
    constexpr bool alwaysFetch = (armKindIsV4T(memorySystemKind) && memorySystemKind != ARM_MEMORY_SYSTEM_ARM925T) ||
                                 armKindIsArm926(memorySystemKind);
    uint32_t cycleAcc = 0;
    uint32_t acc = 0;
    CycleProgress progress(cpu, &cycleAcc);
    struct icache *const ic = cpu->ic;
    constexpr uint32_t kind = size == 4 ? DECODED_BITS_ARM : DECODED_BITS_THUMB;
    constexpr uint32_t lineSize = 1u << CACHE_LINE_WIDTH_BITS;

    uint32_t crcDecode = 0;
    if constexpr (armKindIsArm1136(memorySystemKind) && size == 4 && oneClock) {
        static const auto decode = cpuPrvCompressExecFn(
            cpuPrvDecoderArm<memorySystemKind, false>(arm1136CrcWords.front()));
        crcDecode = (decode << DECODED_BITS_SHIFT) | DECODED_BITS_ARM;
    }

    while (acc < cycles) {
        uint32_t pc = cpu->regs[REG_NO_PC];
        if constexpr (armKindIsArm920(memorySystemKind))
            if (unlikely(cpu->exactStopCount) && acc && cpuPrvExactStopAt(cpu, pc)) break;
        cpu->curInstrPC = pc;
        if constexpr (observed)
            if (observer->steps) observer->begin(pc, size == 2);
        if constexpr (strongArm) {
            if constexpr (follow) {
                if ((pc == sa1100SectorCopyHead && cpuPrvSa1100SectorCopy(cpu, cycles, acc, cycleAcc)) ||
                    (cpuPrvSa1100SweepHead(pc) && cpuPrvSa1100Sweep(cpu, pc, cycles, acc, cycleAcc))) {
                    if (cpu->slowPath) break;
                    continue;
                }
            }
        }

        const uint32_t mva = cpuPrvXscaleMva(cpu, pc);
        const struct icacheline *line = ic->cache + calculateIndex(mva);
        uint32_t offset = calculateLineIndex(mva);
        // StrongARM Exact keeps decoded instructions on the live hardware cache line.
        const bool hardwareCacheOnly = strongArm && cpu->sa1100ExactBlocks;
        uint32_t cached = hardwareCacheOnly ? 0 : line->decoded[offset >> 1];
        if (unlikely(alwaysFetch || hardwareCacheOnly || (pc & (size - 1)) || line->revision != ic->revision ||
                     line->tag != calculateTag(mva) || (cached & DECODED_BITS) != kind ||
                     line->fetchKey != icacheFetchKey(ic, cpu->privileged))) {
            uint32_t instr = 0, decoded = 0;
            if constexpr (armKindIsArm926(memorySystemKind) || (armKindIsArm920(memorySystemKind) && size == 4)) {
                icache::Arm920Line *hitLine = nullptr;
                if (cpuPrvArm920FetchHit<armKindIsArm926(memorySystemKind), size == 2>(cpu, ic, pc, instr, decoded, strongArm ? &hitLine : nullptr)) {
                    if constexpr (strongArm) {
                        // Keep a decoded line only while the fetch address, permissions and cache stay the same.
                        if (hitLine && !cpu->exactStopCount && (follow || (pc & 31) != 28)) {
                            const auto* mmu = ic->memorySystem.mmu;
                            const auto tlbWrites = mmu->tlbWrites;
                            const auto epoch = ic->epoch;
                            const auto pid = cpu->pid;
                            const bool privileged = cpu->privileged;
                            unsigned slot = (pc & 31) / 4;
                            for (;;) {
                                acc += cpuPrvSlotCharge<strongArm>(cpu, hitLine->armCost[slot]);
                                cycleAcc = acc;
                                cpu->regs[REG_NO_PC] = pc + 4;
                                cpuPrvDecompressExecFn(hitLine->armExec[slot])(cpu, hitLine->words[slot]);
                                cpuPrvTakeCharge(cpu, acc, cycleAcc);
                                if (cpu->slowPath) return acc;

                                const uint32_t nextPc = cpu->regs[REG_NO_PC];
                                const bool boundary = nextPc != pc + 4 || ++slot == 8;
                                if (boundary && !follow) break;
                                if (acc >= cycles || ic->epoch != epoch || mmu->tlbWrites != tlbWrites ||
                                    cpu->pid != pid || cpu->privileged != privileged || ic->arm920Prefetched ||
                                    ic->arm920ContinuationCount)
                                    break;
                                if (boundary) {
                                    if ((nextPc & 3) || ((nextPc ^ pc) >> 12) ||
                                        (nextPc != pc + 4 && (nextPc == sa1100SectorCopyHead || cpuPrvSa1100SweepHead(nextPc))))
                                        break;
                                    if ((nextPc ^ pc) >> 5) {
                                        // The current translation is still live within this page.
                                        const uint32_t base = cpuPrvMva(cpu, nextPc) & ~31u;
                                        const unsigned segment = (base >> 5) & 7;
                                        unsigned way = ic->arm920Recent[segment] & 63;
                                        if (ic->arm920Tags[segment][way] != base) {
                                            way = ic->arm920Hint[(base >> 5) & 2047] & 63;
                                            if (ic->arm920Tags[segment][way] != base) break;
                                            ic->arm920Recent[segment] = uint8_t(way);
                                        }
                                        hitLine = &ic->arm920Lines[segment][way];
                                    }
                                    slot = (nextPc & 31) / 4;
                                }
                                if (!(hitLine->armDecoded & (1u << slot))) break;
                                pc = nextPc;
                                cpu->curInstrPC = pc;
                            }
                            continue;
                        }
                    }
                    acc += cpuPrvSlotCharge<strongArm>(cpu, ic->lastCost);
                    cycleAcc = acc;
                    cpu->regs[REG_NO_PC] = pc + size;
                    if (!glesHleInterpret(cpu, acc, cycleAcc)) cpuPrvDecompressExecFn(decoded)(cpu, instr);
                    cpuPrvTakeCharge(cpu, acc, cycleAcc);
                    if (cpu->slowPath) break;
                    continue;
                }
            }
            uint_fast8_t fsr;
            // A fetch sees the first clock of its instruction; a failed one costs just that.
            acc += 1;
            cycleAcc = acc;
            const bool fetched = fastRom ? cpuPrvArm710FetchRom(cpu, pc, cycleAcc, &fsr, instr, decoded)
                                         : icacheFetch<memorySystemKind, size, false>(ic, mva, cpu->privileged,
                                                                                       &fsr, instr, decoded);
            if (!fetched) {
                cpuPrvHandleMemErr<memorySystemKind>(cpu, pc, false, true, fsr);
                if constexpr (observed) observer->end(1, ArmObserver::End::fetchFailed);
                return acc;
            }
            const uint32_t issue = cpuPrvSlotCharge<strongArm>(cpu, ic->lastCost);
            auto how = ArmObserver::End::ran;
            if constexpr (observed)
                if (!cpuPrvSlotPasses(cpu, ic->lastCost)) how = ArmObserver::End::skipped;
            acc += issue - 1;
            cycleAcc = acc;
            cpu->regs[REG_NO_PC] = pc + size;
            if (cpuPrvObservedCall<observed>(cpu, size == 2)) {
                // The channel took its place.
            } else if (armKindIsArm710(memorySystemKind) && size == 4 && !cpuPrvArm610Bootstrap(cpu, instr))
                execFn_invalid<memorySystemKind, false>(cpu, instr);
            else if (!glesHleInterpret(cpu, acc, cycleAcc))
                cpuPrvDecompressExecFn(decoded)(cpu, instr);
            else
                how = ArmObserver::End::hosted;
            cpuPrvTakeCharge(cpu, acc, cycleAcc);
            if constexpr (observed) observer->end(issue, how);
            if (cpu->slowPath) break;
            continue;
        }

        if constexpr (armKindIsArm1136(memorySystemKind) && size == 4 && oneClock) {
            if (cached == crcDecode && pc == mva && cycles - acc >= arm1136CrcWords.size()) {
                uint32_t instruction;
                std::memcpy(&instruction, line->data + offset, sizeof(instruction));
                if (instruction == arm1136CrcWords.front() &&
                    !patchDispatchTailpatchPending(cpu->patchDispatch)) {
                    auto cpsr = cpuPrvMaterializeCPSR(cpu);
                    if (const auto ran = cpuArm1136Crc(cpu, cpu->regs, cpsr, cycles - acc)) {
                        cpu->flags = cpsr & 0xf0000000u;
                        cpu->curInstrPC = pc + (arm1136CrcWords.size() - 1) * 4;
                        acc += ran;
                        cycleAcc = acc;
                        continue;
                    }
                }
            }
        }

        const uint32_t epoch = ic->epoch;
        for (;;) {
            uint32_t instr;
            if constexpr (size == 4) std::memcpy(&instr, line->data + offset, sizeof(instr));
            else instr = line->translatedThumbInstructions[offset >> 1];
            uint32_t issue = 1;
            auto how = ArmObserver::End::ran;
            if constexpr (!oneClock) issue = cpuPrvSlotCharge<strongArm>(cpu, line->cost[offset >> 1]);
            if constexpr (observed)
                if (!cpuPrvSlotPasses(cpu, line->cost[offset >> 1])) how = ArmObserver::End::skipped;
            acc += issue;
            cycleAcc = acc;
            cpu->regs[REG_NO_PC] = pc + size;
            if (cpuPrvObservedCall<observed>(cpu, size == 2)) {
                // The channel took its place.
            } else if (armKindIsArm710(memorySystemKind) && size == 4 && !cpuPrvArm610Bootstrap(cpu, instr))
                execFn_invalid<memorySystemKind, false>(cpu, instr);
            else if (memorySystemKind == ARM_MEMORY_SYSTEM_ARM925T || !glesHleInterpret(cpu, acc, cycleAcc))
                cpuPrvDecompressExecFn(int32_t(cached) >> DECODED_BITS_SHIFT)(cpu, instr);
            else
                how = ArmObserver::End::hosted;
            cpuPrvTakeCharge(cpu, acc, cycleAcc);
            if constexpr (observed) observer->end(issue, how);
            if (cpu->slowPath) return acc;

            if constexpr (oneClock) {
                const uint32_t nextPc = cpu->regs[REG_NO_PC];
                // pc is aligned, so this is a move out of the line or to an unaligned address.
                if (((nextPc ^ pc) & ~(lineSize - size)) ||
                    ic->epoch != epoch || acc >= cycles)
                    break;
                pc = nextPc;
                offset = calculateLineIndex(nextPc);
            } else {
                pc += size;
                offset += size;
                if (cpu->regs[REG_NO_PC] != pc || offset == lineSize || ic->epoch != epoch ||
                    acc >= cycles)
                    break;
            }
            cached = line->decoded[offset >> 1];
            if ((cached & DECODED_BITS) != kind) break;

            cpu->curInstrPC = pc;
            if constexpr (observed)
                if (observer->steps) observer->begin(pc, size == 2);
        }
    }

    return acc;
}

// debug is cpu->debugStub != NULL, which is fixed when the CPU is created. observed is as in cpuCycleLine.
// cycleAcc is what peripherals see through cyclesInProgress; acc is the loop's copy.
template <int memorySystemKind, bool injected, bool debug, bool observed = false>
ATTR_EMCC_NOINLINE static uint32_t cpuCycleThumb(struct ArmCpu *cpu, uint32_t cycles) {
    uint32_t cycleAcc = 0;
    uint32_t acc = 0;
    CycleProgress progress(cpu, &cycleAcc);
    struct icache* const ic = cpu->ic;
    const struct icacheline* line = ic->cache;
    uint32_t lineVa = 0xffffffff;  // never matches: the fast path mask clears bits 1-4
    uint32_t lineEpoch = ic->epoch;
    bool ok;
    uint32_t translatedInstr;
    uint32_t decoded;
    uint32_t cost = ICACHE_COST_ONE;
    uint_fast8_t fsr;

    while (acc < cycles) {
        if (unlikely(cpu->nativePc[0] || (injected && cpu->nativeCallDepth)) && nativeHook(cpu, injected))
            return acc + (injected ? 1 : 0);
        cpu->curInstrPC = cpu->regs[REG_NO_PC];  // needed for stub to get proper pc
        if constexpr (debug) {
            gdbStubReportPc(cpu->debugStub, cpu->regs[REG_NO_PC], true);
            // Register commands may redirect the next fetch or change ARM/Thumb.
            cpu->curInstrPC = cpu->regs[REG_NO_PC];
            if (!cpu->T) return acc;
        }

        if constexpr (observed)
            if (cpu->observer->steps) cpu->observer->begin(cpu->curInstrPC, true);

        acc += 1;
        cycleAcc = acc;

        const uint32_t pc = cpuPrvXscaleMva(cpu, cpu->curInstrPC);
        if constexpr (armKindIsV4T(memorySystemKind)) {
            ok = icacheFetch<memorySystemKind, 2, injected>(ic, pc, cpu->privileged, &fsr, translatedInstr, decoded);
            cost = ic->lastCost;
        } else {
            ok = cpuPrvFetchSameLine<2>(ic, line, lineVa, lineEpoch, pc, translatedInstr, decoded, cost);
            if (!ok) {
                // Fetch through copies, so the fast path's values stay in registers.
                uint32_t slowInstr = 0, slowDecoded = 0, slowCost = 0;
                const uint32_t key = icacheFetchKey(ic, cpu->privileged);
                ok = icacheFetchCached<2>(ic, pc, key, slowInstr, slowDecoded, slowCost);
                if (!ok) {
                    ok = icacheFetch<memorySystemKind, 2, injected>(ic, pc, cpu->privileged, &fsr, slowInstr,
                                                                    slowDecoded);
                    slowCost = ic->lastCost;
                }
                translatedInstr = slowInstr;
                decoded = slowDecoded;
                cost = slowCost;
                cpuPrvRememberLine(ic, pc, key, line, lineVa, lineEpoch);
            }
        }

        if (!ok) {
            cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->curInstrPC, false, true, fsr);
            if constexpr (observed) cpu->observer->end(1, ArmObserver::End::fetchFailed);
            return acc;  // exit here so that debugger can see us execute first instr
                         // of execption handler
        }
        const uint32_t issue = cpuPrvSlotCharge(cpu, cost);
        acc += issue - 1;
        cycleAcc = acc;
        auto how = ArmObserver::End::ran;
        if constexpr (observed)
            if (!cpuPrvSlotPasses(cpu, cost)) how = ArmObserver::End::skipped;

        cpu->regs[REG_NO_PC] += 2;

        if (!cpuPrvObservedCall<observed>(cpu, true)) cpuPrvDecompressExecFn(decoded)(cpu, translatedInstr);

        cpuPrvTakeCharge(cpu, acc, cycleAcc);
        if constexpr (observed) cpu->observer->end(issue, how);
        if constexpr (debug) {
            gdbStubInstructionExecuted(cpu->debugStub);
        }

        if constexpr (injected) {
            if (cpu->regs[REG_NO_PC] == INJECTED_CALL_LR_MAGIC)
                cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INJECTED_CALL_DONE);
        }

        if (cpu->slowPath) break;
    }

    return acc;
}

template <int memorySystemKind, bool injected, bool debug, bool observed = false>
ATTR_EMCC_NOINLINE static uint32_t cpuCycleArm(struct ArmCpu *cpu, uint32_t cycles) {
    uint32_t cycleAcc = 0;
    uint32_t acc = 0;
    CycleProgress progress(cpu, &cycleAcc);
    struct icache* const ic = cpu->ic;
    const struct icacheline* line = ic->cache;
    uint32_t lineVa = 0xffffffff;  // never matches: the fast path mask clears bits 1-4
    uint32_t lineEpoch = ic->epoch;
    bool ok;
    uint32_t instr, decoded;
    uint32_t cost = ICACHE_COST_ONE;
    uint_fast8_t fsr;

    while (acc < cycles) {
        if (unlikely(cpu->nativePc[0] || (injected && cpu->nativeCallDepth)) && nativeHook(cpu, injected))
            return acc + (injected ? 1 : 0);
        cpu->curInstrPC = cpu->regs[REG_NO_PC];  // needed for stub to get proper pc
        if constexpr (debug) {
            gdbStubReportPc(cpu->debugStub, cpu->regs[REG_NO_PC], false);
            // Register commands may redirect the next fetch or change ARM/Thumb.
            cpu->curInstrPC = cpu->regs[REG_NO_PC];
            if (cpu->T) return acc;
        }

        if constexpr (observed)
            if (cpu->observer->steps) cpu->observer->begin(cpu->curInstrPC, false);

        acc += 1;
        cycleAcc = acc;

        const uint32_t pc = cpuPrvXscaleMva(cpu, cpu->curInstrPC);
        if constexpr (armKindIsV4T(memorySystemKind)) {
            ok = icacheFetch<memorySystemKind, 4, injected>(ic, pc, cpu->privileged, &fsr, instr, decoded);
            cost = ic->lastCost;
        } else {
            ok = cpuPrvFetchSameLine<4>(ic, line, lineVa, lineEpoch, pc, instr, decoded, cost);
            if (!ok) {
                // Fetch through copies, so the fast path's values stay in registers.
                uint32_t slowInstr = 0, slowDecoded = 0, slowCost = 0;
                const uint32_t key = icacheFetchKey(ic, cpu->privileged);
                ok = icacheFetchCached<4>(ic, pc, key, slowInstr, slowDecoded, slowCost);
                if (!ok) {
                    ok = icacheFetch<memorySystemKind, 4, injected>(ic, pc, cpu->privileged, &fsr, slowInstr,
                                                                    slowDecoded);
                    slowCost = ic->lastCost;
                }
                instr = slowInstr;
                decoded = slowDecoded;
                cost = slowCost;
                cpuPrvRememberLine(ic, pc, key, line, lineVa, lineEpoch);
            }
        }

        if (!ok) {
            cpuPrvHandleMemErr<memorySystemKind>(cpu, cpu->curInstrPC, false, true, fsr);
            if constexpr (observed) cpu->observer->end(1, ArmObserver::End::fetchFailed);
            return acc;  // exit here so that debugger can see us execute first instr
                         // of execption handler
        }
        const uint32_t issue = cpuPrvSlotCharge(cpu, cost);
        acc += issue - 1;
        cycleAcc = acc;
        auto how = ArmObserver::End::ran;
        if constexpr (observed)
            if (!cpuPrvSlotPasses(cpu, cost)) how = ArmObserver::End::skipped;

        cpu->regs[REG_NO_PC] += 4;
        if (cpuPrvObservedCall<observed>(cpu, false)) {
            // The channel took its place.
        } else if (armKindIsArm710(memorySystemKind) && !cpuPrvArm610Bootstrap(cpu, instr))
            execFn_invalid<memorySystemKind, false>(cpu, instr);
        else if (!glesHleInterpret(cpu, acc, cycleAcc))
            cpuPrvDecompressExecFn(decoded)(cpu, instr);
        else
            how = ArmObserver::End::hosted;

        cpuPrvTakeCharge(cpu, acc, cycleAcc);
        if constexpr (observed) cpu->observer->end(issue, how);
        if constexpr (debug) {
            gdbStubInstructionExecuted(cpu->debugStub);
        }

        if constexpr (injected) {
            if (cpu->regs[REG_NO_PC] == INJECTED_CALL_LR_MAGIC)
                cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INJECTED_CALL_DONE);
        }

        if (cpu->slowPath) break;
    }

    return acc;
}

// memorySystemKind is cpuInterpreterKind(cpu), picked by the caller when it made the CPU.
template <int memorySystemKind, bool injected>
static FORCE_INLINE uint32_t cpuPrvCycleBody(struct ArmCpu *cpu, uint32_t cycles) {
    if ((armKindIsArm920(memorySystemKind) || armKindIsArm926(memorySystemKind) ||
         armKindIsArm1136(memorySystemKind)) && cpu->arm920Waiting) return 0;
    if (cpuPrvInterruptDue(cpu)) cpuProcessPendingInterrupts(cpu);

    if (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        cp15MMUCycle(cpu->cp15.cp15mmu);
    }
    patchOnBeforeExecute(cpu->patchDispatch, cpu->regs);

    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                              SLOW_PATH_REASON_PACE_SYSCALL_BREAK |
                              SLOW_PATH_REASON_INJECTED_CALL_DONE);

#ifdef FROND_DYNARMIC
    // Fetch buffers loaded from a save are watched once the guest state is all in.
    if (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && cpu->jit && unlikely(icacheFetchUnwatched(cpu->ic)))
        icacheWatchFetchBuffers(cpu->ic);
#endif
    if constexpr (memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        if (unlikely(cpu->observer != nullptr)) {
            cpu->observer->pace = cpu->modePace;
            // In Fast this is the interpreter's batch while a slow path reason is set.
            const bool interpreted = injected || !cpuJitOn(cpu) || cpu->slowPath || (cpu->nativePc[0] && !cpu->jitNativePcBreak);
            if (!cpu->modePace && interpreted && !cpu->debugStub) {
                if (injected || cpu->nativePc[0])
                    return cpu->T ? cpuCycleThumb<memorySystemKind, injected, false, true>(cpu, cycles)
                                  : cpuCycleArm<memorySystemKind, injected, false, true>(cpu, cycles);
                return cpu->T ? cpuCycleLine<memorySystemKind, 2, false, false, false, false, true>(cpu, cycles)
                              : cpuCycleLine<memorySystemKind, 4, false, false, false, false, true>(cpu, cycles);
            }
        }
    }
    if (cpu->modePace) return cpuCyclePace(cpu, cycles);

    // nativePc is only set by RunToNativePc around a whole run, so it holds for this batch.
#ifdef FROND_DYNARMIC
    if constexpr (armKindIsArm1136(memorySystemKind)) {
        if (!injected && cpu->jit && !cpu->debugStub && !cpu->nativePc[0] && !cpu->nativeCallDepth &&
            !cpu->codeHookCount && !cpu->earlyAudioHook && !cpu->slowPath)
            return cpuPrvCycleArm1136Jit(cpu, cycles);
    } else {
        if (armMemorySystemOf(memorySystemKind) == ARM_MEMORY_SYSTEM_MMU && cpu->jit && !cpu->jitLoopOnly &&
            !injected && !cpu->debugStub && (!cpu->nativePc[0] || cpu->jitNativePcBreak) && !cpu->slowPath) {
            if (cycles) return cpuPrvCycleJit<memorySystemKind>(cpu, cycles);
            cpu->jitResume = false;
        }
    }
#endif
    if (!injected && !cpu->debugStub && !cpu->nativePc[0]) {
        if constexpr (armKindIsArm710(memorySystemKind)) {
            if (cpu->model == ArmCpuModel::arm7100 && cpu->leanPage && !cpu->T)
                return cpuCycleLine<memorySystemKind, 4, true>(cpu, cycles);
        }
        if constexpr (armKindIsArm920(memorySystemKind)) {
            if (cpuModelIsStrongArm(cpu->model)) {
                if (cpu->model == ArmCpuModel::sa1100 && (cpuPrvJitBlocks(cpu) || cpu->sa1100ExactBlocks))
                    return cpuCycleLine<memorySystemKind, 4, false, true, true>(cpu, cycles);
                return cpuCycleLine<memorySystemKind, 4, false, true>(cpu, cycles);
            }
        }
        if constexpr (armKindIsArm1136(memorySystemKind)) {
            if (cpu->arm1136ExactOptimisations && !cpu->T && !cpu->ic->costOn && !cpu->costMemory &&
                !cpu->codeHookCount && !cpu->earlyAudioHook && !cpu->nativeCallDepth &&
                !cpu->exactStopCount && !cpu->jitHint.pending && !cpu->slowPath &&
                !(cpu->waitingIrqs && !cpu->I) && !(cpu->waitingFiqs && !cpu->F)) {
                cpu->arm1136ExactRam = true;
                const auto ran = cpuCycleLine<memorySystemKind, 4, false, false, false, true>(cpu, cycles);
                cpu->arm1136ExactRam = false;
                return ran;
            }
        }
        if constexpr (memorySystemKind == ARM_MEMORY_SYSTEM_ARM925T) {
            if (!cpu->ic->costOn && !cpu->costMemory && !cpu->jitHint.pending)
                return cpu->T ? cpuCycleLine<memorySystemKind, 2, false, false, false, true>(cpu, cycles)
                              : cpuCycleLine<memorySystemKind, 4, false, false, false, true>(cpu, cycles);
        }
        return cpu->T ? cpuCycleLine<memorySystemKind, 2>(cpu, cycles) : cpuCycleLine<memorySystemKind, 4>(cpu, cycles);
    }

    if (cpu->T)
        return cpu->debugStub ? cpuCycleThumb<memorySystemKind, injected, true>(cpu, cycles)
                              : cpuCycleThumb<memorySystemKind, injected, false>(cpu, cycles);
    else
        return cpu->debugStub ? cpuCycleArm<memorySystemKind, injected, true>(cpu, cycles)
                              : cpuCycleArm<memorySystemKind, injected, false>(cpu, cycles);
}

template <int memorySystemKind, bool injected>
ATTR_EMCC_NOINLINE uint32_t cpuCycle(struct ArmCpu *cpu, uint32_t cycles) {
    FROND_COST_GRANT();
    // Late charges: the debt from the last SoC Run call comes off the budget before anything runs.
    if constexpr (!injected && memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        if (unlikely(cpu->lateDebt != 0)) {
            const uint32_t take = uint32_t(std::min<uint64_t>(cpu->lateDebt, cycles));
            cpu->lateDebt -= take;
            return cpuPrvEndBatch(cpu, take);
        }
    }
    return cpuPrvEndBatch(cpu, cpuPrvCycleBody<memorySystemKind, injected>(cpu, cycles));
}

template <int memorySystemKind, bool thumb>
uint32_t cpuPrvCycleOne(struct ArmCpu *cpu) {
    if (cpu->debugStub)
        return thumb ? cpuCycleThumb<memorySystemKind, true, true>(cpu, 1)
                     : cpuCycleArm<memorySystemKind, true, true>(cpu, 1);
    return thumb ? cpuCycleThumb<memorySystemKind, true, false>(cpu, 1)
                 : cpuCycleArm<memorySystemKind, true, false>(cpu, 1);
}

#pragma GCC diagnostic pop
