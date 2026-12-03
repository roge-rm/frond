#include "hplx_machine.h"

#include <cassert>
#include <iostream>
#include <random>

namespace {

void same(const Sh3::Registers& a, const Sh3::Registers& b) {
    assert(a.r == b.r && a.bank == b.bank);
    assert(a.pc == b.pc && a.sr == b.sr && a.ssr == b.ssr && a.spc == b.spc);
    assert(a.gbr == b.gbr && a.vbr == b.vbr && a.mach == b.mach && a.macl == b.macl && a.pr == b.pr);
}

void integerOps() {
    constexpr uint16_t instructions[] = {
        0xe381, 0x6323, 0x0329, 0x7381, 0x332c, 0x332e, 0x332f, 0x3328, 0x332a, 0x332b,
        0x632b, 0x632a, 0x3320, 0x3322, 0x3323, 0x3326, 0x3327, 0x232c, 0x4311, 0x4315,
        0x8881, 0x2328, 0xc881, 0x2329, 0x232a, 0x232b, 0x6327, 0xc981, 0xca81, 0xcb81,
        0x4310, 0x232d, 0x6328, 0x6329, 0x632c, 0x632d, 0x632e, 0x632f, 0x4304, 0x4305,
        0x4324, 0x4325, 0x4300, 0x4320, 0x4301, 0x4321, 0x4308, 0x4318, 0x4328, 0x4309,
        0x4319, 0x4329, 0x432c, 0x432d, 0x0327, 0x232e, 0x232f, 0x3325,
        0x332d, 0x030a, 0x031a, 0x032a, 0x430a, 0x431a, 0x432a, 0x0028, 0x0048, 0x0058,
        0x0018, 0x0008, 0x2327, 0x0019, 0x3324, 0x3334, 0x0009, 0x431e, 0x0312,
    };
    Sh3::FastCode::Words words{};
    auto memory = Sh3::Bus{&words, [](void* context, uint32_t address, unsigned size, uint32_t& result) {
        const auto& words = *static_cast<Sh3::FastCode::Words*>(context);
        if (size != 2 || address / 2 >= words.size()) return false;
        result = words[address / 2];
        return true;
    }};
    auto jit = Sh3::makeFastCode();
    assert(jit);
    Sh3::Cpu cpu(memory, true);
    std::minstd_rand random(31673);
    const uint32_t values[] = {0, 1, 31, 32, 0x80000000, 0x7fffffff, 0xffffffff, 0xffffffe0};
    const auto check = [&](unsigned count) {
        for (unsigned trial = 0; trial < 24; ++trial) {
            Sh3::Registers expected{};
            expected.pc = 0x80000000;
            expected.sr = 0x60000000 | (random() & 0x303);
            for (auto& reg : expected.r) reg = trial < 8 ? values[random() % 8] : uint32_t(random()) * 7;
            expected.mach = random();
            expected.macl = random();
            expected.pr = random();
            cpu.setRegisters(expected);
            auto actual = cpu.registers();
            assert(jit->run(words, {}, count, actual));
            for (unsigned i = 0; i < count; ++i) assert(cpu.step() == Sh3::StepResult::retired);
            assert(actual.pc == cpu.registers().pc);
            if (actual.r != cpu.registers().r || actual.sr != cpu.registers().sr)
                std::cerr << "word=" << std::hex << words[0] << " trial=" << trial << '\n';
            same(actual, cpu.registers());
        }
    };
    for (const auto word : instructions) {
        words[0] = word;
        check(1);
    }
    for (unsigned block = 0; block < 512; ++block) {
        const unsigned count = 2 + random() % (words.size() - 1);
        for (unsigned i = 0; i < count; ++i) words[i] = instructions[random() % std::size(instructions)];
        check(count);
    }
    constexpr uint16_t branches[] = {0xaffd, 0xb002, 0x430b, 0x432b, 0x0323, 0x0303, 0x000b};
    for (const auto branch : branches) {
        words[0] = 0xe314;
        words[1] = branch;
        words[2] = 0x042a;  // STS PR,R4 observes the branch's link.
        check(3);
        words[2] = 0xe321;  // The target must be captured before this write to R3.
        check(3);
    }
    for (const uint16_t branch : {0x89fcu, 0x8bfcu, 0x8900u, 0x8b00u}) {
        words[1] = branch;
        words[0] = 0x0008;
        check(2);
        words[0] = 0x0018;
        check(2);
    }
    words[0] = 0x2212;  // A store must go through the CPU.
    Sh3::Registers state{};
    assert(!jit->run(words, {}, 1, state));
}

struct MappedFetch {
    enum class Dma { idle, modifyCode, fault };
    std::array<uint8_t, 16> code{};
    const Sh3::ReadMap map{{{{code.data(), 0, uint32_t(code.size()), UINT32_MAX}, {}}}};
    std::optional<Sh3::BusFault> fault;
    Dma dma{Dma::idle};
    unsigned reads{};
    unsigned transfers{};
    unsigned lastSize{};
    uint32_t lastAddress{};

