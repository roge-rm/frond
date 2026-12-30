//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

// The CPU: setup, registers, PACE, native calls, the ARM920T and SA-1100 state, savestates and the
// plain exported functions. The interpreter copies are in CPU_exec_*.cpp, the cost model in
// CPU_cost.cpp and the Fast engine glue in CPU_jit.cpp.
#include <algorithm>
#include <map>
#include <vector>

#include "CPU_internal.h"
#include "sa1110_fast.h"
#include "spin_skip.h"
#include "blit_hle.h"

uint32_t *table_thumb2arm = NULL;
bool table_conditions[256];
ImmShift table_immShiftReg[1024];
ImmShift table_immShiftImm[128];

#undef cpuSetReg
uint32_t cpuGetRegExternal(struct ArmCpu *cpu, uint_fast8_t reg) {
    if (reg < 16)  // real reg
        return (reg == REG_NO_PC) ? (cpu->curInstrPC + (cpu->T ? 1 : 0)) : cpu->regs[reg];
    else if (reg == ARM_REG_NUM_CPSR)
        return cpuPrvMaterializeCPSR(cpu);
    else if (reg == ARM_REG_NUM_SPSR)
        return cpu->SPSR;
    else
        return 0;
}

void cpuSetReg(struct ArmCpu *cpu, uint_fast8_t reg, uint32_t val) {
    if (reg == ARM_REG_NUM_CPSR) {
        cpuPrvRestoreCpsr(cpu, val);
    } else if (reg < 16)
        cpuPrvSetReg(cpu, reg, val);
}

#define cpuSetReg _DO_NOT_USE_cpuSetReg_IN_CPU_C_

// Empties a code map (the lean one, or the JIT's), keeping the store word masks in step.
void cpuPrvCodeMapClear(ArmCpu *cpu, Arm920CodeMap *map) {
#ifdef FROND_DYNARMIC
    if (cpu->jitCode) {
        static thread_local std::vector<uint16_t> list;
        list = map->groups;
        map->clear();
        cpuPrvStoreWordsSyncGroups(cpu, list);
        for (auto &s : cpu->jitCode->subpaged) cpuPrvSubpagedSync(cpu, *s);
        return;
    }
#endif
    map->clear();
}

// Logs a failed data access, for every one or, with abortLogLimited, the first 16 and then every power of two.
void cpuPrvLogAbort(struct ArmCpu *cpu, bool write, unsigned size, uint32_t vaddr, unsigned fsr) {
    if (cpu->abortLogLimited) {
        static std::atomic<uint64_t> logged{0};
        const uint64_t n = logged.fetch_add(1, std::memory_order_relaxed) + 1;
        if (n > 16 && (n & (n - 1))) return;
    }
    fprintf(stderr, "%c of %u bytes to 0x%08lx failed (pc=0x%08x, fsr=%u)!\n", (int)(write ? 'W' : 'R'), size,
            (unsigned long)vaddr, cpu->curInstrPC, fsr);
}

bool cpuFetchInstruction(ArmCpu *cpu, uint32_t va, uint32_t* word, uint_fast8_t* fsr) {
    if (cpu->model != ArmCpuModel::arm920t) return false;
    return icacheArm920Fetch(cpu->ic, va, cpu->T ? 2 : 4, cpu->privileged, fsr, word);
}

bool cpuPrefetchInstruction(ArmCpu *cpu, uint32_t va, uint32_t* word, uint_fast8_t* fsr) {
    if (cpu->model != ArmCpuModel::arm920t) return false;
    return icacheArm920Prefetch(cpu->ic, va, cpu->T ? 2 : 4, cpu->privileged, fsr, word);
}

void cpuDropPrefetch(ArmCpu *cpu) {
    if (cpu->model == ArmCpuModel::arm920t) icacheArm920DropPrefetch(cpu->ic);
    if (cpu->model == ArmCpuModel::pxa310) {
        cpu->ic->nextFetchBuffer = 0;
        for (auto& buffer : cpu->ic->fetchBuffers) buffer.base = 0xffffffff;
        ++cpu->ic->epoch;
    }
}

void cpuInvalidateCodeCache(struct ArmCpu *cpu) {
    if (cpu->model == ArmCpuModel::cortexA8) cpu->a8Icache.clear();
    icacheInval(cpu->ic);
}

namespace {

bool cleanA8Line(ArmCpu* cpu, CortexA8L1Cache::Line& line) {
    if (!line.dirty) return true;
    if (!memAccess<CortexA8L1Cache::lineBytes, true>(cpu->mem, line.physical, line.words.data()))
        return false;
    line.dirty = false;
    return true;
}

}  // namespace

bool cpuCortexA8DataAccess(ArmCpu* cpu, uint64_t translation, void* value, unsigned length, bool write, bool allocate) {
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation);
    auto& cache = cpu->a8Dcache;
    const auto base = cache.lineAddress(pa);
    const bool writeBack = MMU_TRANSLATE_RESULT_BUFFERABLE(translation);
    auto* line = cache.find(pa, pa);
    if (!line && allocate && (!write || (translation & (1ull << 57))) &&
        memIsBufferRange(cpu->mem, base, CortexA8L1Cache::lineBytes, false)) {
        line = &cache.select(pa);
        if (!cleanA8Line(cpu, *line)) return false;
        if (!memAccess<CortexA8L1Cache::lineBytes, false>(cpu->mem, base, line->words.data()))
            return false;
        line->physical = base;
    }
    if (!line) return memAccess(cpu->mem, pa, length, write, value);
    auto* bytes = reinterpret_cast<uint8_t*>(line->words.data()) + (pa - base);
    if (!write) {
        std::memcpy(value, bytes, length);
        return true;
    }
    if (!writeBack && !memAccess(cpu->mem, pa, length, true, value)) return false;
    std::memcpy(bytes, value, length);
    line->dirty |= writeBack;
    return true;
}

uint8_t cpuCortexA8MaintainDataCache(ArmCpu* cpu, uint32_t operand, bool bySetWay, bool clean, bool invalidate) {
    auto& cache = cpu->a8Dcache;
    CortexA8L1Cache::Line* line;
    if (bySetWay) {
        if (operand & 14) return 0;  // L2 state is outside this L1 cache.
        line = &cache.sets[cache.setIndex(operand)][operand >> 30];
    } else {
        const auto translation = mmuTranslate(cpu->memorySystem.mmu, operand, true, false);
        if (!MMU_TRANSLATE_RESULT_OK(translation)) return MMU_TRANSLATE_RESULT_FSR(translation);
        const auto pa = MMU_TRANSLATE_RESULT_PA(translation);
        line = cache.find(pa, pa);
    }
    if (!line || line->physical == CortexA8L1Cache::invalid) return 0;
    if (clean && !cleanA8Line(cpu, *line)) return 8;
    if (invalidate) {
        line->physical = CortexA8L1Cache::invalid;
        line->dirty = false;
        line->words.fill(0);
    }
    return 0;
}

void cpuCortexA8InvalidateInstructionLine(ArmCpu* cpu, uint32_t va) {
    const auto translation = mmuTranslateFetch(cpu->memorySystem.mmu, va, true);
    if (MMU_TRANSLATE_RESULT_OK(translation))
        cpu->a8Icache.invalidate(va, MMU_TRANSLATE_RESULT_PA(translation));
}

void cpuDropTranslatedCode(struct ArmCpu *cpu) {
#ifdef FROND_DYNARMIC
    // Fast blocks turned off hold nothing that runs; turning them on again drops it all.
    if (cpu->jit && (cpu->jitBlocks || !cpu->jitLoopOnly || cpu->model == ArmCpuModel::arm926ejs))
        jitClear(cpu->jit);
#else
    (void)cpu;
#endif
}

void cpuWriteProtectHost(struct ArmCpu *cpu, const uint8_t *host, uint32_t size) {
#ifdef FROND_DYNARMIC
    if (cpu && cpu->jit) jitWriteProtect(cpu->jit, host, size);
#else
    (void)cpu;
    (void)host;
    (void)size;
#endif
}

// for external use
bool cpuMemOpExternal(struct ArmCpu *cpu, void *buf, uint32_t vaddr, uint_fast8_t size,
                      bool write)  // for external use
{
    if (write) {
        switch (size) {
            case 1:
                return cpuPrvMemOpExGeneric<1, true>(cpu, buf, vaddr, true, NULL);

            case 2:
                return cpuPrvMemOpExGeneric<2, true>(cpu, buf, vaddr, true, NULL);

            case 4:
                return cpuPrvMemOpExGeneric<4, true>(cpu, buf, vaddr, true, NULL);

            case 8:
                return cpuPrvMemOpExGeneric<8, true>(cpu, buf, vaddr, true, NULL);

            default:
                ERR("invalid size %i\n", size);
        }
    } else {
        switch (size) {
            case 1:
                return cpuPrvMemOpExGeneric<1, false>(cpu, buf, vaddr, true, NULL);

            case 2:
                return cpuPrvMemOpExGeneric<2, false>(cpu, buf, vaddr, true, NULL);

            case 4:
                return cpuPrvMemOpExGeneric<4, false>(cpu, buf, vaddr, true, NULL);

            case 8:
                return cpuPrvMemOpExGeneric<8, false>(cpu, buf, vaddr, true, NULL);

            default:
                ERR("invalid size %i\n", size);
        }
    }
}

// A coprocessor's data access for the guest, checked for the current mode. False with *fsr
// set on a fault, which cpuDataAbortExternal then logs and takes.
bool cpuMemOpGuest(struct ArmCpu *cpu, void *buf, uint32_t vaddr, uint_fast8_t size, bool write,
                   uint_fast8_t *fsr) {
    const bool p = cpu->privileged;
    switch (size) {
        case 1:
            return write ? cpuPrvMemOpExGeneric<1, true>(cpu, buf, vaddr, p, fsr)
                         : cpuPrvMemOpExGeneric<1, false>(cpu, buf, vaddr, p, fsr);
        case 2:
            return write ? cpuPrvMemOpExGeneric<2, true>(cpu, buf, vaddr, p, fsr)
                         : cpuPrvMemOpExGeneric<2, false>(cpu, buf, vaddr, p, fsr);
        case 4:
            return write ? cpuPrvMemOpExGeneric<4, true>(cpu, buf, vaddr, p, fsr)
                         : cpuPrvMemOpExGeneric<4, false>(cpu, buf, vaddr, p, fsr);
        default:
            ERR("invalid size %i\n", size);
    }
    return false;
}

void cpuDataAbortExternal(struct ArmCpu *cpu, uint32_t vaddr, uint_fast8_t size, bool write, uint_fast8_t fsr) {
    cpuPrvDataAbort(cpu, vaddr, size, write, fsr);
}

static bool cpuPrvPaceFaultDiagnostics() {
    static const bool enabled = std::getenv("FROND_PACE_FAULT_DIAGNOSTICS") != nullptr;
    return enabled;
}

void cpuPrvHandlePaceMemoryFault(struct ArmCpu *cpu, const char* origin, uint32_t instructionPc,
                                 const PaceDebugState* before) {
    uint32_t addr;
    bool wasWrite;
    uint_fast8_t fsr;

    paceGetMemeryFault(&addr, &wasWrite, &fsr);
    if (cpuPrvPaceFaultDiagnostics()) {
        const auto after = paceDebugState();
        fprintf(stderr, "PACE-FAULT origin=%s addr=%08x write=%u fsr=%02x arm_pc=%08x cpsr=%08x modePace=%u internal_state=%08x instruction_pc_available=%u instruction_pc=%08x retained_opcode_unvalidated=%04x\n",
                origin, addr, unsigned(wasWrite), unsigned(fsr), cpu->curInstrPC,
                cpuPrvMaterializeCPSR(cpu), unsigned(cpu->modePace), after.statePtr,
                unsigned(before != nullptr), instructionPc,
                before ? unsigned(paceGetLastOpcode()) : 0);
        for (unsigned i = 0; i < 16; ++i)
            fprintf(stderr, "PACE-FAULT arm r%u=%08x\n", i, cpu->regs[i]);
        for (const auto* state : {before, &after}) {
            if (!state) continue;
            fprintf(stderr, "PACE-FAULT %s pc=%08x sr=%04x state=%08x\n",
                    state == before ? "before" : "after", state->pc, unsigned(state->sr), state->statePtr);
            for (unsigned i = 0; i < 8; ++i)
                fprintf(stderr, "PACE-FAULT %s d%u=%08x a%u=%08x\n",
                        state == before ? "before" : "after", i, state->d[i], i, state->a[i]);
        }
        fflush(stderr);
    }
    cpuPrvHandleMemErr(cpu, addr, wasWrite, false, fsr);

    fprintf(stderr, "memory fault in PACE %s at 0x%08x\n", wasWrite ? "writing" : "reading", addr);
}

