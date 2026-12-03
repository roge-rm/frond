// Chained steps (the block runner both engines use, and the quiet chain alone) against
// one-instruction steps, the path FROND_SH3_SINGLE_STEP gives the HP LX machine.
#include "sh3-test-memory.h"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <vector>

namespace {

constexpr uint32_t p1 = 0x80000000;
constexpr size_t memoryWords = 8192;  // 16 KB, so four ways of one cache set fit

struct Budget {
    unsigned cycles = 64;
    bool raiseInterrupt = false;
    Sh3::Cpu* cpu{};
    unsigned calls{};
};

Sh3::RunBudget chainBudget(Budget& budget) {
    return {&budget, [](void* context) {
        auto& budget = *static_cast<Budget*>(context);
        ++budget.calls;
        // An interrupt that turns up while the step works out its deadline.
        if (budget.raiseInterrupt && budget.cpu) {
            budget.cpu->setInterrupt(0x400, 15);
            budget.raiseInterrupt = false;
        }
        return budget.cycles;
    }, Sh3::RomLoop::none, true};
}

// One CPU that runs chained steps and a reference that runs one instruction a step.
struct Pair {
    Sh3Test::Memory<memoryWords> referenceMemory, memory;
    Sh3::Cpu reference{referenceMemory.bus(), true};
    Sh3::Cpu cpu{memory.bus(), true};
    bool fast;
    Budget budget;
    unsigned blockInstructions{};
    unsigned longestStep{};
    unsigned retired{}, referenceRetired{};

    explicit Pair(bool useFast) : fast(useFast) { budget.cpu = &cpu; }

    void word(uint32_t address, uint16_t value) {
        referenceMemory.words[(address & 0xffff) / 2] = memory.words[(address & 0xffff) / 2] = value;
    }
    void code(uint32_t address, const std::vector<uint16_t>& words) {
        for (unsigned i = 0; i < words.size(); ++i) word(address + 2 * i, words[i]);
    }
    void start(const Sh3::Registers& regs) {
        for (auto* each : {&reference, &cpu}) {
            Sh3Test::start(*each, regs.pc);
            each->setRegisters(regs);
        }
    }
    void setRegisters(const Sh3::Registers& regs) {
        reference.setRegisters(regs);
        cpu.setRegisters(regs);
    }