    const Sh3::Bus bus{
        this,
        [](void* context, uint32_t address, unsigned size, uint32_t& value) {
            auto& memory = *static_cast<MappedFetch*>(context);
            ++memory.reads;
            return !memory.fault && memory.map.read(address, size, value);
        },
        nullptr,
        [](void* context, uint32_t address, unsigned size, bool write) {
            auto& memory = *static_cast<MappedFetch*>(context);
            assert(!write);
            ++memory.transfers;
            memory.lastAddress = address;
            memory.lastSize = size;
            if (memory.dma == Dma::modifyCode) memory.instruction(0, 0xe007);
            if (memory.dma == Dma::fault) memory.fault = Sh3::BusFault{0x100000, 1, false, true};
        },
        nullptr,
        nullptr,
        nullptr,
        &map,
        &fault,
    };
    Sh3::Cpu cpu{bus, true};

    void instruction(unsigned address, uint16_t opcode) {
        code[address] = uint8_t(opcode);
        code[address + 1] = uint8_t(opcode >> 8);
    }

    void cache(uint32_t value) {
        Sh3::Translation internalFault;
        assert(cpu.mmu().writeInternal(0xffffffec, 4, value, bus, internalFault) && !internalFault.event);
    }

    void accountFetch(uint32_t address) {
        const auto translation = cpu.mmu().translate(address, Sh3::Access::fetch, true);
        assert(!translation.event);
        cpu.mmu().accountBusAccess(bus, address, translation, 2, Sh3::Access::fetch);
    }
};

void mappedFetchTiming() {
    constexpr uint32_t p1 = 0x80000000, p2 = 0xa0000000;
    using Sh3::StepResult;
    MappedFetch fixture;
    auto& cpu = fixture.cpu;
    cpu.reset(p1);
    fixture.cache(1);
    for (unsigned offset = 0; offset < 8; offset += 2)
        fixture.instruction(offset, 0x0009);  // NOP

    // With no bus fault the CPU reads the map itself, so only faulted reads reach bus.read.
    fixture.dma = MappedFetch::Dma::modifyCode;
    assert(cpu.step() == StepResult::retired);
    assert(fixture.transfers == 1 && fixture.lastSize == 16 && fixture.reads == 0);
    assert(cpu.registers().r[0] == 7);

    fixture.dma = MappedFetch::Dma::idle;
    fixture.accountFetch(p2);
    assert(fixture.transfers == 2 && fixture.lastSize == 4);
    fixture.instruction(2, 0xe009);  // MOV #9,R0
    assert(cpu.step() == StepResult::retired);
    assert(fixture.transfers == 2 && fixture.reads == 0 && cpu.registers().r[0] == 9);
    fixture.accountFetch(p2 + 2);
    assert(fixture.transfers == 3 && fixture.lastAddress == 2 && fixture.lastSize == 2);

    fixture.cache(0);
    assert(cpu.step() == StepResult::retired);
    assert(fixture.transfers == 4 && fixture.lastAddress == 4 && fixture.lastSize == 4 && fixture.reads == 0);
    fixture.cache(9);
    assert(cpu.step() == StepResult::retired);
    assert(fixture.transfers == 5 && fixture.lastAddress == 0 && fixture.lastSize == 16 && fixture.reads == 0);

    cpu.reset(p1);
    fixture.cache(1);
    fixture.dma = MappedFetch::Dma::fault;
    assert(cpu.step() == StepResult::exception && cpu.lastEvent() == 0xe0);
    assert(fixture.transfers == 6 && fixture.reads == 1 && cpu.registers().r[0] == 0);
    assert(fixture.fault && fixture.fault->address == 0x100000 && fixture.fault->dma);

    auto registers = cpu.registers();
    registers.pc = p1;
    cpu.setRegisters(registers);
    assert(cpu.step() == StepResult::exception && cpu.lastEvent() == 0xe0);
    assert(fixture.transfers == 6 && fixture.reads == 2 && cpu.registers().r[0] == 0);
}

void mappedFetchDelayPrivilege() {
    constexpr uint32_t p1 = 0x80000000;
    using Sh3::StepResult;
    MappedFetch fixture;
    auto& cpu = fixture.cpu;
    fixture.instruction(0, 0x002b);  // RTE
    fixture.instruction(2, 0xe005);  // MOV #5,R0
    fixture.instruction(4, 0xe006);  // MOV #6,R0
    fixture.cache(1);
    Sh3::Registers registers{};
    registers.pc = p1;
    registers.spc = p1 + 4;
    registers.sr = 0x40000000;
    cpu.setRegisters(registers);
    assert(cpu.step() == StepResult::retired && cpu.inDelaySlot() && cpu.registers().sr == 0);
    assert(fixture.transfers == 1 && fixture.reads == 0);
    assert(cpu.step() == StepResult::retired && cpu.registers().pc == p1 + 4 && cpu.registers().r[0] == 5);
    assert(fixture.transfers == 1 && fixture.reads == 0);
    assert(cpu.step() == StepResult::exception && cpu.lastEvent() == 0xe0);
    assert(fixture.transfers == 1 && fixture.reads == 0 && cpu.registers().bank[0] == 5);
}

void hotLineTranslations() {
    using Sh3::Access;
    constexpr uint32_t ccr = 0xffffffec, pteh = 0xfffffff0, ptel = 0xfffffff4;
    constexpr uint32_t mmucr = 0xffffffe0, tea = 0xfffffffc;
    constexpr uint32_t va = 0x00100520, pa = 0x0c000120, asid = 7;
    constexpr uint32_t p1 = 0x80000000 | pa, p2 = 0xa0000000 | pa;

    Sh3::Mmu mmu;
    unsigned transfers = 0;
    const Sh3::Bus bus{&transfers, nullptr, nullptr, [](void* count, uint32_t, unsigned, bool) {
        ++*static_cast<unsigned*>(count);
    }};
    const auto write = [&](uint32_t reg, uint32_t value) {
        Sh3::Translation fault;
        assert(mmu.writeInternal(reg, 4, value, bus, fault) && !fault.event);
    };
    const auto read = [&](uint32_t reg) {
        uint32_t value;
        assert(mmu.readInternal(reg, 4, value));
        return value;
    };
    const auto account = [&](uint32_t address, Access access, bool privileged) {
        const auto translation = mmu.translate(address, access, privileged);
        assert(!translation.event);
        mmu.accountBusAccess(bus, address, translation, 2, access);
    };

    uint32_t physical;
    write(ccr, 1);
    assert(!mmu.hotLine<Access::fetch>(p1, true, physical));
    account(p1, Access::fetch, true);
    account(p2, Access::fetch, true);
    assert(mmu.hotLine<Access::fetch>(p1, true, physical) && physical == pa);
    assert(!mmu.hotLine<Access::fetch>(p1, false, physical));
    assert(!mmu.hotLine<Access::fetch>(p1 + 1, true, physical));
    assert(!mmu.hotLine<Access::fetch>(p2, true, physical));
    account(p2 + 2, Access::fetch, true);
    assert(transfers == 2);

    constexpr uint32_t conflict = p1 + 0x800;
    constexpr uint32_t conflictTag = 0xf0000000 | (2 << 11) | (p1 & 0x7f0);
    account(conflict, Access::fetch, true);
    assert(mmu.hotLine<Access::fetch>(conflict, true, physical) && physical == pa + 0x800);
    assert(!mmu.hotLine<Access::fetch>(p1, true, physical));
    write(conflictTag, 0);
    assert(!mmu.hotLine<Access::fetch>(conflict, true, physical));
    write(conflictTag, ((pa + 0x800) & ~0x3ffu) | 1);
    assert(mmu.hotLine<Access::fetch>(conflict, true, physical) && physical == pa + 0x800);
    account(p1, Access::fetch, true);
    assert(mmu.hotLine<Access::fetch>(p1, true, physical) && physical == pa && transfers == 3);

    write(pteh, (va & ~0x3ffu) | asid);
    write(ptel, (pa & ~0x3ffu) | 0x148);  // V, user read permission and cacheable.
    write(mmucr, 1);
    mmu.loadTlb();
    account(va, Access::read, false);
    assert(mmu.hotLine<Access::read>(va, false, physical) && physical == pa);
    for (unsigned i = 0; i < 2; ++i)
        assert(mmu.hotLine<Access::fetch>(va, false, physical) && physical == pa);

    write(pteh, asid + 1);
    write(tea, 0x12345678);
    assert(!mmu.hotLine<Access::fetch>(va, false, physical));
    assert(read(pteh) == asid + 1 && read(tea) == 0x12345678 && read(mmucr) == 1);
    write(pteh, asid);
    assert(mmu.hotLine<Access::fetch>(va, false, physical) && physical == pa);

    write(0xf3000000, 0x0c000108);  // Remove user access from TLB set 0, way 0.
    assert(!mmu.hotLine<Access::fetch>(va, false, physical));
    assert(mmu.hotLine<Access::fetch>(va, true, physical) && physical == pa);
    write(ccr, 9);
    assert(!mmu.hotLine<Access::fetch>(va, true, physical));
}

void cachedLiteral() {
    struct Memory {
        std::array<uint16_t, 8> words{0x0009, 0x9104, 0x7102, 0xc701, 0xaffb, 0x0009, 0, 0xff80};
        unsigned transfers{};
    } exactMemory, fastMemory;
    const auto read = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        if (size != 2 || address >= 16) return false;
        value = static_cast<Memory*>(opaque)->words[address / 2];
        return true;
    };
    const auto bus = [=](Memory& memory) -> Sh3::Bus {
        return {&memory, read, nullptr, [](void* opaque, uint32_t, unsigned, bool) {
                    ++static_cast<Memory*>(opaque)->transfers;
                }, read, nullptr, [](void* opaque, uint32_t address, Sh3::Bus::CodeLine& words) {
                    if (address) return false;
                    words = static_cast<Memory*>(opaque)->words;
                    return true;
                }};
    };
    Sh3::Cpu exact(bus(exactMemory), true), fast(bus(fastMemory), true);
    for (auto* cpu : {&exact, &fast}) {
        Sh3::Registers regs{};
        regs.pc = 0x80000000;
        regs.sr = 0x40000000;
        cpu->setRegisters(regs);
        Sh3::Translation fault;
        assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
        assert(cpu->step() == Sh3::StepResult::retired);
    }