static uint32_t translateThumb(uint16_t instrT) {
    bool vB;
    uint32_t instr = 0xE0000000UL /*most likely thing*/;
    uint16_t v16;
    uint_fast8_t v8;

    switch (instrT >> 12) {
        case 0:  // LSL(1) LSR(1) ASR(1) ADD(1) SUB(1) ADD(3) SUB(3)
        case 1:
            if ((instrT & 0x1800) != 0x1800) {  // LSL(1) LSR(1) ASR(1)

                instr |= 0x01B00000UL | ((instrT & 0x7) << 12) | ((instrT >> 3) & 7) |
                         ((instrT >> 6) & 0x60) | ((instrT << 1) & 0xF80);
            } else {
                vB = !!(instrT & 0x0200);  // SUB or ADD ?
                instr |= ((vB ? 5UL : 9UL) << 20) | (((uint32_t)(instrT & 0x38)) << 13) |
                         ((instrT & 0x07) << 12) | ((instrT >> 6) & 0x07);

                if (instrT & 0x0400) {  // ADD(1) SUB(1)

                    instr |= 0x02000000UL;
                } else {  // ADD(3) SUB(3)

                    // nothing to do here
                }
            }
            break;

        case 2:  // MOV(1) CMP(1) ADD(2) SUB(2)
        case 3:
            instr |= instrT & 0x00FF;
            switch ((instrT >> 11) & 3) {
                case 0:  // MOV(1)
                    instr |= 0x03B00000UL | ((instrT & 0x0700) << 4);
                    break;

                case 1:  // CMP(1)
                    instr |= 0x03500000UL | (((uint32_t)(instrT & 0x0700)) << 8);
                    break;

                case 2:  // ADD(2)
                    instr |= 0x02900000UL | ((instrT & 0x0700) << 4) |
                             (((uint32_t)(instrT & 0x0700)) << 8);
                    break;

                case 3:  // SUB(2)
                    instr |= 0x02500000UL | ((instrT & 0x0700) << 4) |
                             (((uint32_t)(instrT & 0x0700)) << 8);
                    break;
            }
            break;

        case 4:  // LDR(3) ADD(4) CMP(3) MOV(3) BX MVN CMP(2) CMN TST ADC SBC NEG MUL LSL(2)
                 // LSR(2) ASR(2) ROR AND EOR ORR BIC

            if (instrT & 0x0800) {  // LDR(3)
                return 0;
            } else if (instrT & 0x0400) {  // ADD(4) CMP(3) MOV(3) BX

                uint8_t vD;

                vD = (instrT & 7) | ((instrT >> 4) & 0x08);
                v8 = (instrT >> 3) & 0xF;

                switch ((instrT >> 8) & 3) {
                    case 0:  // ADD(4)
                        return 0;

                    case 1:  // CMP(3)

                        instr |= 0x01500000UL | (((uint32_t)vD) << 16) | v8;
                        break;

                    case 2:  // MOV(3)
                        return 0;

                    case 3:  // BX
                        return 0;

                    default:
                        goto undefined;
                }
            } else {  // AND EOR LSL(2) LSR(2) ASR(2) ADC SBC ROR TST NEG CMP(2) CMN ORR MUL BIC
                      // MVN (in val_tabl order)
                static const uint32_t val_tabl[16] = {
                    0x00100000UL, 0x00300000UL, 0x01B00010UL, 0x01B00030UL,
                    0x01B00050UL, 0x00B00000UL, 0x00D00000UL, 0x01B00070UL,
                    0x01100000UL, 0x02700000UL, 0x01500000UL, 0x01700000UL,
                    0x01900000UL, 0x00100090UL, 0x01D00000UL, 0x01F00000UL};

                // 00 = none
                // 10 = bit0 val
                // 11 = bit3 val
                // MVN BIC MUL ORR CMN CMP(2) NEG TST ROR SBC ADC ASR(2) LSR(2) LSL(2) EOR AND

                const uint32_t use16 = 0x2AAE280AUL;  // 0010 1010 1010 1110 0010 1000 0000 1010
                const uint32_t use12 = 0xA208AAAAUL;  // 1010 0010 0000 1000 1010 1010 1010 1010
                const uint32_t use8 = 0x0800C3F0UL;   // 0000 1000 0000 0000 1100 0011 1111 0000
                const uint32_t use0 = 0xFFF3BEAFUL;   // 1111 1111 1111 0011 1011 1110 1010 1111
                uint8_t vals[4] = {0};

                vals[2] = (instrT & 7);
                vals[3] = (instrT >> 3) & 7;
                v8 = (instrT >> 6) & 15;
                instr |= val_tabl[v8];
                v8 <<= 1;
                instr |= ((uint32_t)(vals[(use16 >> v8) & 3UL])) << 16;
                instr |= ((uint32_t)(vals[(use12 >> v8) & 3UL])) << 12;
                instr |= ((uint32_t)(vals[(use8 >> v8) & 3UL])) << 8;
                instr |= ((uint32_t)(vals[(use0 >> v8) & 3UL])) << 0;
            }
            break;

        case 5:  // STR(2)  STRH(2) STRB(2) LDRSB LDR(2) LDRH(2) LDRB(2) LDRSH		(in
                 // val_tbl orver)
        {
            static const uint32_t val_tabl[8] = {0x07800000UL, 0x018000B0UL, 0x07C00000UL,
                                                 0x019000D0UL, 0x07900000UL, 0x019000B0UL,
                                                 0x07D00000UL, 0x019000F0UL};
            instr |= ((instrT >> 6) & 7) | ((instrT & 7) << 12) |
                     (((uint32_t)(instrT & 0x38)) << 13) | val_tabl[(instrT >> 9) & 7];
        } break;

        case 6:  // LDR(1) STR(1)	(bit11 set = ldr)

            instr |= ((instrT & 7) << 12) | (((uint32_t)(instrT & 0x38)) << 13) |
                     ((instrT >> 4) & 0x7C) | 0x05800000UL;
            if (instrT & 0x0800) instr |= 0x00100000UL;
            break;

        case 7:  // LDRB(1) STRB(1)	(bit11 set = ldrb)

            instr |= ((instrT & 7) << 12) | (((uint32_t)(instrT & 0x38)) << 13) |
                     ((instrT >> 6) & 0x1F) | 0x05C00000UL;
            if (instrT & 0x0800) instr |= 0x00100000UL;
            break;

        case 8:  // LDRH(1) STRH(1)	(bit11 set = ldrh)

            instr |= ((instrT & 7) << 12) | (((uint32_t)(instrT & 0x38)) << 13) |
                     ((instrT >> 5) & 0x0E) | ((instrT >> 1) & 0x300) | 0x01C000B0UL;
            if (instrT & 0x0800) instr |= 0x00100000UL;
            break;

        case 9:  // LDR(4) STR(3)	(bit11 set = ldr)

            instr |= ((instrT & 0x700) << 4) | ((instrT & 0xFF) << 2) | 0x058D0000UL;
            if (instrT & 0x0800) instr |= 0x00100000UL;
            break;

        case 10:  // ADD(5) ADD(6)	(bit11 set = add(6))
            return 0;

        case 11:  // ADD(7) SUB(4) PUSH POP BKPT

            if ((instrT & 0x0600) == 0x0400) {  // PUSH POP

                instr |= (instrT & 0xFF) | 0x000D0000UL;

                if (instrT & 0x0800) {  // POP

                    if (instrT & 0x0100) instr |= 0x00008000UL;
                    instr |= 0x08B00000UL;
                } else {  // PUSH

                    if (instrT & 0x0100) instr |= 0x00004000UL;
                    instr |= 0x09200000UL;
                }
            } else if (instrT & 0x0100) {
                goto undefined;
            } else
                switch ((instrT >> 9) & 7) {
                    case 0:  // ADD(7) SUB(4)

                        instr |= 0x020DDF00UL | (instrT & 0x7F) |
                                 ((instrT & 0x0080) ? 0x00400000UL : 0x00800000UL);
                        break;

                    case 7:  // BKPT

                        instr |= 0x01200070UL | (instrT & 0x0F) | ((instrT & 0xF0) << 4);
                        break;

                    default:

                        goto undefined;
                }
            break;

        case 12:  // LDMIA STMIA		(bit11 set = ldmia)
            instr |= 0x08800000UL | (((uint32_t)(instrT & 0x700)) << 8) | (instrT & 0xFF);
            // STMIA always writes back; LDMIA only when the base isn't loaded.
            if (instrT & 0x0800) instr |= 0x00100000UL;
            if (!(instrT & 0x0800) || !((1UL << ((instrT >> 8) & 0x07)) & instrT))
                instr |= 0x00200000UL;
            break;

        case 13:  // B(1), SWI, undefined instr space
            v8 = ((instrT >> 8) & 0x0F);
            if (v8 == 14) {  // undefined instr
                goto undefined;
            } else if (v8 == 15) {  // SWI
                instr |= 0x0F000000UL | (instrT & 0xFF);
            } else {  // B(1)
                instr = (((uint32_t)v8) << 28) | 0x0A000000UL | (instrT & 0xFF);
                if (instrT & 0x80) instr |= 0x00FFFF00UL;
            }
            break;

        case 14:  // B(2) BL BLX(1) undefined instr space
        case 15:
            v16 = (instrT & 0x7FF);
            switch ((instrT >> 11) & 3) {
                case 0:  // B(2)

                    instr |= 0x0A000000UL | v16;
                    if (instrT & 0x0400) instr |= 0x00FFF800UL;
                    break;

                case 1:  // BLX(1)_suffix
                case 2:  // BLX(1)_prefix BL_prefix
                case 3:  // BL_suffix
                    return 0;
            }

            if (instrT & 0x0800)
                goto undefined;  // avoid BLX_suffix and undefined instr space in there
            instr |= 0x0A000000UL | (instrT & 0x7FF);
            if (instrT & 0x0400) instr |= 0x00FFF800UL;
            break;
    }

    return instr;

undefined:

    return 0xE7F000F0UL | (instrT & 0x0F) |
           ((instrT & 0xFFF0) << 4);  // guranteed undefined instr, inside it we store the
                                      // original thumb instr :)=-)
}

static bool cpuPrvConditionTableEntry(uint8_t key) {
    const bool N = key & 0x80, Z = key & 0x40, C = key & 0x20, V = key & 0x10;

    switch (key & 0x0f) {
        case 0:  // EQ
            return Z;

        case 1:  // NE
            return !Z;

        case 2:  // CS
            return C;

        case 3:  // CC
            return !C;

        case 4:  // MI
            return N;

        case 5:  // PL
            return !N;

        case 6:  // VS
            return V;

        case 7:  // VC
            return !V;

        case 8:  // HI
            return C && !Z;

        case 9:  // LS
            return !C || Z;

        case 10:  // GE
            return N == V;

        case 11:  // LT
            return N != V;

        case 12:  // GT
            return !Z && N == V;

        case 13:  // LE
            return Z || N != V;

        default:
            return true;
    }
}

static ImmShift cpuPrvImmShiftRegTableEntry(uint32_t key) {
    const uint8_t a = key;
    const uint8_t v = (key >> 8) & 0x03;

    ImmShift shift;
    shift.type = shiftTypeNoop;

    if (a == 0) return shift;

    switch (v) {  // perform shifts

        case 0:  // LSL
            if (a < 32) {
                shift.type = shiftTypeLSL;
                shift.coBit = 1 << (32 - a);
                shift.shift = a;
            } else {
                shift.type = shiftTypeZero;
                shift.coBit = a == 32 ? 1 : 0;
                shift.shift = 0;
            }
            break;

        case 1:  // LSR
            if (a < 32) {
                shift.type = shiftTypeLSR;
                shift.coBit = 1 << (a - 1);
                shift.shift = a;
            } else {
                shift.type = shiftTypeZero;
                shift.coBit = a == 32 ? 0x80000000 : 0;
                shift.shift = 0;
            }
            break;

        case 2:  // ASR
            shift.type = shiftTypeASR;

            if (a < 32) {
                shift.coBit = 1 << (a - 1);
                shift.shift = a;
            } else {
                shift.coBit = 0x80000000;
                shift.shift = 31;
            }
            break;

        case 3:  // ROR
            shift.type = shiftTypeROR;
            shift.coBit = 1 << ((a - 1) & 0x1f);
            shift.shift = a & 0x1f;

            break;
    }

    return shift;
}

static ImmShift cpuPrvImmShiftImmTableEntry(uint32_t key) {
    const uint8_t a = key & 0x1f;
    const uint8_t v = (key >> 5) & 0x03;

    ImmShift shift;
    shift.type = shiftTypeNoop;

    switch (v) {  // perform shifts

        case 0:  // LSL
            if (a != 0) {
                shift.type = shiftTypeLSL;
                shift.coBit = 1 << (32 - a);
                shift.shift = a;
            }
            break;

        case 1:  // LSR
            if (a == 0) {
                shift.type = shiftTypeZero;
                shift.coBit = 0x80000000;
                shift.shift = 32;
            } else {
                shift.type = shiftTypeLSR;
                shift.coBit = 1 << (a - 1);
                shift.shift = a;
            }
            break;

        case 2:  // ASR
            shift.type = shiftTypeASR;

            if (a == 0) {
                shift.coBit = 1 << 31;
                shift.shift = 31;
            } else {
                shift.coBit = 1 << (a - 1);
                shift.shift = a;
            }
            break;

        case 3:  // ROR
            if (a == 0) {
                shift.type = shiftTypeRRX;
            } else {
                shift.type = shiftTypeROR;
                shift.coBit = 1 << (a - 1);
                shift.shift = a == 32 ? 0 : a;
            }
            break;
    }

    return shift;
}

void cpuReset(struct ArmCpu *cpu, uint32_t pc) {
    cpu->arm920Waiting = false;
    cpu->sa1100WriteBuffer = {};
    cpu->sa1100ClockSwitch = cpu->sa1100FullClock = cpu->sa1100ReadBufferActive = false;
    cpu->exceptionSequence = 0;
    if (cpuModelIsArmV6OrA8(cpu->model)) {
        cpu->armv6Status = ARM_SR_A;
        cpu->armv6ExclusiveSize = 0;
        armVfpV2Reset(cpu->vfpV2);
        if (cpu->model == ArmCpuModel::cortexA8) {
            cpu->a8Timing = {};
            cpu->a8Icache.clear();
            cpu->a8Dcache.clear();
        }
    }
    cpuClearNativeRuntime(cpu);
    gdbStubResetPace(cpu->debugStub);
    cpu->modePace = false; // Reset starts at the native vector, never stale 68k state.
    cpu->I = true;  // start w/o interrupts in supervisor mode
    cpu->F = true;
    cpu->M = ARM_SR_MODE_SVC;
    cpu->privileged = true;
    if (cpu->model == ArmCpuModel::arm610) {
        cpu->T = false;
        cpu->arm710Cache.reset();
    }

    cpuPrvSetPC(cpu, pc);
    cpuPrvIdleForget(cpu);
#ifdef FROND_DYNARMIC
    spinForget(cpu->spin);
    blitForget(cpu);
#endif
    icacheInval(cpu->ic);
    systemStateSetUiInitialized(cpu->systemState, false);

    switch (cpu->memorySystemKind) {
        case ARM_MEMORY_SYSTEM_MMU:
            mmuReset(cpu->memorySystem.mmu);
            if (cpu->model == ArmCpuModel::arm920t) cp15MMUConfigureArm920Bootstrap(cpu->cp15.cp15mmu);
            if (cpuModelIsArm710(cpu->model)) cp15MMUConfigureArm710(cpu->cp15.cp15mmu);
            if (cpuModelIsStrongArm(cpu->model)) cp15MMUConfigureSa1100(cpu->cp15.cp15mmu);
            if (cpu->model == ArmCpuModel::sa110) cpu->T = false;
            if (cpu->model == ArmCpuModel::pxa310) {
                cpu->T = false;
                cp15MMUResetPxa310(cpu->cp15.cp15mmu);
            }
            if (cpu->model == ArmCpuModel::arm926ejs) cp15MMUConfigureArm926(cpu->cp15.cp15mmu);
            if (cpuModelIsArmV6OrA8(cpu->model))
                cp15MMUConfigureArm1136(cpu->cp15.cp15mmu);
            break;

        case ARM_MEMORY_SYSTEM_MPU:
            mpuReset(cpu->memorySystem.mpu);
            break;
    }

    cpuUpdateSlowPath(cpu);
}

static void initStatic() {
    static bool initialized = false;
    if (initialized) return;

    table_thumb2arm = (uint32_t *)malloc(0x10000 * sizeof(uint32_t));

    for (uint32_t instr = 0; instr < 0x10000; instr++)
        table_thumb2arm[instr] = translateThumb(instr);

    for (int i = 0; i < 256; i++) table_conditions[i] = !cpuPrvConditionTableEntry(i);
    for (int i = 0; i < 1024; i++) table_immShiftReg[i] = cpuPrvImmShiftRegTableEntry(i);
    for (int i = 0; i < 128; i++) table_immShiftImm[i] = cpuPrvImmShiftImmTableEntry(i);
}