    // One chained step, then the reference catches up one instruction at a time. An exception
    // can end a chain after some retired instructions, so the reference steps those first.
    Sh3::StepResult step() {
        const auto result = cpu.step(fast, chainBudget(budget));
        blockInstructions += cpu.compiledInstructions();
        longestStep = std::max(longestStep, cpu.retiredInstructions());
        retired += cpu.retiredInstructions();
        unsigned cycles = 0;
        for (unsigned i = 0; i < cpu.retiredInstructions(); ++i) {
            assert(reference.step() == Sh3::StepResult::retired);
            cycles += reference.pipelineCycles();
            ++referenceRetired;
        }
        if (result == Sh3::StepResult::exception) {
            assert(reference.step() == Sh3::StepResult::exception);
            cycles += reference.pipelineCycles();
            assert(cpu.lastEvent() == reference.lastEvent());
        } else {
            assert(result == Sh3::StepResult::retired);
        }
        assert(cpu.pipelineCycles() == cycles);
        assert(retired == referenceRetired);
        check();
        return result;
    }
    void check() const {
        Sh3Test::same(cpu.registers(), reference.registers());
        assert(cpu.inDelaySlot() == reference.inDelaySlot());
        assert(memory.transfers == referenceMemory.transfers);
        assert(memory.words == referenceMemory.words);
        assert(cpu.mmu().sameTimingCache(reference.mmu()));
        // Exception and MMU registers, and TLB entry 0 of each set's ways.
        for (uint32_t address : {0xffffffd0u, 0xffffffd4u, 0xffffffd8u, 0xffffffe0u, 0xfffffff0u, 0xfffffff4u,
                                 0xfffffff8u, 0xfffffffcu, 0xf2000000u, 0xf3000000u, 0xf2000100u, 0xf3000100u}) {
            uint32_t mine, theirs;
            assert(cpu.mmu().readInternal(address, 4, mine) && reference.mmu().readInternal(address, 4, theirs));
            assert(mine == theirs);
        }
    }
};

// Loads and stores to four lines of one cache set reorder its ways inside a chain, a fifth
// line evicts one, and a post-increment load walks into the next set.
void loadsAndStoresInOneSet(bool useFast) {
    Pair pair(useFast);
    pair.code(p1 + 0x10, {
        0x6042,  // MOV.L @R4,R0
        0x7001,  // ADD #1,R0
        0x2502,  // MOV.L R0,@R5
        0x6142,  // MOV.L @R4,R1
        0x1611,  // MOV.L R1,@(4,R6)
        0x6275,  // MOV.W @R7+,R2
        0x4310,  // DT R3
        0x8bf7,  // BF to the first load
        0x6082,  // MOV.L @R8,R0
        0x2802,  // MOV.L R0,@R8
        0x7901,  // ADD #1,R9
        0x4310,  // DT R3
        0x8bf4,  // BF to the first load again
        0xaffe,  // BRA to itself
        0x0009,
    });
    Sh3::Registers regs{};
    regs.pc = p1 + 0x10;
    regs.sr = 0x40000000;
    regs.r[3] = 40;
    regs.r[4] = p1 + 0x0840;
    regs.r[5] = p1 + 0x1040;
    regs.r[6] = p1 + 0x1840 - 4;
    regs.r[7] = p1 + 0x2040;
    regs.r[8] = p1 + 0x2840;
    pair.start(regs);
    for (unsigned budget : {64u, 7u, 3u, 1024u}) {
        pair.budget.cycles = budget;
        regs.pc = p1 + 0x10;
        regs.r[3] = 40;
        regs.r[7] = p1 + 0x2040;
        pair.setRegisters(regs);
        for (unsigned i = 0; i < 400; ++i) assert(pair.step() == Sh3::StepResult::retired);
    }
    assert(!useFast || pair.blockInstructions > 0);
}

// The interrupt is taken at the next boundary in the chained CPU, and the reference takes it
// after the same instructions.
void interruptMidChain(bool useFast) {
    Pair pair(useFast);
    std::vector<uint16_t> body(24, 0x7101);  // ADD #1,R1
    body.push_back(0xafe6);                  // BRA back to the start
    body.push_back(0x0009);
    pair.code(p1, body);
    Sh3::Registers regs{};
    regs.pc = p1;
    regs.sr = 0x40000000;
    regs.vbr = p1 + 0x1000;
    pair.start(regs);
    pair.code(p1 + 0x1600, {0xaffe, 0x0009});  // Interrupt handler: BRA to itself
    for (unsigned i = 0; i < 8; ++i) assert(pair.step() == Sh3::StepResult::retired);

    pair.budget.raiseInterrupt = true;
    assert(pair.step() == Sh3::StepResult::retired);
    assert(!pair.budget.raiseInterrupt);
    pair.reference.setInterrupt(0x400, 15);
    assert(pair.step() == Sh3::StepResult::exception);
    assert(pair.cpu.registers().pc == p1 + 0x1600);
}

// A delay slot on a cold code line: the interrupt waits until the slot has run.
void interruptAfterDelaySlot(bool useFast) {
    Pair pair(useFast);
    pair.code(p1, {0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x0009, 0x7101, 0xa001});  // BRA +1 at the line end
    pair.code(p1 + 0x10, {0x7210, 0x0009, 0x0009, 0xaffe, 0x0009});                   // Slot ADD #16,R2
    Sh3::Registers regs{};
    regs.pc = p1;
    regs.sr = 0x40000000;
    regs.vbr = p1 + 0x1000;
    pair.code(p1 + 0x1600, {0xaffe, 0x0009});
    pair.start(regs);
    assert(pair.step() == Sh3::StepResult::retired);  // Warms the first line only

    // The step starts at the branch, and the interrupt turns up while it works out its deadline.
    regs.pc = p1 + 0xe;
    pair.setRegisters(regs);
    pair.budget.raiseInterrupt = true;
    assert(pair.step() == Sh3::StepResult::retired);
    assert(pair.cpu.inDelaySlot() && !pair.budget.raiseInterrupt);
    pair.reference.setInterrupt(0x400, 15);
    // Held off in the slot: the slot runs first, then the interrupt.
    assert(pair.step() == Sh3::StepResult::retired);
    assert(!pair.cpu.inDelaySlot() && pair.cpu.registers().r[2] == 16);
    assert(pair.step() == Sh3::StepResult::exception);
    assert(pair.cpu.registers().spc == p1 + 0x14);
}

// A first word that can't start a block, replaced by one that can.
void rejectedStartChanges(bool useFast) {
    Pair pair(useFast);
    pair.code(p1, {0x0483, 0x7101, 0x7101, 0xaffb, 0x0009});  // PREF @R4, two adds, BRA back
    Sh3::Registers regs{};
    regs.pc = p1;
    regs.sr = 0x40000000;
    regs.r[4] = p1 + 0x2040;
    pair.start(regs);
    for (unsigned i = 0; i < 6; ++i) assert(pair.step() == Sh3::StepResult::retired);
    const auto before = pair.blockInstructions;
    pair.setRegisters(regs);
    assert(pair.step() == Sh3::StepResult::retired);
    assert(pair.cpu.retiredInstructions() == 1);  // PREF alone

    pair.word(p1, 0x7201);  // ADD #1,R2
    pair.setRegisters(regs);
    assert(pair.step() == Sh3::StepResult::retired);
    assert(pair.cpu.registers().r[2] >= 1);
    assert(!useFast || pair.blockInstructions > before);
}

// Straight blocks of 7 to 10 instructions with deadlines just under, at and over their cycles.
void blocksNearDeadline(bool useFast) {
    for (unsigned length = 7; length <= 10; ++length) {
        for (unsigned budget = length - 1; budget <= length + 3; ++budget) {
            Pair pair(useFast);
            std::vector<uint16_t> body;
            for (unsigned i = 0; i < length; ++i) body.push_back(i % 3 == 2 ? 0x6113 : 0x7101);  // ADD, MOV R1,R1
            body.push_back(uint16_t(0xa000 | ((-int(length) - 2) & 0xfff)));                      // BRA to the start
            body.push_back(0x0009);
            pair.code(p1, body);
            Sh3::Registers regs{};
            regs.pc = p1;
            regs.sr = 0x40000000;
            pair.start(regs);
            pair.budget.cycles = budget;
            for (unsigned i = 0; i < 40; ++i) assert(pair.step() == Sh3::StepResult::retired);
            assert(!useFast || pair.blockInstructions > 0);
        }
    }
}

// A store into a later instruction of the running block: the chained CPU runs the new code.
// Each pass flips the two words at the target between ADD #1,R2 and ADD #1,R3.
void storeIntoOwnBlock(bool useFast) {
    for (uint32_t target : {p1 + 0x8, p1 + 0x10}) {
        Pair pair(useFast);
        pair.code(p1, {
            0x2502,  // MOV.L R0,@R5
            0x7101, 0x7101, 0x7101,  // ADD #1,R1
            0x7201, 0x7201,  // ADD #1,R2, rewritten when R5 is p1 + 8
            0x7101, 0x7101,
            0x7201, 0x7201,  // ADD #1,R2, rewritten when R5 is p1 + 16
            0xaff4,  // BRA to the start
            0x207a,  // XOR R7,R0
        });
        Sh3::Registers regs{};
        regs.pc = p1;
        regs.sr = 0x40000000;
        regs.r[0] = 0x73017301;
        regs.r[5] = target;
        regs.r[7] = 0x72017201 ^ 0x73017301;
        pair.start(regs);
        for (unsigned budget : {64u, 9u, 1024u}) {
            pair.budget.cycles = budget;
            for (unsigned i = 0; i < 60; ++i) assert(pair.step() == Sh3::StepResult::retired);
        }
        assert(pair.cpu.registers().r[3] > 0);
        assert(!useFast || pair.blockInstructions > 0);
    }
}

// The chain crosses into a code line that is a hit outside the most recently used way, and its
// first instruction is a load that misses. That instruction is left for the next step, after the
// interrupt that is due, so its code line keeps its place in the set until then. Either the
// block runs into the line, or a branch at its end goes to a block that starts there.
void failedOpAfterFetch(bool useFast) {
    for (bool viaBranch : {false, true}) {
        Pair pair(useFast);
        uint32_t line;
        if (!viaBranch) {
            line = p1 + 0x10;
            pair.code(p1, {0x7201, 0x6162, 0x7201, 0x7201, 0x7201, 0x7201, 0x7201, 0x7201});  // MOV.L @R6,R1
            pair.code(line, {0x6042, 0x7301, 0xaff4, 0x0009});  // MOV.L @R4,R0; ADD; BRA to the start
        } else {
            line = p1 + 0x20;
            pair.code(p1, {0x7201, 0x6162, 0x7201, 0x7201, 0x7201, 0x7201, 0xa008, 0x0009});  // BRA to the line
            pair.code(line, {0x6042, 0x7301, 0xafec, 0x0009});
        }
        Sh3::Registers regs{};
        regs.pc = p1;
        regs.sr = 0x40000000;
        regs.vbr = p1 + 0x1000;
        regs.r[4] = p1 + 0x2040;
        regs.r[6] = line + 0x800;  // Data in the code line's cache set
        pair.code(p1 + 0x1600, {0xaffe, 0x0009});
        pair.start(regs);
        for (unsigned i = 0; i < 30; ++i) assert(pair.step() == Sh3::StepResult::retired);

        regs.r[4] = p1 + 0x3040;  // A line not loaded yet
        pair.setRegisters(regs);
        pair.budget.raiseInterrupt = true;
        assert(pair.step() == Sh3::StepResult::retired);
        assert(!useFast || pair.cpu.registers().pc == line);
        pair.reference.setInterrupt(0x400, 15);
        assert(pair.step() == Sh3::StepResult::exception);
        assert(!useFast || pair.blockInstructions > 0);
    }
}

// One block entered from two paths with different pipeline states: after a load into R1 in a
// delay slot, its first op stalls on R1, after a NOP it doesn't. Its cycles are worked out
// again for whichever state it's entered from.
void blockEnteredAfterLoad(bool useFast) {
    Pair pair(useFast);
    pair.code(p1, {0xa01e, 0x6142});         // BRA to the block, slot MOV.L @R4,R1
    pair.code(p1 + 0x20, {0xa00e, 0x0009});  // BRA to the block, slot NOP
    pair.code(p1 + 0x40, {
        0x321c,  // ADD R1,R2
        0x7301,  // ADD #1,R3
        0xc801,  // TST #1,R0
        0x7001,  // ADD #1,R0
        0x89da,  // BT to the load path
        0xafe9,  // BRA to the NOP path
        0x0009,
    });
    Sh3::Registers regs{};
    regs.pc = p1;
    regs.sr = 0x40000000;
    regs.r[4] = p1 + 0x2040;
    pair.start(regs);
    for (unsigned budget : {64u, 5u, 9u, 1024u}) {
        pair.budget.cycles = budget;
        for (unsigned i = 0; i < 100; ++i) assert(pair.step() == Sh3::StepResult::retired);
    }
    assert(pair.cpu.registers().r[3] > 0);
    assert(!useFast || pair.blockInstructions > 0);
}

// Fast blocks go on past a BT or BF that isn't taken. Two side exits, taken on different
// passes, one right after a load and one with T changed after it, so a block stopped by a
// deadline after them works its cycles out with both not taken.
void sideExits(bool useFast) {
    Pair pair(useFast);
    pair.code(p1, {
        0x7001,  // ADD #1,R0
        0xc803,  // TST #3,R0
        0x6762,  // MOV.L @R6,R7
        0x8903,  // BT to the first ADD #1,R4 (side exit)
        0x387c,  // ADD R7,R8
        0xc801,  // TST #1,R0
        0x8b02,  // BF to the third ADD #1,R4 (side exit)
        0x0018,  // SETT
        0x7401,  // ADD #1,R4
        0x7401,
        0x7401,
        0x7901,  // ADD #1,R9
        0x6543,  // MOV R4,R5
        0xaff1,  // BRA to the start
        0x0009,
    });
    Sh3::Registers regs{};
    regs.pc = p1;
    regs.sr = 0x40000000;
    regs.r[6] = p1 + 0x2040;
    pair.start(regs);
    for (unsigned budget : {64u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 11u, 1024u}) {
        pair.budget.cycles = budget;
        for (unsigned i = 0; i < 80; ++i) assert(pair.step() == Sh3::StepResult::retired);
    }
    assert(pair.cpu.registers().r[4] > 0 && pair.cpu.registers().r[9] > 0);
    assert(!useFast || pair.blockInstructions > 0);
}

// A TRAPA handler in the style of the HP 360LX's: it reads TRA and EXPEVT, loads a TLB entry
// through PTEH and PTEL, updates TTB, masks and unmasks interrupts with LDC SR, and returns with
// RTE to user code in the page the entry maps. The register accesses, LDTLB, LDC SR and RTE run
// inside chains; an interrupt raised while it's masked is taken after the LDC that unmasks it.
void exceptionHandler(bool useFast) {
    Pair pair(useFast);
    constexpr uint32_t userVa = 0x00400000, userPhysical = 0x1000;
    pair.code(p1 + 0x100, {
        0x5071,  // MOV.L @(4,R7),R0: EXPEVT
        0x5170,  // MOV.L @(0,R7),R1: TRA
        0x1738,  // MOV.L R3,@(0x20,R7): PTEH
        0x1749,  // MOV.L R4,@(0x24,R7): PTEL
        0x0038,  // LDTLB
        0x517a,  // MOV.L @(0x28,R7),R1: TTB
        0x7101,  // ADD #1,R1
        0x171a,  // MOV.L R1,@(0x28,R7)
        0x450e,  // LDC R5,SR: interrupts masked
        0x7b01,  // ADD #1,R11
        0x460e,  // LDC R6,SR: unmasked, BL clear
        0x484e,  // LDC R8,SPC
        0x493e,  // LDC R9,SSR
        0x002b,  // RTE
        0x7c01,  // ADD #1,R12 in the slot
    });
    pair.code(p1 + userPhysical, {0x7a01, 0x7a01, 0x7a01, 0xc301});  // ADD #1,R10 three times, TRAPA #1
    pair.code(p1 + 0x600, {0xaffe, 0x0009});                         // Interrupt handler: BRA to itself
    Sh3::Registers regs{};
    regs.pc = p1 + 0x100;
    regs.sr = 0x700000f0;  // MD, RB, BL as on exception entry
    regs.vbr = p1;
    regs.r[3] = userVa;
    regs.r[4] = userPhysical | 0x17c;  // V, user read/write, 4 KB, cacheable, dirty
    regs.r[5] = 0x600000f0;
    regs.r[6] = 0x60000000;
    regs.r[7] = 0xffffffd0;
    regs.r[8] = userVa;
    regs.r[9] = 0;  // User mode, bank 0
    pair.start(regs);
    for (auto* each : {&pair.cpu, &pair.reference}) {
        Sh3::Translation fault;
        assert(each->mmu().writeInternal(0xffffffe0, 4, 5, {}, fault) && !fault.event);  // MMU on, TLB flushed
    }
    unsigned exceptions = 0;
    for (unsigned budget : {64u, 7u, 13u, 1024u}) {
        pair.budget.cycles = budget;
        for (unsigned i = 0; i < 120; ++i) exceptions += pair.step() == Sh3::StepResult::exception;
    }
    assert(exceptions > 20 && pair.cpu.registers().r[10] > 0 && pair.cpu.registers().r[12] > 0);
    assert(pair.longestStep >= 15);  // The whole handler in one step
    assert(!useFast || pair.blockInstructions > 0);

    // Raised in the handler while it's masked: held until LDC R6,SR, then taken by both.
    pair.budget.cycles = 64;
    while (pair.cpu.registers().pc != p1 + 0x100) pair.step();
    pair.budget.raiseInterrupt = true;
    assert(pair.step() == Sh3::StepResult::retired);
    pair.reference.setInterrupt(0x400, 15);
    for (unsigned i = 0; i < 20 && pair.cpu.registers().pc != p1 + 0x600; ++i) pair.step();
    assert(pair.cpu.registers().pc == p1 + 0x600 && pair.cpu.registers().spc == p1 + 0x116);
}

// Faults that end a chain: RTE, LDC SR or LDTLB reached in user mode after a few ADDs, or
// LDC SR or RTE in a branch's delay slot in privileged code. The handler reloads the TLB entry
// and returns to the code with RTE, so the faults repeat with warm lines.
enum class Fault { userRte, userLdcSr, userLdtlb, slotLdcSr, slotRte };

void faultInChain(bool useFast, Fault fault) {
    Pair pair(useFast);
    constexpr uint32_t userVa = 0x00400000, userPhysical = 0x1000, privilegedCode = p1 + 0x800;
    pair.code(p1 + 0x100, {
        0x1738,  // MOV.L R3,@(0x20,R7): PTEH
        0x1749,  // MOV.L R4,@(0x24,R7): PTEL
        0x0038,  // LDTLB
        0x7b01,  // ADD #1,R11
        0x460e,  // LDC R6,SR: BL clear
        0x484e,  // LDC R8,SPC
        0x493e,  // LDC R9,SSR
        0x002b,  // RTE
        0x0009,  // NOP
    });
    const bool user = fault == Fault::userRte || fault == Fault::userLdcSr || fault == Fault::userLdtlb;
    const uint16_t faulting = fault == Fault::userRte || fault == Fault::slotRte ? 0x002b :
                              fault == Fault::userLdtlb ? 0x0038 : 0x450e;
    const std::vector<uint16_t> body = user ? std::vector<uint16_t>{0x7a01, 0x7a01, 0x7a01, faulting, 0x0009}
                                            : std::vector<uint16_t>{0x7a01, 0x7a01, 0x7a01, 0xa002, faulting, 0x0009};
    pair.code(user ? p1 + userPhysical : privilegedCode, body);
    Sh3::Registers regs{};
    regs.pc = p1 + 0x100;
    regs.sr = 0x700000f0;  // MD, RB, BL as on exception entry
    regs.vbr = p1;
    regs.r[3] = userVa;
    regs.r[4] = userPhysical | 0x17c;  // V, user read/write, 4 KB, cacheable, dirty
    regs.r[6] = 0x60000000;
    regs.r[7] = 0xffffffd0;
    regs.r[8] = user ? userVa : privilegedCode;
    regs.r[9] = user ? 0 : 0x40000000;
    pair.start(regs);
    for (auto* each : {&pair.cpu, &pair.reference}) {
        Sh3::Translation translation;
        assert(each->mmu().writeInternal(0xffffffe0, 4, 5, {}, translation) && !translation.event);
    }
    unsigned exceptions = 0;
    for (unsigned budget : {64u, 5u, 7u, 13u, 1024u}) {
        pair.budget.cycles = budget;
        for (unsigned i = 0; i < 120; ++i) exceptions += pair.step() == Sh3::StepResult::exception;
    }
    assert(exceptions > 20 && pair.cpu.registers().r[10] > 20);
    assert(pair.cpu.lastEvent() == 0 || pair.cpu.lastEvent() == (user ? 0x180 : 0x1a0));
    // The handler and RTE in one step; in privileged code the ADDs and the branch too.
    assert(pair.longestStep >= (user ? 9u : 13u));
    assert(!useFast || pair.blockInstructions > 0);
}

// An interrupt held by BL or IMASK is taken right after an RTE whose SSR clears it, at the
// first instruction of the return address, with the RTE inside a chain.
void rteUnblocksInterrupt(bool useFast, bool imask) {
    Pair pair(useFast);
    const uint32_t masked = imask ? 0x400000f0 : 0x50000000;
    pair.code(p1 + 0x800, {
        0x7a01,  // ADD #1,R10
        0x7a01,  // ADD #1,R10
        0x002b,  // RTE to SPC with SSR: MD only
        0x7c01,  // ADD #1,R12 in the slot
    });
    pair.code(p1 + 0x900, {
        0x7d01,  // ADD #1,R13
        0x4e0e,  // LDC R14,SR: masked again
        0xaf7c,  // BRA back to 0x800
        0x0009,  // NOP
    });
    pair.code(p1 + 0x600, {0xaffe, 0x0009});  // Interrupt handler: BRA to itself
    Sh3::Registers regs{};
    regs.pc = p1 + 0x800;
    regs.sr = masked;
    regs.ssr = 0x40000000;
    regs.spc = p1 + 0x900;
    regs.vbr = p1;
    regs.r[14] = masked;
    pair.start(regs);
    for (unsigned i = 0; i < 100; ++i) assert(pair.step() == Sh3::StepResult::retired);
    const auto isMasked = [&] {
        const auto pc = pair.cpu.registers().pc;
        return (pc >= p1 + 0x904 && pc <= p1 + 0x906) || (pc >= p1 + 0x800 && pc <= p1 + 0x806);
    };
    pair.budget.cycles = 3;
    while (!isMasked()) assert(pair.step() == Sh3::StepResult::retired);
    assert((pair.cpu.registers().sr & 0x100000f0) == (masked & 0x100000f0));
    pair.budget.cycles = 64;
    pair.cpu.setInterrupt(0x400, 15);
    pair.reference.setInterrupt(0x400, 15);
    unsigned steps = 0;
    while (pair.step() == Sh3::StepResult::retired) assert(++steps < 10);
    assert(pair.cpu.registers().pc == p1 + 0x600 && pair.cpu.registers().spc == p1 + 0x900);
    assert(pair.cpu.lastEvent() == 0x400);
    assert(pair.longestStep >= 8);
}

// A translation held in the soft TLB, then a quiet PTEH write that changes the ASID or an MMUCR
// write that flushes the TLB, then a load from the same page in the same chain: it must fault.
void translationChangeInChain(bool useFast, bool flushTlb) {
    Pair pair(useFast);
    constexpr uint32_t userVa = 0x00400000, dataPhysical = 0x3000;
    // The handler for a TLB miss (ASID change) and for TLB invalid (flushed entry), event 0x040 both.
    for (uint32_t vector : {0x100u, 0x400u})
        pair.code(p1 + vector, {
            0x7b01,  // ADD #1,R11
            0x4c4e,  // LDC R12,SPC
            0x4d3e,  // LDC R13,SSR
            0x002b,  // RTE
            0x0009,  // NOP
        });
    pair.code(p1 + 0x800, {
        0x1758,                     // MOV.L R5,@(0x20,R7): PTEH, ASID 0
        0x1749,                     // MOV.L R4,@(0x24,R7): PTEL
        0x0038,                     // LDTLB
        0x6132,                     // MOV.L @R3,R1
        0x6132,                     // MOV.L @R3,R1
        0x7a01,                     // ADD #1,R10
        flushTlb ? uint16_t(0x1784)   // MOV.L R8,@(0x10,R7): MMUCR, TF
                 : uint16_t(0x1768),  // MOV.L R6,@(0x20,R7): PTEH, ASID 1
        0x6132,                     // MOV.L @R3,R1: TLB miss
        0x7a01,                     // ADD #1,R10, not reached
    });
    pair.word(p1 + dataPhysical, 0x1234);
    Sh3::Registers regs{};
    regs.pc = p1 + 0x800;
    regs.sr = 0x40000000;
    regs.vbr = p1;
    regs.r[3] = userVa;
    regs.r[4] = dataPhysical | 0x17c;  // V, user read/write, 4 KB, cacheable, dirty, not shared
    regs.r[5] = userVa;
    regs.r[6] = userVa | 1;
    regs.r[7] = 0xffffffd0;
    regs.r[8] = 5;
    regs.r[12] = p1 + 0x800;
    regs.r[13] = 0x40000000;
    pair.start(regs);
    for (auto* each : {&pair.cpu, &pair.reference}) {
        Sh3::Translation translation;
        assert(each->mmu().writeInternal(0xffffffe0, 4, 5, {}, translation) && !translation.event);
    }
    unsigned misses = 0, chained = 0;
    for (unsigned budget : {64u, 9u, 13u, 1024u}) {
        pair.budget.cycles = budget;
        for (unsigned i = 0; i < 80; ++i) {
            const auto from = pair.cpu.registers().pc;
            const auto result = pair.step();
            if (result == Sh3::StepResult::exception) misses += pair.cpu.lastEvent() == 0x040;
            // A load through the soft TLB and the write that changes it in one step.
            else if (from >= p1 + 0x800 && from <= p1 + 0x808 && pair.cpu.registers().pc == p1 + 0x80e)
                ++chained;
        }
    }
    const auto& now = pair.cpu.registers();
    assert(misses > 20 && (now.r[11] == misses || now.r[11] + 1 == misses));
    assert(now.r[10] == misses || now.r[10] == misses + 1);
    assert(chained > 10);
    assert(!useFast || pair.blockInstructions > 0);
}

}  // namespace

int main() {
    for (bool useFast : {false, true}) {
        loadsAndStoresInOneSet(useFast);
        interruptMidChain(useFast);
        interruptAfterDelaySlot(useFast);
        rejectedStartChanges(useFast);
        blocksNearDeadline(useFast);
        storeIntoOwnBlock(useFast);
        failedOpAfterFetch(useFast);
        blockEnteredAfterLoad(useFast);
        exceptionHandler(useFast);
        sideExits(useFast);
        for (auto fault : {Fault::userRte, Fault::userLdcSr, Fault::userLdtlb, Fault::slotLdcSr, Fault::slotRte})
            faultInChain(useFast, fault);
        for (bool imask : {false, true}) rteUnblocksInterrupt(useFast, imask);
        for (bool flushTlb : {false, true}) translationChangeInChain(useFast, flushTlb);
    }
    std::cout << "SH-3 quiet chain passed\n";
}