    const auto jit = Sh3::makeFastCode();
    const Sh3::RunBudget budget{nullptr, [](void*) { return 24u; }};
    for (uint16_t literal : {uint16_t(0xff80), uint16_t(0x0040), uint16_t(0x3456)}) {
        exactMemory.words[7] = fastMemory.words[7] = literal;
        if (literal == 0x3456) {
            // Change the hot code and read the literal through a register.
            exactMemory.words[1] = fastMemory.words[1] = 0x6155;
            for (auto* cpu : {&exact, &fast}) {
                auto regs = cpu->registers();
                regs.r[5] = 0x8000000e;
                cpu->setRegisters(regs);
            }
        }
        assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
        assert(fast.compiledInstructions() + fast.shortPlanInstructions() == 5);
        unsigned cycles = 0;
        for (unsigned i = 0; i < fast.retiredInstructions(); ++i) {
            assert(exact.step() == Sh3::StepResult::retired);
            cycles += exact.pipelineCycles();
        }
        assert(fast.pipelineCycles() == cycles);
        assert(fastMemory.transfers == exactMemory.transfers);
        same(fast.registers(), exact.registers());
    }

    fast.setInterrupt(0x400, 15);
    exact.setInterrupt(0x400, 15);
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::exception);
    assert(exact.step() == Sh3::StepResult::exception);
    assert(fast.compiledInstructions() == 0);
    same(fast.registers(), exact.registers());
}