struct ArmCpu *cpuInit(uint32_t pc, struct ArmMem *mem, uint8_t memorySystemKind, bool xscale,
                       bool omap, int debugPort, uint32_t cpuid, uint32_t cacheId,
                       struct PatchDispatch *patchDispatch, struct PacePatch *pacePatch,
                       struct SystemState *systemState, ArmCpuModel model) {
    return cpuInit(pc, mem, memorySystemKind, xscale, omap, debugPort, cpuid, cacheId,
                   patchDispatch, pacePatch, systemState, model, false);
}

struct ArmCpu *cpuInit(uint32_t pc, struct ArmMem *mem, uint8_t memorySystemKind, bool xscale,
                       bool omap, int debugPort, uint32_t cpuid, uint32_t cacheId,
                       struct PatchDispatch *patchDispatch, struct PacePatch *pacePatch,
                       struct SystemState *systemState, ArmCpuModel model, bool jitSingleStep,
                       CpuDelayProfile delayProfile, bool allowJitEnv) {
    if (cpuModelHasSplitCache(model) && (xscale || omap || memorySystemKind != ARM_MEMORY_SYSTEM_MMU))
        ERR("CPU model requires the non-XScale MMU");
    if (cpuModelIsArm710(model) && (xscale || omap || memorySystemKind != ARM_MEMORY_SYSTEM_MMU))
        ERR("ARM710 requires the non-XScale MMU");
    if (model == ArmCpuModel::arm926ejs && (xscale || omap || memorySystemKind != ARM_MEMORY_SYSTEM_MMU))
        ERR("ARM926 requires the non-XScale MMU");
    if (cpuModelIsArmV6OrA8(model) && (xscale || omap || memorySystemKind != ARM_MEMORY_SYSTEM_MMU))
        ERR("ARMv6/ARMv7 requires the non-XScale MMU");
    initStatic();

    struct ArmCpu *cpu = (struct ArmCpu *)malloc(sizeof(*cpu));

    if (!cpu) ERR("cannot alloc CPU");

    memset(cpu, 0, sizeof(*cpu));
    cpu->model = model;
    cpu->a8FoldDelay = model == ArmCpuModel::cortexA8;
    cpu->armv6k = model == ArmCpuModel::cortexA8 ||
                   (model == ArmCpuModel::arm1136jfs && (cpuid & 0x00f00000));
    cpu->xscale = xscale;
    cpu->delayProfile = delayProfile;
    cpu->paceCost = 20;  // cost model off: 20 per PACE op (cpuSetCostModel)

    cpu->debugStub = gdbStubInit(cpu, debugPort);

    cpu->mem = mem;

    cpu->memorySystemKind = memorySystemKind;
    if (memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        cpu->memorySystem.mmu = mmuInit(mem, xscale);
        cpu->ic = icacheInit(mem, cpu->memorySystem.mmu);
        if (model == ArmCpuModel::arm920t || model == ArmCpuModel::sa1100 || model == ArmCpuModel::pxa310 ||
            model == ArmCpuModel::arm1136jfs)
            icacheSetFcsePid(cpu->ic, &cpu->pid);
        cpu->cp15.cp15mmu =
            cp15MMUInit(cpu, cpu->memorySystem.mmu, cpu->ic,
                        model == ArmCpuModel::arm610 ? arm610CpuId :
                        model == ArmCpuModel::sa110 && !cpuid ? sa110CpuId : cpuid, cacheId, xscale, omap);
        cpu->arm920DataCache = cp15MMUArm920DataCache(cpu->cp15.cp15mmu);
        cpu->cp15ControlWord = cp15MMUControlWord(cpu->cp15.cp15mmu);
        if (cpuModelIsArmV6OrA8(model)) cpu->ic->arm1136Control = cpu->cp15ControlWord;

        paceInit(cpu->mem, cpu->memorySystem.mmu);
    } else {
        cpu->memorySystem.mpu = mpuCreate();
        cpu->ic = icacheInit(mem, cpu->memorySystem.mpu);
        cpu->cp15.cp15mpu = cp15MPUInit(cpu, cpu->memorySystem.mpu, cpu->ic, cpuid, cacheId);

        paceInit(cpu->mem, cpu->memorySystem.mpu);
    }

    if (!cpu->ic) ERR("Cannot init icache");

    cpu->patchDispatch = patchDispatch;
    cpu->pacePatch = pacePatch;
    cpu->systemState = systemState;

    cpu->m68kTrap0Handlers = new M68kTrapHandlerMap();

    // CPAR is only for XScale
    if (!xscale) cpu->CPAR = 0xffff;

    cpuReset(cpu, pc);
    if (cpuModelIsStrongArm(model)) cpuSetCostModel(cpu, true, uint8_t(cost::Core::sa1100), true);

#ifdef FROND_DYNARMIC
    if (memorySystemKind == ARM_MEMORY_SYSTEM_MMU && model != ArmCpuModel::sa110 &&
        cpuPrvJitWanted(model, allowJitEnv)) {
        if (model == ArmCpuModel::cortexA8) {
            cpuCortexA8SetJit(cpu, true);
        } else if (model == ArmCpuModel::arm1136jfs) {
            cpuArm1136SetJit(cpu, true);
        } else {
            cpu->jit = jitCreate(cpu, jitSingleStep);
            icacheSetInvalHook(cpu->ic, cpuPrvJitInval, cpu);
            icacheSetFetchWatch(cpu->ic, cpuPrvJitWatchFetch, cpu);
        }
    }
#endif

    return cpu;
}

void cpuArm920Destroy(ArmCpu* cpu) {
    if (!cpu) return;
    cpuDropJit(cpu);
    delete cpu->leanCode;
    delete cpu->m68kTrap0Handlers;
    free(cpu->cp15.cp15mmu);
    free(cpu->hintPolicies);
    icacheFree(cpu->ic);
    free(cpu->memorySystem.mmu);
    free(cpu);
}

ArmCpuModel cpuGetModel(const ArmCpu* cpu) { return cpu->model; }
uint64_t cpuExceptionSequence(const ArmCpu* cpu) { return cpu->exceptionSequence; }

uint32_t cpuArm920ClockMode(const ArmCpu* cpu) {
    return *cpu->cp15ControlWord >> 30;
}

void cpuClearNativeRuntime(ArmCpu* cpu) {
    cpu->nativePc[0] = cpu->nativePc[1] = 0;
    memset(cpu->nativeCallbacks, 0, sizeof(cpu->nativeCallbacks));
    cpu->nativeCallDepth = 0;
    cpu->nativeSessionActive = false;
    cpu->nativeStackLower = cpu->nativeStackUpper = 0;
    cpu->nativeStackOwnerAddress = cpu->nativeStackOwnerValue = 0;
    cpu->nativeScratchData = nullptr;
    cpu->nativeScratchBase = cpu->nativeScratchSize = 0;
    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_NATIVE_PC | SLOW_PATH_REASON_NATIVE_FAULT);
}

bool cpuAcquireNativeSession(ArmCpu* cpu) {
    if (cpu->nativeSessionActive || cpu->nativeCallDepth || cpu->nativePc[0] || cpu->nativeScratchData) return false;
    for (const auto& h:cpu->nativeCallbacks) if (h.callback) return false;
    cpu->nativeSessionActive=true; return true;
}

void cpuSetJitNativePcBreak(ArmCpu* cpu, bool on) { cpu->jitNativePcBreak = on; }

bool cpuSetNativePcBreak(ArmCpu* cpu, uint32_t first, uint32_t second) {
    if (cpu->nativeCallDepth || (first && !(first & 1) && (first & 3)) ||
        (second && !(second & 1) && (second & 3))) return false;
    if (cpu->jitNativePcBreak && (cpu->nativePc[0] != first || cpu->nativePc[1] != second))
        cpuDropTranslatedCode(cpu);
    cpu->nativePc[0] = first; cpu->nativePc[1] = second;
    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_NATIVE_PC);
    return true;
}

bool cpuRegisterNativeCallback(ArmCpu* cpu, uint32_t address, NativeCallback callback, void* context) {
    if (!address || !callback || (!(address & 1) && (address & 3))) return false;
    for (const auto& slot : cpu->nativeCallbacks)
        if (slot.callback && slot.address == address) return false;
    for (auto& slot : cpu->nativeCallbacks) if (!slot.callback) {
        slot.address = address; slot.callback = callback; slot.context = context; return true;
    }
    return false;
}
void cpuUnregisterNativeCallback(ArmCpu* cpu, uint32_t address) {
    for (auto& slot : cpu->nativeCallbacks) if (slot.address == address) slot = {};
}

bool cpuStartNativeCall(ArmCpu* cpu, uint32_t entry) {
    if (cpu->nativeCallDepth >= 4 || !entry || (!(entry & 1) && (entry & 3))) return false;
    ++cpu->nativeCallDepth;
    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_NATIVE_FAULT | SLOW_PATH_REASON_INJECTED_CALL_DONE);
    cpu->modePace = false;
    cpuPrvSetReg(cpu, REG_NO_PC, entry);
    cpu->regs[REG_NO_LR] = INJECTED_CALL_LR_MAGIC;
    return true;
}
void cpuSetNativeStackBounds(ArmCpu* cpu, uint32_t lower, uint32_t upper,
                             uint32_t ownerAddress, uint32_t ownerValue) {
    cpu->nativeStackLower=lower; cpu->nativeStackUpper=upper;
    cpu->nativeStackOwnerAddress=ownerAddress; cpu->nativeStackOwnerValue=ownerValue;
}
void cpuEndNativeCall(ArmCpu* cpu) {
    if (cpu->nativeCallDepth) --cpu->nativeCallDepth;
    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_NATIVE_FAULT | SLOW_PATH_REASON_INJECTED_CALL_DONE);
}

// Validate each 1KB mapping segment before any transfer. Virtual buffers may
// span discontiguous physical pages. MMIO is never read as a side effect.
static bool nativeSegment(ArmCpu* cpu, uint32_t address, uint32_t size, bool write, uint32_t& pa, bool inspect = false, bool privileged = true) {
    if (cpu->memorySystemKind != ARM_MEMORY_SYSTEM_MMU) return false;
    if (cpuPrvHasFcse(cpu)) address = cpuPrvMva(cpu, address);
    // Inspected reads skip the permission check so the debugger sees every mapped page.
    auto t = inspect ? (write ? mmuTranslateInspectAccess(cpu->memorySystem.mmu,address,privileged,true) :
                                mmuTranslateInspect(cpu->memorySystem.mmu,address,false)) :
                       mmuTranslate(cpu->memorySystem.mmu,address,privileged,write);
    if (!MMU_TRANSLATE_RESULT_OK(t)) return false;
    pa = MMU_TRANSLATE_RESULT_PA(t);
    return memIsBufferRange(cpu->mem,pa,size,write);
}
bool cpuInspectMapping(ArmCpu* cpu, uint32_t address, uint32_t size, uint32_t& physical) {
    if (!size || uint64_t(address) + size > 0x100000000ull) return false;
    for (uint32_t offset = 0; offset < size;) {
        const auto count = std::min<uint32_t>(0x400 - ((address + offset) & 0x3ff), size - offset);
        uint32_t pa;
        if (!nativeSegment(cpu, address + offset, count, false, pa, true)) return false;
        if (!offset) physical = pa;
        else if (uint64_t(physical) + offset != pa) return false;
        offset += count;
    }
    return true;
}
static bool nativeRange(ArmCpu* cpu, uint32_t address, uint32_t size, bool write, bool inspect = false, bool privileged = true) {
    if (!size) return true;
    if (uint64_t(address)+size>0x100000000ull) return false;
    for (uint64_t va=address; va<uint64_t(address)+size;) {
        const uint32_t count=std::min<uint64_t>(0x400-(va&0x3ff),uint64_t(address)+size-va);
        uint32_t pa;
        if (!nativeSegment(cpu,va,count,write,pa,inspect,privileged)) return false;
        va+=count;
    }
    return true;
}
bool cpuNativeRamRange(ArmCpu* cpu, uint32_t address, uint32_t size) {
    return nativeRange(cpu,address,size,true);
}
bool cpuNativeBuffer(ArmCpu* cpu, uint32_t address, void* data, uint32_t size, bool write, bool privileged) {
    if (!size) return true;
    if (!data || !nativeRange(cpu,address,size,write,false,privileged)) return false;
    for (uint32_t offset=0; offset<size;) {
        const uint32_t count=std::min<uint32_t>(0x400-((address+offset)&0x3ff),size-offset);
        uint32_t pa;
        if (!nativeSegment(cpu,address+offset,count,write,pa,false,privileged)) return false;
        for (uint32_t i=0;i<count;++i) {
            auto* byte=static_cast<uint8_t*>(data)+offset+i;
            if (write ? !memAccess<1,true>(cpu->mem,pa+i,byte) : !memAccess<1,false>(cpu->mem,pa+i,byte)) return false;
        }
        offset+=count;
    }
    return true;
}

static bool inspectRamRange(ArmCpu* cpu,uint32_t address,uint32_t size,bool write,bool privileged = true) {
    if (!size || uint64_t(address)+size>0x100000000ull) return false;
    for (uint64_t va=address;va<uint64_t(address)+size;) {
        uint32_t count=std::min<uint64_t>(0x400-(va&0x3ff),uint64_t(address)+size-va),pa;
        if (!nativeSegment(cpu,va,count,write,pa,true,privileged) || !memIsBufferRange(cpu->mem,pa,count,true)) return false;
        va+=count;
    }
    return true;
}
bool cpuInspectRamRange(ArmCpu* cpu,uint32_t address,uint32_t size) {
    return inspectRamRange(cpu,address,size,false);
}
bool cpuInspectWritableRamRange(ArmCpu* cpu,uint32_t address,uint32_t size,bool privileged) {
    return inspectRamRange(cpu,address,size,true,privileged);
}
bool cpuInspectRead(ArmCpu* cpu,uint32_t address,void* dest,uint32_t size) {
    if (!size || size>1048576 || !dest || !nativeRange(cpu,address,size,false,true)) return false;
    for (uint32_t offset=0;offset<size;) {
        uint32_t count=std::min<uint32_t>(0x400-((address+offset)&0x3ff),size-offset),pa;
        if (!nativeSegment(cpu,address+offset,count,false,pa,true)) return false;
        for (uint32_t i=0;i<count;++i)
            if (!memAccess<1,false>(cpu->mem,pa+i,static_cast<uint8_t*>(dest)+offset+i)) return false;
        offset+=count;
    }
    return true;
}
void cpuSetDebugSoc(ArmCpu* cpu,SoC* soc) { gdbStubSetSoc(cpu->debugStub,soc); }

bool cpuSetNativeScratch(ArmCpu* cpu, uint32_t base, void* data, uint32_t size) {
    if (cpu->nativeCallDepth) return false;
    if (!data) {
        cpu->nativeScratchData = nullptr; cpu->nativeScratchBase = cpu->nativeScratchSize = 0;
        return true;
    }
    if (cpu->memorySystemKind != ARM_MEMORY_SYSTEM_MMU || !mmuIsOn(cpu->memorySystem.mmu) ||
        (base & 0xfff) || !size || (size & 0xfff) || size > 0x40000 ||
        uint64_t(base) + size > 0xffff0000ull) return false;
    for (uint32_t offset = 0; offset < size; offset += 0x400) {
        const uint32_t mva = cpuPrvXscaleMva(cpu, base + offset);
        if (MMU_TRANSLATE_RESULT_OK(mmuTranslate(cpu->memorySystem.mmu, mva, true, false)) ||
            MMU_TRANSLATE_RESULT_OK(mmuTranslate(cpu->memorySystem.mmu, mva, true, true))) return false;
    }
    cpu->nativeScratchBase = base; cpu->nativeScratchSize = size;
    cpu->nativeScratchData = static_cast<uint8_t*>(data);
    return true;
}

bool nativeHook(ArmCpu* cpu, bool injected) {
    const uint32_t address = cpu->regs[REG_NO_PC] | (cpu->T ? 1u : 0u);
    if (!injected) {
        if (address && (address == cpu->nativePc[0] || address == cpu->nativePc[1])) {
            cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_NATIVE_PC); return true;
        }
        return false;
    }
    if (!cpu->nativeCallDepth) return false;
    if ((cpu->M==ARM_SR_MODE_SYS || cpu->M==ARM_SR_MODE_USR) && cpu->nativeStackUpper &&
        (cpu->regs[REG_NO_SP]<cpu->nativeStackLower || cpu->regs[REG_NO_SP]>cpu->nativeStackUpper)) {
        // A full call may legitimately schedule other tasks. The owned UI
        // scratch bounds do not describe their stacks. Invalid metadata fails closed.
        uint32_t owner=0;
        if (!cpu->nativeStackOwnerAddress ||
            !cpuNativeBuffer(cpu,cpu->nativeStackOwnerAddress,&owner,4,false) ||
            owner==cpu->nativeStackOwnerValue) {
            cpuPrvSetSlowPath(cpu,SLOW_PATH_REASON_NATIVE_FAULT); return true;
        }
    }
    for (const auto& slot : cpu->nativeCallbacks) if (slot.callback && slot.address == address) {
        // Copy before invoking: a callback may unregister itself. Exceptions propagate to recovery.
        const auto callback = slot.callback; void* context = slot.context;
        callback(cpu, context);
        cpuPrvSetReg(cpu, REG_NO_PC, cpu->regs[REG_NO_LR]);
        if (cpu->regs[REG_NO_PC] == INJECTED_CALL_LR_MAGIC)
            cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INJECTED_CALL_DONE);
        return true;
    }
    return false;
}

void cpuSetM68kSyscallHandler(ArmCpu* cpu, M68kSyscallHandler handler, void* context) {
    cpu->m68kSyscallHandler=handler; cpu->m68kSyscallContext=context;
}

uint32_t *cpuGetRegisters(struct ArmCpu *cpu) { return cpu->regs; }

static bool cpuPrvPaceCallout(struct ArmCpu *cpu, uint32_t destination) {
    if (!paceSave68kState()) {
        cpuPrvHandlePaceMemoryFault(cpu, __func__);
        return false;
    }

    cpu->regs[REG_NO_LR] = cpu->pacePatch->returnFromCallout + cpu->paceOffset;
    cpuPrvSetReg(cpu, REG_NO_PC, destination + cpu->paceOffset);

    cpu->modePace = false;
    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

    return true;
}

static void cpuPrvPaceSyscall(struct ArmCpu *cpu, uint16_t trapWord) {
    cpu->regs[1] = trapWord;

    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutSyscall)) return;
}

static void cpuPrvPaceSyscall(struct ArmCpu *cpu) {
    const uint16_t trapWord = paceReadTrapWord();
    if (paceGetFsr() != 0) return cpuPrvHandlePaceMemoryFault(cpu, __func__);

    if (cpu->breakPaceSyscall && cpu->breakPaceSyscall == trapWord) {
        paceSetPC(paceGetPC() - 4);
        cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_PACE_SYSCALL_BREAK);

        return;
    }

    if (cpu->m68kSyscallHandler && cpu->m68kSyscallHandler(cpu->m68kSyscallContext, cpu, trapWord)) return;
    if (patch68kHandle(trapWord)) return;

    cpuPrvPaceSyscall(cpu, trapWord);

#ifdef TRACE_PACE
    fprintf(stderr, "PACE syscall to %#06x\n", trapWord);
#endif
}

static void cpuPrvPaceReturn(struct ArmCpu *cpu) {
    uint_fast8_t fsr = 0;

    if (!paceSave68kState()) return cpuPrvHandlePaceMemoryFault(cpu, __func__);

    for (uint_fast8_t reg : {1, 4, 5, 6, 7, 8, 9, 10, 11, REG_NO_LR}) {
        if (!cpuPrvMemOpGeneric<4, false>(cpu, &cpu->regs[reg], cpu->regs[REG_NO_SP],
                                          cpu->privileged, &fsr))
            return cpuPrvHandleMemErr(cpu, cpu->regs[REG_NO_SP], true, false, fsr);

        cpu->regs[REG_NO_SP] += 4;
    }

    cpu->regs[0] = 0;
    cpuPrvSetPC(cpu, cpu->regs[REG_NO_LR]);

    cpu->modePace = false;
    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

#ifdef TRACE_PACE
    fprintf(stderr, "return from PACE\n");
#endif
}

static void cpuPrvPaceDivisionByZero(struct ArmCpu *cpu) {
    const uint16_t lastOpcode = paceGetLastOpcode();

    cpu->regs[1] = (lastOpcode >> 9) & 0x07;
    cpu->regs[2] = 0;

    if (!cpuPrvPaceCallout(
            cpu, lastOpcode & 0x0100 ? cpu->pacePatch->calloutDivs : cpu->pacePatch->calloutDivu))
        return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE division by zero\n");
#endif
}

static void cpuPrvPaceIllegalInstruction(struct ArmCpu *cpu) {
    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutIllegalInstr)) return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE invalid instruction\n");
#endif
}

static void cpuPrvPaceLine1010(struct ArmCpu *cpu) {
    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutLine1010)) return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE line 1010\n");
#endif
}

static void cpuPrvPaceLine1111(struct ArmCpu *cpu) {
    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutLine1111)) return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE line 1111\n");
#endif
}

static void cpuPrvPaceTrap0(struct ArmCpu *cpu) {
    const uint32_t location = paceGetPC() - 2;
    auto itHandler = cpu->m68kTrap0Handlers->find(location);

    if (itHandler != cpu->m68kTrap0Handlers->end() && itHandler->second(cpu, location)) {
        if (paceGetPC() == PACE_RETURN_MAGIC_PC) cpuPrvPaceReturn(cpu);
        return;
    }

    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutTrap0)) return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE trap 0\n");
#endif
}

static void cpuPrvPaceTrap8(struct ArmCpu *cpu) {
    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutTrap8)) return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE trap 8\n");
#endif
}

static void cpuPrvPaceUnimplementedlInstruction(struct ArmCpu *cpu) {
    if (!cpuPrvPaceCallout(cpu, cpu->pacePatch->calloutUnimplementedInstr)) return;

#ifdef TRACE_PACE
    fprintf(stderr, "PACE unimplemented instruction\n");
#endif
}

// Native PACE faulted on a 68k memory access past the opcode fetch. Runs that instruction
// again from the state before it on the ROM's own PACE, so each access is the ARM load or
// store the device makes, in the same mode. The OS's data abort handler then does what it
// does on the device (Palm OS 5 skips an access that hits a permission fault, so a 68k read
// of address 0 gives whatever the ROM PACE's register held). The registers the ROM PACE has
// at dispatch are set as its loop sets them; its scratch registers keep their ARM values.
// INSTR_PACE_DISPATCH returns to native PACE at the next instruction.
static bool cpuPrvPaceRomFallback(struct ArmCpu *cpu) {
    const PacePatch *patch = cpu->pacePatch;
    if (!patch->romDispatchHooked) return false;

    const uint16_t opcode = paceGetLastOpcode();
    const uint32_t table = patch->enterPace + cpu->paceOffset + 0x68;
    uint_fast8_t fsr = 0;
    uint32_t handler = 0;
    // A data read: the table is the ROM's own, also where the instructions are hooked.
    if (!cpuPrvMemOpExGeneric<4, false>(cpu, &handler, table + 4 * (opcode >> 12), cpu->privileged,
                                        &fsr))
        return false;

    uint32_t faultAddr;
    bool faultWrite;
    paceGetMemeryFault(&faultAddr, &faultWrite, &fsr);
    if (!paceRestoreFaultedInstruction()) return false;
    const uint32_t state = paceGetStatePtr(), pc = paceGetPC();
    // The first 8, then each power of two, so an app that faults every frame can't flood the log.
    static uint32_t faultCount = 0;
    faultCount++;
    if (faultCount <= 8 || !(faultCount & (faultCount - 1)))
        fprintf(stderr, "68k %s 0x%08x faulted (fsr=%u, pc=0x%08x), running it on the ROM PACE (fault %u)\n",
                faultWrite ? "write to" : "read of", faultAddr, unsigned(fsr), pc, faultCount);
    if (!paceSave68kState()) {
        cpuPrvHandlePaceMemoryFault(cpu, __func__);
        return true;
    }

    uint32_t sr = 0;
    if (!cpuPrvMemOpExGeneric<4, false>(cpu, &sr, state + 0x48, cpu->privileged, &fsr)) {
        cpuPrvHandleMemErr(cpu, state + 0x48, false, false, fsr);
        return true;
    }

    // ldrh r7, [r10], #2 after the opcode: a little-endian read of the 68k word. If it faults,
    // the abort handler leaves r7 as it was, the opcode as fetched.
    const uint32_t opcodeLe = __builtin_bswap16(opcode);
    uint16_t prefetch = opcodeLe;
    if (!cpuPrvMemOpExGeneric<2, false>(cpu, &prefetch, pc + 2, cpu->privileged, &fsr))
        prefetch = opcodeLe;

    cpu->regs[0] = handler;
    cpu->regs[4] = sr;
    cpu->regs[5] = state + 4;
    cpu->regs[6] = state + 0x24;
    cpu->regs[7] = prefetch;
    cpu->regs[8] = (opcodeLe << 8) | (opcodeLe >> 8);
    cpu->regs[10] = pc + 4;
    cpu->regs[11] = table;
    cpu->regs[REG_NO_PC] = table + handler;

    cpu->modePace = false;
    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE);

    return true;
}

FORCE_INLINE static void cpuPrvCyclePace(struct ArmCpu *cpu) {
    const bool diagnose = cpuPrvPaceFaultDiagnostics();
    const uint32_t instructionPc = (cpu->debugStub || diagnose) ? paceGetPC() : 0;
    PaceDebugState before;
    if (diagnose) before = paceDebugState();
    const auto status = paceExecute();
    if (cpu->debugStub) {
        gdbStubPaceInstructionCompleted(cpu->debugStub, instructionPc, status);
    }
    switch (status) {
        case pace_status_ok:
            return;

        case pace_status_division_by_zero:
            cpuPrvPaceDivisionByZero(cpu);
            break;

        case pace_status_illegal_instr:
            cpuPrvPaceIllegalInstruction(cpu);
            break;

        case pace_status_line_1010:
            cpuPrvPaceLine1010(cpu);
            break;

        case pace_status_line_1111:
            cpuPrvPaceLine1111(cpu);
            break;

        case pace_status_memory_fault:
            if (cpuPrvPaceRomFallback(cpu)) break;
            cpuPrvHandlePaceMemoryFault(cpu, __func__, instructionPc, diagnose ? &before : nullptr);
            break;

        case pace_status_syscall:
            cpuPrvPaceSyscall(cpu);
            break;

        case pace_status_trap0:
            cpuPrvPaceTrap0(cpu);
            break;

        case pace_status_trap8:
            cpuPrvPaceTrap8(cpu);
            break;

        case pace_status_return:
            cpuPrvPaceReturn(cpu);
            break;

        default:
            // This also encompasses CHK errors, TRAPV and other unhandled
            // exceptions
            cpuPrvPaceUnimplementedlInstruction(cpu);
            break;
    }
}

// In a JIT run the count holds the run's start, so the blocks run since are added: device reads see
// the time through the current instruction, as the interpreter shows it.
bool cpuExitStatsOn = [] {
    const char *v = getenv("FROND_EXIT_STATS");
    return v && *v && strcmp(v, "0") != 0;
}();
uint8_t cpuExitStatsTask = 8;
namespace {
struct ExitStats {
    uint64_t count[12] = {}, clocks[12] = {}, budget[12] = {};
    uint64_t budgetByTask[9] = {}, batches[9] = {};
    std::map<uint64_t, uint64_t> words;               // pc << 32 | word at interpret exits
    std::map<uint32_t, uint64_t> coldPcs, steppedPcs;  // pc
    std::map<uint32_t, uint64_t> abortPcs, abortSections;  // data aborts: pc, and the address's MB with the FSR in its low bits
    std::map<uint32_t, uint64_t> clockReads[2];       // [in a JIT run] pc of the reading instruction
};
ExitStats &cpuPrvExitStats() {
    static ExitStats s;
    return s;
}
}  // namespace

void cpuExitStatsBatch(unsigned task) {
    cpuExitStatsTask = uint8_t(task);
    cpuPrvExitStats().batches[task]++;
}

void cpuExitStatsNote(unsigned cause, uint32_t pc, uint32_t word, uint32_t clocks, uint32_t budget) {
    ExitStats &s = cpuPrvExitStats();
    s.count[cause]++;
    s.clocks[cause] += clocks;
    s.budget[cause] += budget;
    if (cause == 0) s.budgetByTask[cpuExitStatsTask]++;
    else if (cause == 3) s.words[uint64_t(pc) << 32 | word]++;
    else if (cause == 7) s.coldPcs[pc]++;
    else if (cause == 11) s.steppedPcs[pc]++;
    else if (cause == 5) {
        s.abortPcs[pc]++;
        s.abortSections[word]++;
    }
}

void cpuExitStatsReport(bool reset) {
    if (!cpuExitStatsOn) return;
    ExitStats &s = cpuPrvExitStats();
    cpuLateWaitsReport(reset);
    if (reset) {
        s = ExitStats();
        return;
    }
    static const char *const names[12] = {"budget end", "deadline", "slow path", "interpret", "fault", "data abort",
                                          "abort ended", "cold", "revalidated", "privilege", "swi", "stepped"};
    static const char *const tasks[9] = {"timer", "rtc", "lcd", "i2s", "pcm", "aux1", "aux2", "aux3", "request"};
    for (unsigned i = 0; i < 12; i++)
        if (s.count[i])
            fprintf(stderr, "exits, %s: %llu, clocks %llu, budget %llu\n", names[i], (unsigned long long)s.count[i],
                    (unsigned long long)s.clocks[i], (unsigned long long)s.budget[i]);
    for (unsigned i = 0; i < 9; i++)
        if (s.batches[i] || s.budgetByTask[i])
            fprintf(stderr, "batches set by %s: %llu, budget ends %llu\n", tasks[i], (unsigned long long)s.batches[i],
                    (unsigned long long)s.budgetByTask[i]);
    const auto top = [](const char *what, const auto &m, unsigned n, bool word) {
        std::vector<std::pair<uint64_t, uint64_t>> v;
        for (const auto &e : m) v.push_back({e.second, uint64_t(e.first)});
        std::sort(v.begin(), v.end(), [](const auto &a, const auto &b) { return a.first > b.first; });
        for (size_t i = 0; i < v.size() && i < n; i++) {
            if (word)
                fprintf(stderr, "%s %08x %08x: %llu\n", what, unsigned(v[i].second >> 32), unsigned(v[i].second),
                        (unsigned long long)v[i].first);
            else
                fprintf(stderr, "%s %08x: %llu\n", what, unsigned(v[i].second), (unsigned long long)v[i].first);
        }
    };
    top("interpret word", s.words, 40, true);
    top("cold pc", s.coldPcs, 15, false);
    top("stepped pc", s.steppedPcs, 15, false);
    top("data abort pc", s.abortPcs, 15, false);
    top("data abort MB and fsr", s.abortSections, 15, false);
    top("clock read, interpreter, pc", s.clockReads[0], 30, false);
    top("clock read, jit, run start pc", s.clockReads[1], 30, false);
}