void shortPlan(bool cachePlan) {
    Sh3::Bus::CodeLine line{0x0009, 0x9104, 0x8d02, 0x3010, 0, 0, 0, 0xff80};
    const auto read = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        const auto& words = *static_cast<Sh3::Bus::CodeLine*>(opaque);
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    };
    Sh3::Bus bus{&line, read, nullptr, [](void*, uint32_t, unsigned, bool) {}, read, nullptr,
                 [](void* opaque, uint32_t address, Sh3::Bus::CodeLine& words) {
                     if (address) return false;
                     words = *static_cast<Sh3::Bus::CodeLine*>(opaque);
                     return true;
                 }};
    if (!cachePlan) bus.peekCodeLine = nullptr;
    Sh3::Cpu exact(bus, true), fast(bus, true);
    for (auto* cpu : {&exact, &fast}) {
        Sh3::Registers regs{};
        regs.pc = 0x80000000;
        regs.sr = 0x40000000;
        cpu->setRegisters(regs);
        Sh3::Translation fault;
        assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
        assert(cpu->step() == Sh3::StepResult::retired);
    }

    struct CountedCode : Sh3::FastCode {
        std::unique_ptr<Sh3::FastCode> jit = Sh3::makeFastCode();
        unsigned calls{};
        bool run(const Words& words, const Literals& literals, unsigned count, Sh3::Registers& regs,
                 unsigned readMask, Memory memory, bool* branchT) override {
            ++calls;
            return jit->run(words, literals, count, regs, readMask, memory, branchT);
        }
    } jit;
    unsigned budgetCycles = 24;
    const Sh3::RunBudget budget{&budgetCycles, [](void* opaque) { return *static_cast<unsigned*>(opaque); }};
    const auto check = [&](bool inputT, unsigned count, unsigned nativeCalls) {
        Sh3::Registers regs{};
        regs.pc = 0x80000002;
        regs.sr = 0x40000000 | unsigned(inputT);
        regs.r[0] = inputT ? 0 : 0x1234;
        exact.setRegisters(regs);
        fast.setRegisters(regs);
        const auto priorCalls = jit.calls;
        assert(fast.step(&jit, budget) == Sh3::StepResult::retired);
        assert(fast.retiredInstructions() == count && jit.calls == nativeCalls);
        assert(fast.compiledInstructions() == (nativeCalls != priorCalls ? count : 0));
        assert(fast.shortPlanInstructions() == (count > 1 && nativeCalls == priorCalls ? count : 0));
        unsigned cycles = 0;
        for (unsigned i = 0; i < count; ++i) {
            assert(exact.step() == Sh3::StepResult::retired);
            cycles += exact.pipelineCycles();
        }
        assert(fast.pipelineCycles() == cycles);
        assert(!fast.inDelaySlot());
        same(exact.registers(), fast.registers());
    };
    check(true, 3, 0);
    line[7] = 0x1234;
    check(false, 3, 0);
    check(true, 3, 0);
    budgetCycles = 1;
    check(false, 1, 0);
    budgetCycles = 24;
    line[3] = 0x7101;  // Change the slot on the same hot line.
    check(false, 3, 0);
    check(true, 3, 0);
}