uint32_t cpuCyclesInProgress(const ArmCpu* cpu) {
    if (unlikely(cpuExitStatsOn) && cpu->cyclesInProgress)
        cpuPrvExitStats().clockReads[cpu->costInJitRun ? 1 : 0][cpu->costInJitRun ? cpu->regs[REG_NO_PC] : cpu->curInstrPC]++;
    if (!cpu->cyclesInProgress) return 0;
    uint32_t cycles = *cpu->cyclesInProgress + cpu->jitHint.pending;
#ifdef FROND_DYNARMIC
    if (cpu->costInJitRun) cycles += jitRanThroughNow(cpu->jit);
#endif
    return cycles;
}

uint64_t cpuCoreCycles(const ArmCpu* cpu) { return cpu->costClock + cpuCyclesInProgress(cpu); }

ATTR_EMCC_NOINLINE uint32_t cpuCyclePace(struct ArmCpu *cpu, uint32_t cycles) {
    uint32_t cycleAcc = 0;
    CycleProgress progress(cpu, &cycleAcc);

    while (cycleAcc < cycles) {
        if (cpu->debugStub) {
            gdbStubReportPc(cpu->debugStub, paceGetPC(), false);
        }
        cpuPrvCyclePace(cpu);
        cycleAcc += cpu->paceCost;

        if (cpu->slowPath) break;
    }

    return cycleAcc;
}

ArmCpuStepView cpuStepView(ArmCpu *cpu) {
    return {cpu->regs, &cpu->flags, &cpu->SPSR, &cpu->Q, &cpu->T, &cpu->I, &cpu->F, &cpu->M, cpu->cp15ControlWord,
            &cpu->arm920Waiting, &cpu->waitingIrqs, &cpu->waitingFiqs, &cpu->exceptionSequence,
            &cpu->ic->arm920Prefetched};
}

bool cpuArm920AlignmentFaults(const ArmCpu *cpu) {
    return cpuPrvFastBlocksModel(cpu) && (*cpu->cp15ControlWord & 2);
}

void cpuArm920SetLean(ArmCpu *cpu, Arm920LeanPage page, Arm920LeanGuard guard, void *context) {
    if (!cpuPrvFastBlocksModel(cpu)) return;
    for (auto &e : cpu->mem->hostTlb.leanDeviceWrite) e = {};
    cpu->leanPage = page;
    cpu->leanGuard = guard;
    cpu->leanContext = context;
    // StrongARM's translated blocks cover registers only and its interpreter keeps both caches, unless it has late
    // charges (cpuSa1100SetLate), whose model keeps them as tags.
    if (cpu->model != ArmCpuModel::sa1100 || cpu->saLate) {
        cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->lean = page != nullptr;
        icacheArm920SetLeanWord(cpu->ic, page ? cpuPrvLeanStepWord : nullptr, cpu);
    }
    if (page && !cpu->leanCode) {
        cpu->leanCode = new Arm920CodeMap;
    }
    hostTlbFlush(&cpu->mem->hostTlb);
}

void cpuArm920LeanReset(ArmCpu *cpu) {
    if (!cpuPrvFastBlocksModel(cpu)) return;
    // StrongARM late charges: the model goes on from the caches as they are.
    if (cpu->saLate) cpuSa1100LateTake(cpu);
    auto *dc = cp15MMUArm920DataCache(cpu->cp15.cp15mmu);
    dc->mem = cpu->mem;
    for (auto &segment : dc->lines)
        for (auto &line : segment) dc->clean(line);
    dc->invalidate();
    icacheInval(cpu->ic);
    if (cpu->leanCode) cpuPrvCodeMapClear(cpu, cpu->leanCode);
    hostTlbFlush(&cpu->mem->hostTlb);
}

void cpuArm920LeanFlush(ArmCpu *cpu) { hostTlbFlush(&cpu->mem->hostTlb); }

#ifdef FROND_DYNARMIC
void cpuArm920PhysicalStore(ArmCpu* cpu, uint32_t address, uint32_t size) {
    if (!cpu->jitCode) return;
    while (size) {
        const uint32_t count = std::min(size, 4096u - (address & 4095u));
        cpuPrvArm920Stored(cpu, address, count);
        address += count;
        size -= count;
    }
}
#else
void cpuArm920PhysicalStore(ArmCpu*, uint32_t, uint32_t) {}
#endif

void cpuArm920SetLeanRead(ArmCpu *cpu, Arm920LeanRead read) { cpu->leanRead = read; }

void cpuArm920SetLeanWrite(ArmCpu *cpu, Arm920LeanWrite write) { cpu->leanWrite = write; }

void cpuArm920SetRamMirror(ArmCpu *cpu, uint32_t base, uint32_t size, uint32_t end, uint32_t bankSpan) {
    cpu->mirrorBase = base;
    cpu->mirrorSize = size && !(size & (size - 1)) ? size : 0;
    cpu->mirrorEnd = end;
    cpu->mirrorBankSpan = bankSpan;
}

bool cpuArm920LeanInJit(const ArmCpu *cpu) { return cpu->leanJit; }

// A DMA or other write over the whole page at pa.
void cpuArm920LeanStored(ArmCpu *cpu, uint32_t pa) { cpuPrvArm920Stored(cpu, pa & ~0xfffu, 0x1000); }

void cpuArm920LeanStoredBytes(ArmCpu *cpu, uint32_t pa, uint32_t size) {
    if (!size) size = 1;
    while (size) {
        const uint32_t room = 0x1000 - (pa & 0xfffu), part = size < room ? size : room;
        cpuPrvArm920Stored(cpu, pa, part);
        pa += part;
        size -= part;
    }
}

uint32_t cpuArm920LeanGeneration(const ArmCpu *cpu) { return cpu->mem->hostTlb.gen; }

uint64_t cpuArm920LeanCodeDrops(const ArmCpu *cpu) { return cpu->leanCodeDrops; }

uint32_t cpuArm920TakeJitAccessPc(ArmCpu *cpu) { return std::exchange(cpu->jitAccessPc, 0); }

void cpuArm920JitCharge(ArmCpu *cpu, uint32_t cycles, uint32_t span) {
    cpu->jitCharged += cycles;
    cpu->leanBudget = span;
}

uint32_t cpuArm920JitCharged(const ArmCpu *cpu) { return cpu->jitCharged; }

void cpuArm920SetJitSwiHalt(ArmCpu *cpu, uint32_t returnPc) { cpu->jitSwiHalt = returnPc; }

void cpuArm920SetJitMixedBlockKeys(ArmCpu *cpu, bool on) { cpu->jitMixedBlockKeys = on; }
bool cpuArm920JitMixedBlockKeys(const ArmCpu *cpu) { return cpu->jitMixedBlockKeys; }
void cpuArm920SetJitBlockCap(ArmCpu *cpu, uint32_t n) { cpu->jitBlockCap = n; }
uint32_t cpuArm920JitBlockCap(const ArmCpu *cpu) { return cpu->jitBlockCap; }

void cpuArm920SetJitFcseMva(ArmCpu *cpu, bool on) { cpu->jitFcseMva = on; }
bool cpuArm920JitFcseMva(const ArmCpu *cpu) { return cpu->jitFcseMva; }
void cpuSetJitWordHide(ArmCpu *cpu, bool on) { cpu->jitWordHide = on; }
bool cpuJitWordHide(const ArmCpu *cpu) { return cpu->jitWordHide; }
void cpuSetDelayWide(ArmCpu *cpu, bool on) { cpu->delayWide = on; }
uint32_t cpuDelayLive(const ArmCpu *cpu) { return cpu->delayLive(); }
void cpuSetJitXscaleKernelOps(ArmCpu *cpu, bool on) { cpu->jitXscaleKernelOps = on; }
bool cpuJitXscaleKernelOps(const ArmCpu *cpu) {
    static const bool on = [] {
        const char *v = getenv("FROND_JIT_XSCALE_KERNEL_OPS");
        return !v || strcmp(v, "0") != 0;
    }();
    return on && cpu->jitXscaleKernelOps;
}

bool cpuArm920UsrRegisters(const ArmCpu *cpu, uint32_t *sp, uint32_t *lr) {
    const unsigned mode = cpu->M & 31;
    const bool usr = mode == ARM_SR_MODE_USR || mode == ARM_SR_MODE_SYS;
    *sp = usr ? cpu->regs[13] : cpu->bank_usr.R13;
    *lr = usr ? cpu->regs[14] : cpu->bank_usr.R14;
    return true;
}

bool cpuArm920InterruptRaised(const ArmCpu *cpu) { return cpu->waitingIrqs || cpu->waitingFiqs; }

void cpuArm920SetJitAccessPcs(ArmCpu *cpu, const uint32_t *pcs, uint32_t count, bool startBlocks) {
    cpu->jitAccessPcs = pcs;
    cpu->jitAccessPcCount = count;
    cpu->jitAccessPcsStartBlocks = startBlocks;
}

uint32_t cpuArm920JitInstructionsNow(const ArmCpu *cpu) {
#ifdef FROND_DYNARMIC
    if (cpu->leanJit) return jitRanInstructionsNow(cpu->jit);
#endif
    return 0;
}

bool cpuArm920SetCodeHooks(ArmCpu *cpu, const uint32_t *pcs, uint32_t count) {
    if (!cpuPrvFastBlocksModel(cpu) || count > ARM920_MAX_CODE_HOOKS) return false;
    bool same = count == cpu->codeHookCount;
    for (uint32_t i = 0; same && i < count; ++i) same = cpu->codeHooks[i] == (pcs[i] & ~1u);
    if (same) return true;
    for (uint32_t i = 0; i < count; ++i) cpu->codeHooks[i] = pcs[i] & ~1u;
    cpu->codeHookCount = count;
#ifdef FROND_DYNARMIC
    // Translated code may run through a new hook's pc; it is compiled again with the hooks left out.
    if (cpu->jit && cpu->jitBlocks) jitClear(cpu->jit);
#endif
    return true;
}

bool cpuArm920CodeHookAt(const ArmCpu *cpu, uint32_t pc) {
    return cpu->codeHookCount && cpuPrvCodeHookAt(cpu, pc & ~1u);
}

bool cpuArm920SetExactStops(ArmCpu *cpu, const uint32_t *pcs, uint32_t count) {
    if ((cpu->model != ArmCpuModel::arm920t && cpu->model != ArmCpuModel::sa1100) ||
        count > ARM920_MAX_CODE_HOOKS) return false;
    for (uint32_t i = 0; i < count; ++i) cpu->exactStops[i] = pcs[i] & ~1u;
    cpu->exactStopCount = count;
    return true;
}

uint32_t cpuArm1136SkipDelay(ArmCpu* cpu, uint32_t delayPc, uint32_t budget) {
    const uint32_t pc = cpu->regs[REG_NO_PC];
    if ((delayPc & 31) || (pc != delayPc && pc != delayPc + 4) || budget < 4 ||
        cpu->model != ArmCpuModel::arm1136jfs || !cpu->privileged || cpu->T || cpu->slowPath ||
        cpu->arm920Waiting || cpu->modePace || cpu->nativeCallDepth || cpu->nativePc[0] || cpu->debugStub ||
        cpu->codeHookCount || cpu->earlyAudioHook || cpu->jitHint.pending || cpu->costMemory || cpu->ic->costOn ||
        (cpu->waitingIrqs && !cpu->I) || (cpu->waitingFiqs && !cpu->F) ||
        patchDispatchTailpatchPending(cpu->patchDispatch))
        return 0;

    const bool atBranch = pc != delayPc;
    if (atBranch && (cpu->flags & (ARM_SR_C | ARM_SR_Z)) != ARM_SR_C) return 0;
    if (cpu->regs[0] <= 2) return 0;

    // The line already passed this address space's fetch and permission checks.
    const auto* ic = cpu->ic;
    const auto& line = ic->cache[calculateIndex(delayPc)];
    if (line.revision != ic->revision || line.tag != calculateTag(delayPc) ||
        line.fetchKey != icacheFetchKey(ic, cpu->privileged))
        return 0;
    uint32_t words[2];
    std::memcpy(words, line.data, sizeof(words));
    if (words[0] != 0xe2500001 || words[1] != 0x8afffffd) return 0;

    // Stay in the same phase of the loop and leave the final subtraction to the CPU.
    const uint32_t passes = std::min(budget / 2, cpu->regs[0] - 1);
    const uint32_t value = cpu->regs[0] -= passes;
    cpu->flags = ARM_SR_C | (value & ARM_SR_N) | (value == 0x7fffffffu ? ARM_SR_V : 0);
    cpu->curInstrPC = atBranch ? delayPc : delayPc + 4;
    return cpuPrvEndBatch(cpu, passes * 2);
}

bool cpuArm920ExactSkipAllowed(const ArmCpu *cpu) {
    // The reasons cpuPrvCycleBody clears before it runs anything.
    constexpr uint32_t cleared = SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                 SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE;
    return cpu->model == ArmCpuModel::arm920t && !cpu->leanPage && !(cpu->slowPath & ~cleared) &&
           !cpu->arm920Waiting && !cpu->modePace && !cpu->nativeCallDepth && !cpu->nativePc[0] && !cpu->debugStub &&
           !cpu->T && !cpu->waitingFiqs && !patchDispatchTailpatchPending(cpu->patchDispatch);
}

bool cpuArm926CommitExactPoll(ArmCpu *cpu, uint32_t clocks, uint32_t branchPc, uint32_t r0, uint32_t nzcv) {
    constexpr uint32_t cleared = SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                                 SLOW_PATH_REASON_PACE_SYSCALL_BREAK | SLOW_PATH_REASON_INJECTED_CALL_DONE;
    if (cpu->model != ArmCpuModel::arm926ejs || cpu->leanPage || (cpu->slowPath & ~cleared) ||
        cpu->arm920Waiting || cpu->modePace || cpu->nativeCallDepth || cpu->nativePc[0] || cpu->debugStub ||
        cpu->T || cpu->waitingIrqs || cpu->waitingFiqs || cpu->codeHookCount ||
        cpu->ic->arm920Prefetched || icacheArm920ContinuationPending(cpu->ic) ||
        cpu->jitHint.pending || patchDispatchTailpatchPending(cpu->patchDispatch))
        return false;
#ifdef FROND_DYNARMIC
    if (cpu->jit && !cpu->jitLoopOnly) return false;
#endif
    cpuPrvClearSlowPath(cpu, cleared);
    cpu->regs[0] = r0;
    cpu->flags = nzcv;
    cpu->curInstrPC = branchPc;
    cpu->costClock += clocks;
    return true;
}