void stopsAfterTwoCacheLines() {
    struct Memory {
        std::array<uint16_t, 24> words{};
        unsigned reads{};
    } memory;
    memory.words.fill(0x7101);  // ADD #1,R1
    memory.words[14] = 0xc700;  // MOVA as a late literal inside the second cache line.
    const auto peek = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        const auto& words = static_cast<Memory*>(opaque)->words;
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    };
    Sh3::Bus bus{&memory, [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        ++static_cast<Memory*>(opaque)->reads;
        const auto& words = static_cast<Memory*>(opaque)->words;
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    }, nullptr, [](void*, uint32_t, unsigned, bool) {}, peek, nullptr,
        [](void* opaque, uint32_t address, Sh3::Bus::CodeLine& line) {
            const auto& words = static_cast<Memory*>(opaque)->words;
            if (address / 2 + line.size() > words.size()) return false;
            for (unsigned i = 0; i < line.size(); ++i) line[i] = words[address / 2 + i];
            return true;
        }};
    Sh3::Cpu fast(bus, true);
    Sh3::Translation fault;
    assert(fast.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
    Sh3::Registers regs{};
    regs.sr = 0x40000000;
    for (const unsigned offset : {0u, 16u, 32u}) {
        regs.pc = 0x80000000 + offset;
        fast.setRegisters(regs);
        assert(fast.step() == Sh3::StepResult::retired);
    }
    auto jit = Sh3::makeFastCode();
    const Sh3::RunBudget budget{nullptr, [](void*) { return 24u; }};
    regs.pc = 0x80000002;
    fast.setRegisters(regs);
    const unsigned reads = memory.reads;
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
    assert(fast.compiledInstructions() == 15);
    assert(fast.registers().pc == 0x80000020 && fast.registers().r[1] == 14);
    assert(fast.registers().r[0] == 0x80000020);
    assert(fast.pipelineCycles() == 15 && memory.reads == reads);

    // The prefetched word is used for Exact fallback, without fetching it again.
    const Sh3::RunBudget oneCycle{nullptr, [](void*) { return 1u; }};
    memory.words[16] = 0x7102;
    assert(fast.step(jit.get(), oneCycle) == Sh3::StepResult::retired);
    assert(fast.compiledInstructions() == 0 && fast.registers().r[1] == 16);
    assert(fast.pipelineCycles() == 1 && memory.reads == reads);

    // A warm plan reuses its timing, but still checks opcodes on its second line.
    fast.setRegisters(regs);
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
    assert(fast.compiledInstructions() == 15 && fast.registers().r[1] == 14);
    memory.words[14] = 0x7103;
    fast.setRegisters(regs);
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
    assert(fast.compiledInstructions() == 15 && fast.registers().r[1] == 17);
    assert(fast.registers().r[0] == 0 && fast.pipelineCycles() == 15 && memory.reads == reads);

    // A plan that ran to the second line cannot skip a closer event.
    const Sh3::RunBudget twoCycles{nullptr, [](void*) { return 2u; }};
    fast.setRegisters(regs);
    assert(fast.step(jit.get(), twoCycles) == Sh3::StepResult::retired);
    assert(fast.shortPlanInstructions() == 2 && fast.registers().r[1] == 2);
    assert(fast.registers().pc == 0x80000006 && fast.pipelineCycles() == 2);
}