// A word of memory by its physical address, through the lean path's pages.
static bool cpuPrvPeekPhysical(ArmCpu *cpu, uint32_t pa, uint32_t *word) {
    bool counted;
    const uint8_t *page = cpu->leanPage ? cpu->leanPage(cpu->leanContext, pa & ~0xfffu, false, &counted) : nullptr;
    if (!page) return false;
    memcpy(word, page + (pa & 0xfffu), 4);
    return true;
}

bool cpuArm920ExactPeekFetch(ArmCpu *cpu, uint32_t va, uint32_t *word, uint32_t *pa) {
    const struct icache *ic = cpu->ic;
    // Late charges' steps fetch through the lean word too.
    if ((va & 3) || !ic->arm920 || ic->arm920Prefetched || ic->arm920ContinuationCount ||
        (ic->arm920LeanWord && !cpu->saLate))
        return false;
    const uint32_t mva = va < 0x02000000u && ic->fcsePid ? va | *ic->fcsePid : va;
    MMUTranslateResult r;
    if (!cpuPrvExactTranslate(cpu, mva, r)) return false;
    const bool mmuOn = cpu->memorySystem.mmu->transTablPA != MMU_DISABLED_TTP;
    // The fetch's own rule: cacheable with the MMU off.
    if (!ic->arm920Enabled || (mmuOn && !MMU_TRANSLATE_RESULT_CACHEABLE(r))) return false;
    *pa = MMU_TRANSLATE_RESULT_PA(r);
    // StrongARM late charges: the model has the tags and memory the words.
    if (cpu->saLate) return cpuSa1100LateFindLine(cpu, mva, false) >= 0 && cpuPrvPeekPhysical(cpu, *pa, word);
    const unsigned index = icacheArm920Find(ic, (mva >> 5) & 7, mva & ~31u);
    if (index == 64) return false;
    *word = ic->arm920Lines[(mva >> 5) & 7][index].words[(mva & 31) / 4];
    return true;
}

bool cpuArm920ExactPeekRead(ArmCpu *cpu, uint32_t va, uint32_t *pa, uint32_t *word, bool *cached) {
    if (va & 3) return false;
    const uint32_t mva = cpuPrvMva(cpu, va);
    MMUTranslateResult r;
    if (!cpuPrvExactTranslate(cpu, mva, r)) return false;
    auto *dc = cpu->arm920DataCache;
    if (dc->guard.active) return false;
    const bool enabled = *cpu->cp15ControlWord & 4;
    const bool cacheable = enabled && MMU_TRANSLATE_RESULT_CACHEABLE(r);
    const bool bufferable = MMU_TRANSLATE_RESULT_BUFFERABLE(r);
    *pa = MMU_TRANSLATE_RESULT_PA(r);
    *cached = false;
    if (cpu->saLate && enabled) {
        // The model's tags: the main cache's lines are bufferable, the mini cache's not.
        const int way = cpuSa1100LateFindLine(cpu, mva, true);
        if (way == -2) return false;
        if (way >= 0) {
            if (!cacheable || (way < 32) != bufferable) return false;
            *cached = true;
            return cpuPrvPeekPhysical(cpu, *pa, word);
        }
        if (cacheable) return false;
    } else if (enabled && dc->usesLines()) {
        const auto &segment = dc->lines[(mva >> 5) & 7];
        for (const auto &line : segment) {
            if (!line.valid || line.va != (mva & ~31u)) continue;
            // A hit that the access would take as a software error, or a line it would read from.
            if (!cacheable || line.bufferable != bufferable) return false;
            *word = line.words[(mva & 31) / 4];
            *cached = true;
            return true;
        }
        // A cacheable miss fills a line.
        if (cacheable) return false;
    }
    if (!cacheable && !bufferable) return true;
    // The bus access goes through the cache's check first, which a refusal would leave its guard on.
    return dc->check ? dc->check(dc->context, *pa, 4, false) : memIsBufferRange(dc->mem, *pa, 4, false);
}

bool cpuArm920PeekCachedData(ArmCpu *cpu, uint32_t va, uint32_t *word) {
    const uint32_t mva = cpuPrvMva(cpu, va & ~3u);
    const auto *dc = cpu->arm920DataCache;
    if (!dc || !dc->usesLines()) return false;
    for (const auto &line : dc->lines[(mva >> 5) & 7]) {
        if (!line.valid || line.va != (mva & ~31u)) continue;
        *word = line.words[(mva & 31) / 4];
        return true;
    }
    return false;
}

bool cpuSa1100PeekStableWord(ArmCpu* cpu, uint32_t va, uint32_t& word, bool store) {
    if (cpu->model != ArmCpuModel::sa1100 || (va & 3) || cpu->sa1100ReadBufferActive ||
        cpu->codeHookCount || cpu->earlyAudioHook || !(*cpu->cp15ControlWord & 4)) return false;
    const uint32_t mva = cpuPrvMva(cpu, va);
    auto* mmu = cpu->memorySystem.mmu;
    if (!mmuTlbLive(mmu, mva)) return false;
    const auto translation = store ? mmuTranslateCached<true>(mmu, mva, cpu->privileged)
                                   : mmuTranslateCached<false>(mmu, mva, cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(translation) || !MMU_TRANSLATE_RESULT_CACHEABLE(translation) ||
        !MMU_TRANSLATE_RESULT_BUFFERABLE(translation)) return false;
    const uint32_t pa = MMU_TRANSLATE_RESULT_PA(translation), offset = mva & 31u;
    const auto* cache = cpu->arm920DataCache;
    if (!cache->usesLines() || cache->guard.active) return false;
    const unsigned set = (mva >> 5) & 7;
    const unsigned way = arm920FindTag<32>(cache->tags[set], mva & ~31u);
    if (way == 64) return false;
    const auto& line = cache->lines[set][way];
    if (!line.valid || !line.bufferable || line.pa != (pa & ~31u) ||
        (store && (!(line.dirty & (1u << (offset / 16))) ||
                   !cache->check || !cache->check(cache->context, pa, 4, true)))) return false;
    word = line.words[offset / 4];
    return true;
}

bool cpuSa1100PeekUncachedWord(ArmCpu* cpu, uint32_t va, uint32_t pa) {
    if (cpu->model != ArmCpuModel::sa1100 || (va & 3) || cpu->sa1100ReadBufferActive) return false;
    const uint32_t mva = cpuPrvMva(cpu, va);
    MMUTranslateResult translation;
    if (!mmuInspectReadWithoutFill(cpu->memorySystem.mmu, mva, cpu->privileged, translation) ||
        MMU_TRANSLATE_RESULT_PA(translation) != pa ||
        MMU_TRANSLATE_RESULT_CACHEABLE(translation) || MMU_TRANSLATE_RESULT_BUFFERABLE(translation))
        return false;
    const auto* cache = cpu->arm920DataCache;
    if (cpu->saLate) return !cache->guard.active && cpuSa1100LateFindLine(cpu, mva, true) == -1;
    return !cache->guard.active && arm920FindTag(cache->tags[(mva >> 5) & 7], mva & ~31u) == 64;
}

bool cpuArm920PeekWord(ArmCpu *cpu, uint32_t va, uint32_t *word, uint32_t *pa) {
    // The lean and JIT loads' translation, with the current mode's permissions, of the MVA.
    const MMUTranslateResult r = mmuTranslateCached<false>(cpu->memorySystem.mmu, cpuPrvMva(cpu, va & ~3u), cpu->privileged);
    if (!MMU_TRANSLATE_RESULT_OK(r)) return false;
    *pa = MMU_TRANSLATE_RESULT_PA(r);
    if (!word) return true;
    bool counted;
    const uint8_t *page = cpu->leanPage ? cpu->leanPage(cpu->leanContext, *pa & ~0xfffu, false, &counted) : nullptr;
    if (!page) return false;
    memcpy(word, page + (*pa & 0xfffu), 4);
    return true;
}

bool cpuArm920WriteAllowed(ArmCpu *cpu, uint32_t va) {
    return MMU_TRANSLATE_RESULT_OK(mmuTranslateCached<true>(cpu->memorySystem.mmu, cpuPrvMva(cpu, va & ~3u), cpu->privileged));
}

bool cpuProcessPendingInterrupts(struct ArmCpu* cpu) {
    if (cpu->arm920Waiting) return false;
    if (cpu->waitingFiqs && !cpu->F) {
        cpuPrvException(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_FIQ, cpu->regs[REG_NO_PC] + 4,
                        ARM_SR_MODE_FIQ | ARM_SR_I | ARM_SR_F);
        return true;
    }
    if (cpu->waitingIrqs && !cpu->I) {
        const uint32_t fiqMask = cpu->separateIrqMask && cpu->F ? ARM_SR_F : 0;
        cpuPrvException(cpu, cpu->vectorBase + ARM_VECTOR_OFFT_IRQ, cpu->regs[REG_NO_PC] + 4,
                        ARM_SR_MODE_IRQ | ARM_SR_I | fiqMask);
        return true;
    }
    return false;
}

uint32_t cpuCycleAnyKind(struct ArmCpu *cpu, uint32_t cycles) {
    if (cpu->model == ArmCpuModel::cortexA8) return cpuCycleCortexA8(cpu, cycles, false);
    switch (cpuInterpreterKind(cpu)) {
        case ARM_MEMORY_SYSTEM_ARM920T: return cpuCycle<ARM_MEMORY_SYSTEM_ARM920T, false>(cpu, cycles);
        case ARM_MEMORY_SYSTEM_ARM710T: return cpuCycle<ARM_MEMORY_SYSTEM_ARM710T, false>(cpu, cycles);
        case ARM_MEMORY_SYSTEM_ARM1136JFS: return cpuCycle<ARM_MEMORY_SYSTEM_ARM1136JFS, false>(cpu, cycles);
        case ARM_MEMORY_SYSTEM_ARM926EJS: return cpuCycle<ARM_MEMORY_SYSTEM_ARM926EJS, false>(cpu, cycles);
        case ARM_MEMORY_SYSTEM_ARM925T: return cpuCycle<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu, cycles);
        case ARM_MEMORY_SYSTEM_MMU: return cpuCycle<ARM_MEMORY_SYSTEM_MMU, false>(cpu, cycles);
        default: return cpuCycle<ARM_MEMORY_SYSTEM_MPU, false>(cpu, cycles);
    }
}

static uint32_t cpuPrvCyclePureBody(struct ArmCpu *cpu) {
    if (cpu->arm920Waiting) return 0;
    const bool arm920 = cpuModelHasSplitCache(cpu->model);
    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_INSTRUCTION_SET_CHANGE | SLOW_PATH_REASON_RESCHEDULE |
                              SLOW_PATH_REASON_PACE_SYSCALL_BREAK |
                              SLOW_PATH_REASON_INJECTED_CALL_DONE);

    patchOnBeforeExecute(cpu->patchDispatch, cpu->regs);

    if (cpu->modePace)
        return cpuCyclePace(cpu, 1);
    else if (cpu->model == ArmCpuModel::cortexA8)
        return cpuCycleCortexA8(cpu, 1, true);
    else if (cpu->model == ArmCpuModel::arm1136jfs)
        return cpu->T ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM1136JFS, true>(cpu)
                      : cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM1136JFS, false>(cpu);
    else if (cpu->model == ArmCpuModel::arm926ejs)
        return cpu->T ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM926EJS, true>(cpu)
                      : cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM926EJS, false>(cpu);
    else if (cpuModelIsArm710(cpu->model))
        return cpu->T ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM710T, true>(cpu)
                      : cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM710T, false>(cpu);
    else if (cpu->model == ArmCpuModel::arm925t)
        return cpu->T ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM925T, true>(cpu)
                      : cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM925T, false>(cpu);
    else if (cpu->T)
        return arm920 ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM920T, true>(cpu)
               : (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU)
                   ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MMU, true>(cpu)
                   : cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MPU, true>(cpu);
    else
        return arm920 ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_ARM920T, false>(cpu)
               : (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU)
                   ? cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MMU, false>(cpu)
                   : cpuPrvCycleOne<ARM_MEMORY_SYSTEM_MPU, false>(cpu);
}

uint32_t cpuCyclePure(struct ArmCpu *cpu) { return cpuPrvEndBatch(cpu, cpuPrvCyclePureBody(cpu)); }

void cpuStartInjectedSyscall(struct ArmCpu *cpu, uint32_t syscall) {
    const uint8_t table = syscall >> 12;
    uint32_t tableAddr;
    if (!cpuPrvMemOpExGeneric<4, false>(cpu, &tableAddr, cpu->regs[9] - table, true, NULL))
        ERR("failed to dispatch syscall %#010x: unable to read table address\n", syscall);

    const uint32_t offset = syscall & 0xfff;
    uint32_t entryAddr;
    if (!cpuPrvMemOpExGeneric<4, false>(cpu, &entryAddr, tableAddr + offset, true, NULL))
        ERR("failed to dispatch syscall %#010x: unable to read entry point\n", syscall);

    cpu->modePace = false;
    cpuPrvSetReg(cpu, REG_NO_PC, entryAddr);

    cpu->regs[REG_NO_LR] = INJECTED_CALL_LR_MAGIC;
}

void cpuStartInjectedSyscall68k(struct ArmCpu *cpu, uint16_t syscall) {
    cpuPrvPaceSyscall(cpu, syscall);
    cpu->regs[REG_NO_LR] = INJECTED_CALL_LR_MAGIC;
}

void cpuFinishInjectedSyscall68k(struct ArmCpu *cpu) {
    uint_fast8_t fsr = 0;

    // restore r0 / state pointer from stack
    if (!cpuPrvMemOpGeneric<4, false>(cpu, &cpu->regs[0], cpu->regs[REG_NO_SP], cpu->privileged,
                                      &fsr))
        ERR("failed to restore r0 after injected PACE trap");

    paceSetPriviledged(cpu->privileged);
    paceSetStatePtr(cpu->regs[0]);

    if (!paceLoad68kState()) ERR("failed to reload m68k state after injected PACE trap");
}

void cpuIrq(struct ArmCpu *cpu, bool fiq, bool raise) {  // unraise when acknowledged

    if (fiq) {
        if (raise) {
            cpu->waitingFiqs++;
        } else if (cpu->waitingFiqs) {
            cpu->waitingFiqs--;
        } else {
            fprintf(stderr, "Cannot unraise FIQ when none raised");
        }
    } else {
        if (raise) {
            cpu->waitingIrqs++;
        } else if (cpu->waitingIrqs) {
            cpu->waitingIrqs--;
        } else {
            fprintf(stderr, "Cannot unraise IRQ when none raised");
        }
    }

    cpu->waitingEventsTotal = cpu->waitingFiqs + cpu->waitingIrqs;
    cpuUpdateSlowPath(cpu);
}