void laterLoadsUseUpdatedAddresses() {
    std::array<uint16_t, 16> words{
        0x0009, 0x6151, 0x6251, 0x6573, 0x6351, 0x0009, 0xaffe, 0x0009,
        0xff80, 0x007f, 0, 0, 0, 0, 0, 0x0009,
    };
    const auto peek = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        const auto& words = *static_cast<std::array<uint16_t, 16>*>(opaque);
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    };
    Sh3::Bus bus{&words, peek, nullptr, [](void*, uint32_t, unsigned, bool) {}, peek, nullptr,
        [](void* opaque, uint32_t address, Sh3::Bus::CodeLine& line) {
            const auto& words = *static_cast<std::array<uint16_t, 16>*>(opaque);
            if (address / 2 + line.size() > words.size()) return false;
            for (unsigned i = 0; i < line.size(); ++i) line[i] = words[address / 2 + i];
            return true;
        }};
    Sh3::Cpu exact(bus, true), fast(bus, true);
    auto jit = Sh3::makeFastCode();
    const Sh3::RunBudget budget{nullptr, [](void*) { return 24u; }};
    Sh3::Registers regs{};
    regs.sr = 0x40000000;
    regs.r[5] = 0x80000010;
    regs.r[7] = 0x80000012;
    for (auto* cpu : {&exact, &fast}) {
        Sh3::Translation fault;
        assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
        for (uint32_t pc : {0x80000000u, 0x8000001eu}) {
            regs.pc = pc;
            cpu->setRegisters(regs);
            assert(cpu->step() == Sh3::StepResult::retired);
        }
    }
    for (uint16_t value : {uint16_t{0xff80}, uint16_t{0x4321}}) {
        words[8] = value;
        regs.pc = 0x80000000;
        for (auto* cpu : {&exact, &fast}) cpu->setRegisters(regs);
        assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
        assert(fast.compiledInstructions() == 8 && fast.registers().pc == 0x8000000c);
        assert(fast.registers().r[3] == 0x007f);
        unsigned cycles = 0;
        for (unsigned i = 0; i < fast.retiredInstructions(); ++i) {
            assert(exact.step() == Sh3::StepResult::retired);
            cycles += exact.pipelineCycles();
        }
        assert(fast.pipelineCycles() == cycles);
        same(fast.registers(), exact.registers());
    }

    // A warmed block must discard its private results if its generated address faults.
    regs.r[7] |= 1;
    for (auto* cpu : {&exact, &fast}) cpu->setRegisters(regs);
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
    assert(fast.shortPlanInstructions() == 4 && fast.registers().pc == 0x80000008);
    unsigned cycles = 0;
    for (unsigned i = 0; i < fast.retiredInstructions(); ++i) {
        assert(exact.step() == Sh3::StepResult::retired);
        cycles += exact.pipelineCycles();
    }
    assert(fast.pipelineCycles() == cycles);
    same(fast.registers(), exact.registers());
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::exception);
    assert(exact.step() == Sh3::StepResult::exception);
    assert(fast.pipelineCycles() == exact.pipelineCycles() && fast.lastEvent() == exact.lastEvent());
    same(fast.registers(), exact.registers());
}

void gbrLoadsUseUpdatedBase() {
    std::array<uint16_t, 16> words{
        0x0009, 0x451e, 0xc500, 0x6603, 0x0712, 0xaffe, 0x0009, 0, 0xff80, 0x1234, 0, 0, 0, 0, 0, 0x0009,
    };
    const auto read = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        const auto& words = *static_cast<std::array<uint16_t, 16>*>(opaque);
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    };
    Sh3::Bus bus{&words, read, nullptr, [](void*, uint32_t, unsigned, bool) {}, read};
    Sh3::Cpu exact(bus, true), fast(bus, true);
    const auto jit = Sh3::makeFastCode();
    const Sh3::RunBudget budget{nullptr, [](void*) { return 24u; }};
    Sh3::Registers regs{};
    regs.sr = 0x40000000;
    regs.gbr = 0x80000012;
    regs.r[5] = 0x80000010;
    for (auto* cpu : {&exact, &fast}) {
        Sh3::Translation fault;
        assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
        for (uint32_t pc : {0x80000000u, 0x8000001eu}) {
            regs.pc = pc;
            cpu->setRegisters(regs);
            assert(cpu->step() == Sh3::StepResult::retired);
        }
    }
    for (bool misaligned : {false, true}) {
        regs.pc = 0x80000000;
        regs.r[5] = 0x80000010 | unsigned(misaligned);
        for (auto* cpu : {&exact, &fast}) cpu->setRegisters(regs);
        assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
        assert(fast.compiledInstructions() == (misaligned ? 0u : 7u));
        assert(fast.shortPlanInstructions() == (misaligned ? 2u : 0u));
        unsigned cycles = 0;
        for (unsigned i = 0; i < fast.retiredInstructions(); ++i) {
            assert(exact.step() == Sh3::StepResult::retired);
            cycles += exact.pipelineCycles();
        }
        assert(fast.pipelineCycles() == cycles);
        same(exact.registers(), fast.registers());
        if (misaligned) {
            assert(fast.step(jit.get(), budget) == Sh3::StepResult::exception);
            assert(exact.step() == Sh3::StepResult::exception);
            assert(fast.lastEvent() == exact.lastEvent());
            same(exact.registers(), fast.registers());
        } else {
            assert(fast.registers().r[6] == 0xffffff80 && fast.registers().r[7] == regs.r[5]);
        }
    }
}