void cpuCoprocessorRegister(struct ArmCpu *cpu, uint8_t cpNum, struct ArmCoprocessor *coproc) {
    cpu->coproc[cpNum] = *coproc;
}

void cpuRestoreXscaleMmu(ArmCpu* cpu, uint32_t control, uint32_t ttb, uint32_t domains) {
    const auto& cp15 = cpu->coproc[15];
    const uint32_t savedR0 = cpu->regs[0];
    const uint32_t registers[] = {control, ttb, domains};
    for (unsigned reg = 3; reg > 0; --reg) {
        cpu->regs[0] = registers[reg - 1];
        cp15.regXfer(cpu, cp15.userData, false, false, 0, 0, reg, 0, 0);
    }
    cpu->regs[0] = savedR0;
    // The loader synchronises the new translation before branching to the OAL.
    cp15MMUCycle(cpu->cp15.cp15mmu);
    cp15MMUCycle(cpu->cp15.cp15mmu);
}

void cpuSetVectorAddr(struct ArmCpu *cpu, uint32_t adr) { cpu->vectorBase = adr; }

uint16_t cpuGetCPAR(struct ArmCpu *cpu) { return cpu->CPAR; }

void cpuEnableXscaleCparReadAlias(ArmCpu* cpu) { cp15MMUEnableXscaleCparReadAlias(cpu->cp15.cp15mmu); }

// Fast code is tagged with the iWMMXt permission bits of CPAR.
void cpuSetCPAR(struct ArmCpu *cpu, uint16_t cpar) {
#ifdef FROND_DYNARMIC
    if (cpu->jit) jitCparWritten(cpu->wmmx && ((cpu->CPAR ^ cpar) & 3));
#endif
    cpu->CPAR = cpar;
}

void cpuSetWmmx(struct ArmCpu *cpu, struct Pxa270wmmx *wmmx) {
    cpu->wmmx = wmmx;
    const char *mask = getenv("FROND_PXA270_IRQ_MASK");
    cpu->separateIrqMask = wmmx && mask && !strcmp(mask, "1");
    cpuUpdateSlowPath(cpu);
}

void cpuSetSeparateIrqMask(ArmCpu* cpu, bool separate) {
    cpu->separateIrqMask = separate;
    cpuUpdateSlowPath(cpu);
}

void cpuDropCodeWithTlb(ArmCpu* cpu) { cp15MMUDropCodeWithTlb(cpu->cp15.cp15mmu); }
void cpuSetEpocKernel(ArmCpu* cpu) { cpu->epocKernel = true; }
void cpuArm920EnableWait(ArmCpu* cpu) { cpu->arm920WaitEnabled = true; }
bool cpuArm920BeginWait(ArmCpu* cpu) {
    if (!cpu->arm920WaitEnabled) return false;
    cpu->arm920Waiting = true;
    cpuPrvSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
    return true;
}
bool cpuArm920Waiting(const ArmCpu* cpu) { return cpu->arm920Waiting; }
void cpuArm920EndWait(ArmCpu* cpu) { cpu->arm920Waiting = false; }

void cpuSetSleeping(struct ArmCpu *cpu) {
    cpu->sleeping = true;
    cpuUpdateSlowPath(cpu);
}

void cpuWakeup(struct ArmCpu *cpu) {
    cpu->sleeping = false;
    cpuUpdateSlowPath(cpu);
}

void cpuSetPid(struct ArmCpu *cpu, uint32_t pid) {
    // The host TLB and JIT data page table are keyed by VA. Decode lines are keyed by MVA.
    if (cpuPrvHasFcse(cpu) && pid != cpu->pid) {
        hostTlbFlushPid(&cpu->mem->hostTlb);
        if (cpu->xscale) {
            ++cpu->ic->epoch;  // End any interpreter run within the previous MVA line.
#ifdef FROND_DYNARMIC
            cpuPrvIdleForget(cpu);
#endif
        }
    }
    // The PXA310's translated code stays as on the other FCSE XScales (PID-tagged blocks, watched table lines);
    // only unwatched blocks go.
    if ((cpu->model == ArmCpuModel::pxa310 || cpu->model == ArmCpuModel::arm1136jfs) && cpu->pid != pid)
        icacheInvalGuest(cpu->ic);
    cpu->pid = pid;
}

uint32_t cpuJitCodeMva(const struct ArmCpu *cpu, uint32_t va) {
    return cpuPrvHasFcse(cpu) ? cpuPrvMva(cpu, va) : va;
}

uint32_t cpuGetPid(struct ArmCpu *cpu) { return cpu->pid; }

uint64_t cpuUndefinedTaken(const struct ArmCpu *cpu, uint32_t *pc, uint32_t *instr) {
    if (pc) *pc = cpu->undefinedPc;
    if (instr) *instr = cpu->undefinedInstr;
    return cpu->undefinedCount;
}

void cpuSetUndefinedHook(struct ArmCpu *cpu, void (*hook)(void *, uint32_t, uint32_t), void *context) {
    cpu->undefinedHook = hook;
    cpu->undefinedHookContext = context;
}

void cpuSetAbortLogLimit(struct ArmCpu *cpu, bool limited) { cpu->abortLogLimited = limited; }

void cpuSetSlowPath(struct ArmCpu *cpu, uint32_t reason) { cpu->slowPath |= reason; }

void cpuClearSlowPath(struct ArmCpu *cpu, uint32_t reason) { cpu->slowPath &= ~reason; }

uint32_t cpuGetSlowPathReason(struct ArmCpu *cpu) { return cpu->slowPath; }

void cpuSetBreakPaceSyscall(struct ArmCpu *cpu, uint16_t syscall) {
    cpu->breakPaceSyscall = syscall;
}

struct ArmMmu *cpuGetMMU(struct ArmCpu *cpu) {
    if (cpu->memorySystemKind != ARM_MEMORY_SYSTEM_MMU) {
        ERR("this system does not use a MMU");
    }

    return cpu->memorySystem.mmu;
}

struct ArmMpu *cpuGetMPU(struct ArmCpu *cpu) {
    if (cpu->memorySystemKind != ARM_MEMORY_SYSTEM_MPU) {
        ERR("this system does not use a MPU");
    }

    return cpu->memorySystem.mpu;
}

struct ArmMem *cpuGetMem(struct ArmCpu *cpu) { return cpu->mem; }

uint32_t cpuGetMemorySystemKind(struct ArmCpu *cpu) { return cpu->memorySystemKind; }

void cpuSetCortexA8SecureCall(ArmCpu* cpu, CortexA8SecureCall call, void* context) {
    cpu->a8SecureCall = call;
    cpu->a8SecureContext = context;
}

int cpuInterpreterKind(const struct ArmCpu *cpu) {
    if (cpuModelIsArm710(cpu->model)) return ARM_MEMORY_SYSTEM_ARM710T;
    if (cpuModelIsArmV6OrA8(cpu->model)) return ARM_MEMORY_SYSTEM_ARM1136JFS;
    if (cpu->model == ArmCpuModel::arm926ejs) return ARM_MEMORY_SYSTEM_ARM926EJS;
    if (cpu->model == ArmCpuModel::arm925t) return ARM_MEMORY_SYSTEM_ARM925T;
    return cpuModelHasSplitCache(cpu->model) ? ARM_MEMORY_SYSTEM_ARM920T : cpu->memorySystemKind;
}

void cpuAddM68kTrap0Handler(struct ArmCpu *cpu, uint32_t address, M68kTrapHandler handler) {
    (*cpu->m68kTrap0Handlers)[address] = handler;
}

void cpuRemoveM68kTrap0Handler(struct ArmCpu *cpu, uint32_t address) {
    cpu->m68kTrap0Handlers->erase(address);
}

bool cpuOriginalTg50PaceEntryForDiagnostic(ArmCpu* cpu) {
    if (!std::getenv("FROND_TG50_ORIGINAL_PACE_DIAGNOSTIC") || cpu->modePace || cpu->T ||
        cpu->regs[REG_NO_PC] != cpu->curInstrPC || cpu->curInstrPC != 0x20100064 ||
        cpu->regs[REG_NO_LR] != 0x20106468) return false;
    uint32_t pc;
    if (cpu->regs[0] > UINT32_MAX - 0x48 ||
        !cpuInspectRead(cpu, cpu->regs[0] + 0x44, &pc, sizeof(pc)) || pc != 0x20c1ed14)
        return false;
    const auto& region = cpu->mem->regions[REGION_ROM];
    auto* rom = static_cast<ArmRom*>(region.uD);
    if (!region.ub || !rom ||
        !pacePatchOriginalTg50EntryForDiagnostic(cpu->pacePatch, region.pa, romGetData(rom),
                                                romGetPeepholeBuffer(rom), romGetSize(rom)))
        return false;
    cpuInvalidateCodeCache(cpu);
    return true;
}

bool cpuIsModePace(struct ArmCpu *cpu) { return cpu->modePace; }

void cpuSetModePace(struct ArmCpu *cpu, bool modePace) { cpu->modePace = modePace; }

bool cpuIsThumb(struct ArmCpu *cpu) { return cpu->T; }

bool cpuHasPendingInterrupt(struct ArmCpu *cpu) { return cpu->waitingEventsTotal > 0; }

void cpuSetCurInstrPC(struct ArmCpu *cpu, uint32_t curInstrPC) { cpu->curInstrPC = curInstrPC; }

uint32_t cpuGetCurInstrPC(struct ArmCpu *cpu) { return cpu->curInstrPC; }

template <typename T>
void cpuSave(ArmCpu *cpu, T &savestate) {
    paceSave(savestate, cpu->pacePatch && cpu->pacePatch->hooksInRam);

    if (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        mmuSave(cpu->memorySystem.mmu, savestate);
        cp15MMUSave(cpu->cp15.cp15mmu, savestate);
    } else {
        mpuSave(cpu->memorySystem.mpu, savestate);
        cp15MPUSave(cpu->cp15.cp15mpu, savestate);
    }

    patchDispatchSave(cpu->patchDispatch, savestate);
    cpuCostSave(cpu, savestate);

    const uint32_t version = cpu->model == ArmCpuModel::cortexA8 ? 6 :
                             cpu->model == ArmCpuModel::arm1136jfs ? 5 :
                             cpu->model == ArmCpuModel::arm926ejs ? 4 : SAVESTATE_VERSION;
    auto chunk = savestate.GetChunk(ChunkType::cpu, version);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    cpu->DoSaveLoad(helper, version);
}

template <typename T>
void cpuLoad(ArmCpu *cpu, T &loader) {
    cpuClearNativeRuntime(cpu);
    gdbStubResetPace(cpu->debugStub);
    cpuPrvIdleForget(cpu);
#ifdef FROND_DYNARMIC
    spinForget(cpu->spin);
    blitForget(cpu);
#endif
    icacheInval(cpu->ic);

    paceLoad(loader);

    if (cpu->memorySystemKind == ARM_MEMORY_SYSTEM_MMU) {
        mmuLoad(cpu->memorySystem.mmu, loader);
        cp15MMULoad(cpu->cp15.cp15mmu, loader);
    } else {
        mpuLoad(cpu->memorySystem.mpu, loader);
        cp15MPULoad(cpu->cp15.cp15mpu, loader);
    }
    patchDispatchLoad(cpu->patchDispatch, loader);
    cpuCostLoad(cpu, loader);

    uint32_t version;
    const uint32_t maxVersion = cpu->model == ArmCpuModel::cortexA8 ? 6 :
                                cpu->model == ArmCpuModel::arm1136jfs ? 5 :
                                cpu->model == ArmCpuModel::arm926ejs ? 4 : SAVESTATE_VERSION;
    auto chunk = loader.GetChunkOrFail(ChunkType::cpu, maxVersion, "cpu", version);
    if (!chunk) return;

    if (version < 3 || (cpu->model == ArmCpuModel::arm1136jfs && version != 5) ||
        (cpu->model == ArmCpuModel::cortexA8 && version != 6)) {
        std::cerr << "not restoring incompatible CPU savestate version " << version << std::endl;
        loader.NotifyError();
        return;
    }

    LoadChunkHelper helper(*chunk);
    cpu->DoSaveLoad(helper, version);
    if (version >= 6) {
        bool bad = cpu->a8Timing.head > 15 || cpu->a8Timing.count > 16 || cpu->a8Timing.debt > 128;
        for (const auto* cache : {&cpu->a8Icache, &cpu->a8Dcache}) {
            for (auto index : cache->next) bad = bad || index >= CortexA8L1Cache::wayCount;
            for (const auto& set : cache->sets)
                for (const auto& line : set)
                    bad = bad || (line.physical == CortexA8L1Cache::invalid ? line.dirty :
                                  (line.physical & (CortexA8L1Cache::lineBytes - 1)) != 0);
        }
        if (bad) {
            loader.NotifyError();
            return;
        }
    }

    cpuPrvClearSlowPath(cpu, SLOW_PATH_REASON_NATIVE_PC | SLOW_PATH_REASON_NATIVE_FAULT);
    cpu->waitingEventsTotal = cpu->waitingFiqs + cpu->waitingIrqs;
    cpuUpdateSlowPath(cpu);
}

template <typename U>
void ArmCpu::DoSaveLoad(U &chunkHelper, uint32_t version) {
    chunkHelper.DoBuffer32(regs, sizeof(regs) >> 2)
        .DoBuffer32(extra_regs, sizeof(extra_regs) >> 2)
        .Do32(SPSR)
        .Do32(flags)
        .Do8(M)
        .Do32(curInstrPC)
        .Do(typename U::Pack16() << waitingIrqs << waitingFiqs)
        .Do16(CPAR)
        .Do32(vectorBase)
        .Do32(pid)
        .Do(typename U::BoolPack() << privileged << modePace << sleeping << Q << T << I << F);

    if (version > 0) chunkHelper.Do32(paceOffset);
    if (version > 1) chunkHelper.Do32(slowPath);
    if (version >= 4)
        chunkHelper.Do64(costClock).Do64(exceptionSequence).DoBool(arm920Waiting);
    if (version >= 5) {
        chunkHelper.Do32(armv6Status).Do32(armv6ExclusiveAddress).Do8(armv6ExclusiveSize);
        chunkHelper.DoBuffer32(vfpV2.singles.data(), version >= 6 ? 64 : 32)
            .Do32(vfpV2.fpscr).Do32(vfpV2.fpexc).Do32(vfpV2.fpinst).Do32(vfpV2.fpinst2);
    }

    if (version >= 6) {
        for (auto& clock : a8Timing.neon) chunkHelper.Do64(clock);
        chunkHelper.Do64(a8Timing.issueClock).Do32(a8Timing.nextPc).Do32(a8Timing.debt)
            .Do16(a8Timing.write).Do8(a8Timing.head).Do8(a8Timing.count);
        for (auto* cache : {&a8Icache, &a8Dcache}) {
            for (auto& index : cache->next) chunkHelper.Do8(index);
            for (auto& set : cache->sets)
                for (auto& line : set)
                    chunkHelper.Do32(line.physical).DoBool(line.dirty)
                        .DoBuffer32(line.words.data(), line.words.size());
        }
    }

    bank_usr.DoSaveLoad(chunkHelper);
    bank_svc.DoSaveLoad(chunkHelper);
    bank_abt.DoSaveLoad(chunkHelper);
    bank_und.DoSaveLoad(chunkHelper);
    bank_irq.DoSaveLoad(chunkHelper);
    bank_fiq.DoSaveLoad(chunkHelper);
}

template <typename T>
void cpuPrepareInjectedCall(struct ArmCpu *cpu, T &savestate) {
    cpuSave(cpu, savestate);
}

template <typename T>
void cpuFinishInjectedCall(struct ArmCpu *cpu, T &loader) {
    auto sleeping = cpu->sleeping;
    auto waitingIrqs = cpu->waitingIrqs;
    auto waitingFiqs = cpu->waitingFiqs;

    const auto nativeDepth = cpu->nativeCallDepth;
    const auto nativeSession = cpu->nativeSessionActive;
    const auto stackLower=cpu->nativeStackLower, stackUpper=cpu->nativeStackUpper;
    const auto stackOwnerAddress=cpu->nativeStackOwnerAddress, stackOwnerValue=cpu->nativeStackOwnerValue;
    const auto scratchBase = cpu->nativeScratchBase, scratchSize = cpu->nativeScratchSize;
    auto* scratchData = cpu->nativeScratchData;
    decltype(cpu->nativeCallbacks) callbacks;
    memcpy(callbacks, cpu->nativeCallbacks, sizeof(callbacks));
    cpuLoad(cpu, loader);
    memcpy(cpu->nativeCallbacks, callbacks, sizeof(callbacks));
    cpu->nativeCallDepth = nativeDepth;
    cpu->nativeSessionActive = nativeSession;
    cpu->nativeStackLower=stackLower; cpu->nativeStackUpper=stackUpper;
    cpu->nativeStackOwnerAddress=stackOwnerAddress; cpu->nativeStackOwnerValue=stackOwnerValue;
    cpu->nativeScratchBase = scratchBase; cpu->nativeScratchSize = scratchSize;
    cpu->nativeScratchData = scratchData;

    cpu->sleeping = sleeping;
    cpu->waitingIrqs = waitingIrqs;
    cpu->waitingFiqs = waitingFiqs;
    cpu->waitingEventsTotal = cpu->waitingFiqs + cpu->waitingIrqs;

    cpuUpdateSlowPath(cpu);
}

template void cpuSave<Savestate<ChunkType>>(ArmCpu *cpu, Savestate<ChunkType> &savestate);
template void cpuSave<SavestateProbe<ChunkType>>(ArmCpu *cpu, SavestateProbe<ChunkType> &savestate);
template void cpuLoad<SavestateLoader<ChunkType>>(ArmCpu *cpu, SavestateLoader<ChunkType> &loader);

template void cpuPrepareInjectedCall<Savestate<ChunkType>>(ArmCpu *cpu,
                                                           Savestate<ChunkType> &savestate);
template void cpuPrepareInjectedCall<SavestateProbe<ChunkType>>(
    ArmCpu *cpu, SavestateProbe<ChunkType> &savestate);
template void cpuFinishInjectedCall<SavestateLoader<ChunkType>>(ArmCpu *cpu,
                                                                SavestateLoader<ChunkType> &loader);

// Execution-thread observer; ownership follows this CPU instance.
void cpuSetEarlyAudioHook(ArmCpu* cpu,void (*hook)(ArmCpu*,void*,uint32_t,uint32_t),void* context,uint32_t ready,uint32_t dispose) {
    cpu->earlyAudioHook=hook;cpu->earlyAudioContext=context;
    cpu->earlyAudioFrom[0]=ready;cpu->earlyAudioFrom[1]=dispose;
}

void cpuGetInstructionFetchState(ArmCpu* cpu,uint32_t* state) {icacheGetFetchState(cpu->ic,state);}
bool cpuRestoreInstructionFetchState(ArmCpu* cpu,const uint32_t* state) {return icacheSetFetchState(cpu->ic,state);}

void cpuArm920SetIcacheIndexCompatibility(ArmCpu* cpu, bool enabled) {
    if (cpu->model == ArmCpuModel::arm920t)
        cp15MMUArm920SetIcacheIndexCompatibility(cpu->cp15.cp15mmu, enabled);
}

void cpuArm920SetMemoryCheck(ArmCpu* cpu, Arm920MemoryCheck check, void* context, bool coherent, bool ramSupported) {
    if (cpu->model != ArmCpuModel::arm920t && cpu->model != ArmCpuModel::arm926ejs &&
        !cpuModelIsStrongArm(cpu->model)) return;
    auto* dc = cp15MMUArm920DataCache(cpu->cp15.cp15mmu);
    dc->mem = cpu->mem;
    dc->check = check;
    dc->context = context;
    dc->coherent = coherent;
    dc->ramSupported = ramSupported;
}

void cpuArm920SetCheckWindows(ArmCpu* cpu, const uint32_t* windows) {
    if (cpu->model == ArmCpuModel::arm920t || cpu->model == ArmCpuModel::arm926ejs)
        cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->checkWindows = windows;
}
const Arm920DataGuard* cpuArm920DataGuardAt(ArmCpu* cpu) {
    if (cpu->model == ArmCpuModel::arm920t || cpu->model == ArmCpuModel::arm926ejs)
        return &cp15MMUArm920DataCache(cpu->cp15.cp15mmu)->guard;
    return nullptr;
}

Arm920DataGuard cpuArm920DataGuard(ArmCpu* cpu) {
    const auto* guard = cpuArm920DataGuardAt(cpu);
    return guard ? *guard : Arm920DataGuard{};
}

static bool cpuPrvArm920StateIdle(const ArmCpu* cpu) {
    if ((!cpuModelHasSplitCache(cpu->model) && !cpuModelIsArm710(cpu->model)) ||
        cpu->memorySystemKind != ARM_MEMORY_SYSTEM_MMU)
        return false;
    if (cpu->modePace || cpu->sleeping || cpu->earlyAudioHook) return false;
    if (cpu->nativePc[0] || cpu->nativePc[1] || cpu->nativeCallDepth || cpu->nativeSessionActive) return false;
    return true;
}

bool cpuArm710CostCapture(const ArmCpu* cpu, Arm710CostState& s) {
    if (!cpuModelIsArm710(cpu->model) || cpu->jitHint.pending) return false;
    s.cache = cpu->arm710Cache;
    s.clock = cpu->costClock;
    return true;
}

void cpuArm710CostApply(ArmCpu* cpu, const Arm710CostState& s) {
    cpu->arm710Cache = s.cache;
    cpu->costClock = s.clock;
    cpu->jitHint.pending = 0;
}

bool cpuArm920CaptureState(const ArmCpu* cpu, Arm920SavedState& s) {
    if (!cpuPrvArm920StateIdle(cpu)) return false;
    s.exceptionSequence = cpu->exceptionSequence;
    memcpy(s.regs, cpu->regs, sizeof(s.regs));
    memcpy(s.extraRegs, cpu->extra_regs, sizeof(s.extraRegs));
    const ArmBankedRegs* banks[] = {&cpu->bank_usr, &cpu->bank_svc, &cpu->bank_abt,
                                    &cpu->bank_und, &cpu->bank_irq, &cpu->bank_fiq};
    for (unsigned n = 0; n < 6; ++n) {
        s.banks[n][0] = banks[n]->R13; s.banks[n][1] = banks[n]->R14; s.banks[n][2] = banks[n]->SPSR;
    }
    s.spsr = cpu->SPSR;
    s.flags = cpu->flags;
    s.curInstrPC = cpu->curInstrPC;
    s.vectorBase = cpu->vectorBase;
    s.pid = cpu->pid;
    s.slowPath = cpu->slowPath;
    s.waitingIrqs = cpu->waitingIrqs;
    s.waitingFiqs = cpu->waitingFiqs;
    s.cpar = cpu->CPAR;
    s.mode = cpu->M;
    s.q = cpu->Q; s.t = cpu->T; s.i = cpu->I; s.f = cpu->F;
    s.privileged = cpu->privileged;
    s.waiting = cpu->arm920Waiting;
    s.waitEnabled = cpu->arm920WaitEnabled;
    cp15MMUArm920Capture(cpu->cp15.cp15mmu, s);
    mmuArm920Capture(cpu->memorySystem.mmu, s);
    icacheArm920Capture(cpu->ic, s);
    return true;
}

bool cpuArm920StateFits(const ArmCpu* cpu, const Arm920SavedState& s) {
    return cpuPrvArm920StateIdle(cpu) && s.cpar == cpu->CPAR && s.waitEnabled == cpu->arm920WaitEnabled &&
           (!s.waiting || s.waitEnabled) && !(s.t && cpuPrvArmOnly<ARM_KIND_ANY>(cpu));
}

void cpuArm920ApplyState(ArmCpu* cpu, const Arm920SavedState& s) {
    cpuSpinForget(cpu);
    cpu->exceptionSequence = s.exceptionSequence;
    memcpy(cpu->regs, s.regs, sizeof(s.regs));
    memcpy(cpu->extra_regs, s.extraRegs, sizeof(s.extraRegs));
    ArmBankedRegs* banks[] = {&cpu->bank_usr, &cpu->bank_svc, &cpu->bank_abt,
                              &cpu->bank_und, &cpu->bank_irq, &cpu->bank_fiq};
    for (unsigned n = 0; n < 6; ++n) {
        banks[n]->R13 = s.banks[n][0]; banks[n]->R14 = s.banks[n][1]; banks[n]->SPSR = s.banks[n][2];
    }
    cpu->SPSR = s.spsr;
    cpu->flags = s.flags;
    cpu->curInstrPC = s.curInstrPC;
    cpu->vectorBase = s.vectorBase;
    cpu->pid = s.pid;
    cpu->slowPath = s.slowPath;
    cpu->waitingIrqs = s.waitingIrqs;
    cpu->waitingFiqs = s.waitingFiqs;
    cpu->waitingEventsTotal = s.waitingIrqs + s.waitingFiqs;
    cpu->M = s.mode;
    cpu->Q = s.q; cpu->T = s.t; cpu->I = s.i; cpu->F = s.f;
    cpu->privileged = s.privileged;
    cpu->arm920Waiting = s.waiting;
    cp15MMUArm920Apply(cpu->cp15.cp15mmu, s);
    mmuArm920Apply(cpu->memorySystem.mmu, s);
    icacheArm920Apply(cpu->ic, s);
}

bool cpuSa1100CaptureState(const ArmCpu* cpu, Sa1100SavedState& s) {
    if (!cpuModelIsStrongArm(cpu->model) || cpu->jitHint.pending || !cpuArm920CaptureState(cpu, s)) return false;
    s.costClock = cpu->costClock;
    s.writeBuffer = cpu->sa1100WriteBuffer;
    s.clockSwitch = cpu->sa1100ClockSwitch;
    s.fullClock = cpu->sa1100FullClock;
    std::memcpy(s.instructionVictims, cpu->ic->sa1100Victim, sizeof(s.instructionVictims));
    cp15MmuSa1100Capture(cpu->cp15.cp15mmu, s);
    cpuSa1100LateCapture(cpu, s);
    return true;
}

void cpuSa1100ApplyState(ArmCpu* cpu, const Sa1100SavedState& s) {
    cpuArm920ApplyState(cpu, s);
    cpu->costClock = s.costClock;
    cpu->jitHint.pending = 0;
    cpu->sa1100WriteBuffer = s.writeBuffer;
    cpu->sa1100ClockSwitch = s.clockSwitch;
    cpu->sa1100FullClock = s.fullClock;
    cpu->ic->sa1100HasLines = false;
    for (const auto& set : s.instructionLines)
        for (const auto& line : set) cpu->ic->sa1100HasLines |= line.valid;
    std::memcpy(cpu->ic->sa1100Victim, s.instructionVictims, sizeof(s.instructionVictims));
    cpu->sa1100ReadBufferActive = false;
    for (const auto& buffer : s.readBuffers) cpu->sa1100ReadBufferActive |= buffer.count != 0;
    cp15MmuSa1100Apply(cpu->cp15.cp15mmu, s);
}

bool cpuJitSetExecutionCounts(ArmCpu* cpu, uint64_t blocks, uint64_t instructions) {
#ifdef FROND_DYNARMIC
    if (cpu->jit) {
        jitSetExecutionCounts(cpu->jit, blocks, instructions);
        return true;
    }
#endif
    (void)cpu; (void)blocks; (void)instructions;
    return false;
}

void cpuEmitArm920Diagnostic(const ArmCpu* cpu, const ArmDiagnosticSink& sink) {
    if (cpu->model != ArmCpuModel::arm920t || cpu->memorySystemKind != ARM_MEMORY_SYSTEM_MMU) return;
    sink.emit("registers", cpu->regs, 16);
    const uint32_t state[] = {uint32_t(cpu->flags | (cpu->Q ? ARM_SR_Q : 0) |
        (cpu->T ? ARM_SR_T : 0) | (cpu->I ? ARM_SR_I : 0) | (cpu->F ? ARM_SR_F : 0) | cpu->M),
        cpu->SPSR, cpu->pid, cpu->curInstrPC, cpu->vectorBase, uint32_t(cpu->privileged),
        uint32_t(cpu->sleeping), uint32_t(cpu->arm920WaitEnabled), uint32_t(cpu->arm920Waiting),
        cpu->waitingIrqs, cpu->waitingFiqs, cpu->waitingEventsTotal, cpu->slowPath,
        uint32_t(cpu->exceptionSequence), uint32_t(cpu->exceptionSequence >> 32)};
    sink.emit("cpu", state, sizeof(state)/4);
    // The current bank's R13/R14/SPSR live in registers/cpu, not its saved slot.
    const ArmBankedRegs* banks[] = {&cpu->bank_usr,&cpu->bank_svc,&cpu->bank_abt,
        &cpu->bank_und,&cpu->bank_irq,&cpu->bank_fiq};
    const uint32_t modes[] = {ARM_SR_MODE_USR,ARM_SR_MODE_SVC,ARM_SR_MODE_ABT,
        ARM_SR_MODE_UND,ARM_SR_MODE_IRQ,ARM_SR_MODE_FIQ};
    for (unsigned i=0;i<6;++i) {
        const auto& b = *banks[i];
        const uint32_t bank[] = {modes[i],b.R13,b.R14,b.SPSR};
        sink.emit("saved-bank",bank,4);
    }
    sink.emit("extra-r8-r12",cpu->extra_regs,5);
    cp15MMUEmitArm920Diagnostic(cpu->cp15.cp15mmu,sink);
    mmuEmitDiagnostic(cpu->memorySystem.mmu,sink);
}