void conditionalDelayKeepsInputT() {
    std::array<uint16_t, 8> words{};
    const auto read = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        const auto& words = *static_cast<std::array<uint16_t, 8>*>(opaque);
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    };
    Sh3::Bus bus{&words, read, nullptr, [](void*, uint32_t, unsigned, bool) {}, read};
    const auto jit = Sh3::makeFastCode();
    for (const uint16_t branch : {0x8d02u, 0x8f02u, 0x8d00u}) {
        for (const bool initialT : {false, true}) {
            for (unsigned cap : {2u, 3u}) {
                words[0] = 0x0009;
                words[1] = branch;
                words[2] = initialT ? 0x0008 : 0x0018;
                Sh3::Cpu exact(bus, true), fast(bus, true);
                for (auto* cpu : {&exact, &fast}) {
                    Sh3::Registers regs{};
                    regs.pc = 0x80000000;
                    regs.sr = 0x40000000 | unsigned(initialT);
                    cpu->setRegisters(regs);
                    Sh3::Translation fault;
                    assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
                    assert(cpu->step() == Sh3::StepResult::retired);
                }
                const Sh3::RunBudget budget{&cap, [](void* context) { return *static_cast<unsigned*>(context); }};
                assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
                assert(fast.compiledInstructions() == 0);
                assert(fast.shortPlanInstructions() == (cap == 3 ? 2u : 0u));
                unsigned cycles = 0;
                for (unsigned i = 0; i < fast.retiredInstructions(); ++i) {
                    assert(exact.step() == Sh3::StepResult::retired);
                    cycles += exact.pipelineCycles();
                }
                assert(fast.pipelineCycles() == cycles);
                assert(fast.inDelaySlot() == exact.inDelaySlot());
                same(exact.registers(), fast.registers());
            }
        }
    }
}

void delaySlotAtCacheLineBoundary() {
    using Memory = std::array<uint16_t, 16>;
    Memory words{};
    words[0] = 0x0009;
    words[7] = 0xa001;
    words[8] = 0xe12a;
    const auto read = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        const auto& words = *static_cast<Memory*>(opaque);
        if (size != 2 || address / 2 >= words.size()) return false;
        value = words[address / 2];
        return true;
    };
    Sh3::Bus bus{&words, read, nullptr, [](void*, uint32_t, unsigned, bool) {}, read};
    const auto jit = Sh3::makeFastCode();
    const Sh3::RunBudget budget{nullptr, [](void*) { return 24u; }};
    for (bool warmSlot : {false, true}) {
        Sh3::Cpu exact(bus, true), fast(bus, true);
        for (auto* cpu : {&exact, &fast}) {
            Sh3::Registers regs{};
            regs.pc = 0x80000000;
            regs.sr = 0x40000000;
            cpu->setRegisters(regs);
            Sh3::Translation fault;
            assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
            assert(cpu->step() == Sh3::StepResult::retired);
            if (warmSlot) {
                regs.pc = 0x80000010;
                cpu->setRegisters(regs);
                assert(cpu->step() == Sh3::StepResult::retired);
            }
            regs.pc = 0x8000000e;
            cpu->setRegisters(regs);
        }
        assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
        assert(fast.shortPlanInstructions() == (warmSlot ? 2u : 0u));
        assert(fast.inDelaySlot() == !warmSlot);
        unsigned cycles = 0;
        for (unsigned i = 0; i < fast.retiredInstructions(); ++i) {
            assert(exact.step() == Sh3::StepResult::retired);
            cycles += exact.pipelineCycles();
        }
        assert(fast.pipelineCycles() == cycles);
        same(fast.registers(), exact.registers());
    }
}

void chainsOnlyWithinDeadline() {
    // BRA to its own address with ADD #1,R1 in the delay slot.
    uint16_t words[] = {0xaffe, 0x7101};
    const auto peek = [](void* opaque, uint32_t address, unsigned size, uint32_t& value) {
        if (address >= 4 || size != 2) return false;
        value = static_cast<uint16_t*>(opaque)[address / 2];
        return true;
    };
    Sh3::Bus bus{words, peek, nullptr, [](void*, uint32_t, unsigned, bool) {}, peek};
    Sh3::Cpu exact(bus, true), fast(bus, true);
    Sh3::Registers regs{};
    regs.pc = 0x80000000;
    regs.sr = 0x40000000;
    for (auto* cpu : {&exact, &fast}) {
        cpu->setRegisters(regs);
        Sh3::Translation fault;
        assert(cpu->mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
        assert(cpu->step() == Sh3::StepResult::retired);
        cpu->setRegisters(regs);
    }

    // Three branches fit. The fourth would cross the supplied event deadline.
    unsigned deadlineChecks = 0;
    const Sh3::RunBudget budget{&deadlineChecks, [](void* opaque) {
        ++*static_cast<unsigned*>(opaque);
        return 10u;
    }, Sh3::RomLoop::none, true};
    auto jit = Sh3::makeFastCode();
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::retired);
    assert(fast.shortPlanInstructions() == 6 && deadlineChecks == 1);
    unsigned cycles = 0;
    for (unsigned i = 0; i < 6; ++i) {
        assert(exact.step() == Sh3::StepResult::retired);
        cycles += exact.pipelineCycles();
    }
    assert(fast.pipelineCycles() == cycles);
    same(fast.registers(), exact.registers());
    assert(fast.registers().r[1] == 3 && !fast.inDelaySlot());

    fast.setInterrupt(0x400, 15);
    assert(fast.step(jit.get(), budget) == Sh3::StepResult::exception);
    assert(fast.compiledInstructions() == 0 && fast.shortPlanInstructions() == 0 && deadlineChecks == 1);
}

void boardDeadlineChangesWithInput() {
    using Step = Sh7707::Soc::Step;
    for (bool useIrqPin : {false, true}) {
        std::vector<uint8_t> rom(48);
        rom[0] = 0xfe; rom[1] = 0xaf;    // BRA to itself
        rom[2] = 0x01; rom[3] = 0x72;    // ADD #1,R2
        rom[32] = 0x01; rom[33] = 0x21;  // MOV.W R0,@R1
        HpLx::Machine exact(HpLx::Board::spitfire, rom);
        HpLx::Machine fast(HpLx::Board::spitfire, rom, false, true, true);
        for (auto* machine : {&exact, &fast}) {
            auto& cpu = machine->soc().cpu();
            const auto programInterrupt = [&](uint32_t address, uint16_t value) {
                Sh3::Registers regs{};
                regs.pc = 0xa0000020;
                regs.sr = 0x40000000;
                regs.r[0] = value;
                regs.r[1] = address;
                cpu.setRegisters(regs);
                assert(machine->step() == Step::retired);
            };
            programInterrupt(0xa4000010, 2);  // Separate IRQ pins, one-cycle low-level IRQ0
            if (useIrqPin) {
                programInterrupt(0xa4000016, 15);
            } else {
                programInterrupt(0xa400001a, 15);  // ADC priority
            }
            Sh3::Registers regs{};
            regs.pc = 0x80000000;
            regs.sr = 0x40000000;
            cpu.setRegisters(regs);
            Sh3::Translation fault;
            assert(cpu.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
        }

        for (unsigned i = 0; i < 16 && !(fast.compiledInstructions() + fast.shortPlanInstructions()); ++i)
            assert(fast.step(32) == Step::retired);
        assert(fast.compiledInstructions() + fast.shortPlanInstructions() > 0);
        while (exact.ticks() < fast.ticks()) assert(exact.step() == Step::retired);
        assert(exact.ticks() == fast.ticks());
        same(exact.soc().cpu().registers(), fast.soc().cpu().registers());

        for (auto* machine : {&exact, &fast}) {
            if (useIrqPin) machine->soc().setIrq(0, false);
            else assert(machine->soc().io().write(0x04000090, 1, 0x68));  // Start ADC with IRQ enabled
        }
        const auto takeInterrupt = [](HpLx::Machine& machine, unsigned budget) {
            for (unsigned i = 0; i < 2048; ++i) {
                const auto result = machine.step(budget);
                if (result == Step::exception) return true;
                assert(result == Step::retired);
            }
            return false;
        };
        assert(takeInterrupt(exact, 1) && takeInterrupt(fast, 32));
        assert(exact.ticks() == fast.ticks());
        same(exact.soc().cpu().registers(), fast.soc().cpu().registers());
    }
}

}  // namespace

int main() {
    integerOps();
    mappedFetchTiming();
    mappedFetchDelayPrivilege();
    hotLineTranslations();
    cachedLiteral();
    shortPlan(true);
    shortPlan(false);
    delaySlotAtCacheLineBoundary();
    stopsAfterTwoCacheLines();
    laterLoadsUseUpdatedAddresses();
    gbrLoadsUseUpdatedBase();
    conditionalDelayKeepsInputT();
    chainsOnlyWithinDeadline();
    boardDeadlineChangesWithInput();
    std::cout << "SH-3 JIT differential passed\n";
}
