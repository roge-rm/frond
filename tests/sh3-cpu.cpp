#include "sh3_cpu.h"
#include "sh3_disasm.h"
#include "sh3_mmu.h"

#include <array>
#include <cassert>
#include <cstdint>

namespace {
constexpr uint32_t md = 0x40000000;
constexpr uint32_t rb = 0x20000000;
constexpr uint32_t bl = 0x10000000;
constexpr uint32_t t = 1;
constexpr uint32_t s = 2;
constexpr uint32_t pc = 0x80000100;
constexpr uint32_t vbr = 0x80001000;

struct Memory {
    std::array<uint8_t, 0x4000> bytes{};
    uint32_t blockedAddress = UINT32_MAX;
    uint32_t peripheralWord = 0;
    unsigned peripheralReads = 0;

    Sh3::Bus bus() {
        return {
            this,
            [](void* context, uint32_t address, unsigned size, uint32_t& value) {
                auto& memory = *static_cast<Memory*>(context);
                if (address == 0xffffff86 && size == 2) {
                    ++memory.peripheralReads;
                    value = memory.peripheralWord;
                    return true;
                }
                if (uint64_t(address) + size > memory.bytes.size() || address == memory.blockedAddress)
                    return false;
                value = memory.read(address, size);
                return true;
            },
            [](void* context, uint32_t address, unsigned size, uint32_t value) {
                auto& memory = *static_cast<Memory*>(context);
                if (address == 0xffffff86 && size == 2) {
                    memory.peripheralWord = value;
                    return true;
                }
                if (uint64_t(address) + size > memory.bytes.size() || address == memory.blockedAddress)
                    return false;
                memory.write(address, size, value);
                return true;
            },
        };
    }

    uint32_t read(uint32_t address, unsigned size) const {
        assert(uint64_t(address) + size <= bytes.size());
        uint32_t value = 0;
        for (unsigned byte = 0; byte < size; ++byte)
            value |= uint32_t(bytes[address + byte]) << (8 * byte);
        return value;
    }

    void write(uint32_t address, unsigned size, uint32_t value) {
        assert(uint64_t(address) + size <= bytes.size());
        for (unsigned byte = 0; byte < size; ++byte)
            bytes[address + byte] = uint8_t(value >> (8 * byte));
    }
};

struct Fixture {
    Memory memory;
    Sh3::Cpu cpu{memory.bus()};

    void instruction(uint32_t address, uint16_t word) { memory.write(address & 0x1fffffff, 2, word); }

    Sh3::Registers registers(uint32_t status = md, uint32_t address = pc) {
        Sh3::Registers regs{};
        regs.sr = status;
        regs.pc = address;
        regs.vbr = vbr;
        return regs;
    }

    const Sh3::Registers& execute(uint16_t word, const Sh3::Registers& state) {
        cpu.setRegisters(state);
        instruction(state.pc, word);
        assert(cpu.step() == Sh3::StepResult::retired);
        return cpu.registers();
    }
};

void arithmetic() {
    Fixture f;
    assert(f.cpu.registers().pc == 0xa0000000);
    assert(f.cpu.registers().sr == (md | rb | bl | 0xf0));
    auto r = f.registers(md | t);
    r.r[1] = 0xffffffff;
    const auto& result = f.execute(0x312e, r);  // ADDC R2,R1
    assert(result.r[1] == 0 && (result.sr & t));

    r.r[1] = 0x7fffffff;
    r.r[2] = 1;
    f.execute(0x312f, r);  // ADDV R2,R1
    assert(result.r[1] == 0x80000000 && (result.sr & t));

    r.r[1] = 0;
    r.r[2] = 0;
    f.execute(0x312a, r);  // SUBC R2,R1
    assert(result.r[1] == 0xffffffff && (result.sr & t));

    r.r[1] = 0x80000000;
    r.r[2] = 0xffffffe0;
    f.execute(0x412c, r);  // SHAD R2,R1
    assert(result.r[1] == 0xffffffff);
    f.execute(0x412d, r);  // SHLD R2,R1
    assert(result.r[1] == 0);

    r.sr = md;
    r.r[1] = 1;
    r.r[2] = 3;
    f.execute(0x3124, r);  // DIV1 R2,R1
    assert(result.r[1] == 0xffffffff && (result.sr & 0x100) && !(result.sr & t));

    r.r[1] = 0xfffffffe;
    r.r[2] = 3;
    f.execute(0x312d, r);  // DMULS.L R2,R1
    assert(result.mach == 0xffffffff && result.macl == 0xfffffffa);
    f.execute(0x3125, r);  // DMULU.L R2,R1
    assert(result.mach == 2 && result.macl == 0xfffffffa);

    r.r[1] = 0x200;
    r.r[2] = 0x202;
    r.macl = 1;
    f.memory.write(0x200, 2, 0xfffe);
    f.memory.write(0x202, 2, 3);
    f.execute(0x421f, r);  // MAC.W @R1+,@R2+
    assert(result.r[1] == 0x202 && result.r[2] == 0x204);
    assert(result.mach == 0xffffffff && result.macl == 0xfffffffb);

    r.sr = md | s;
    r.macl = 0x7fffffff;
    f.memory.write(0x200, 2, 1);
    f.execute(0x421f, r);
    assert(result.macl == 0x7fffffff);
}

void memoryOperations() {
    Fixture f;
    auto r = f.registers();
    r.r[1] = 0x80000200;
    f.memory.write(0x200, 1, 0x80);
    const auto& result = f.execute(0x6114, r);  // MOV.B @R1+,R1
    assert(result.r[1] == 0xffffff80);

    f.memory.write(0x200, 2, 0x8001);
    f.execute(0x6215, r);  // MOV.W @R1+,R2
    assert(result.r[1] == 0x80000202 && result.r[2] == 0xffff8001);

    f.execute(0x2116, r);  // MOV.L R1,@-R1
    assert(result.r[1] == 0x800001fc && f.memory.read(0x1fc, 4) == 0x80000200);

    f.memory.write(0x200, 1, 0);
    f.execute(0x411b, r);  // TAS.B @R1
    assert((result.sr & t) && f.memory.read(0x200, 1) == 0x80);

    const auto ramBase = r.r[1];
    r.r[1] = 0xffffff86;
    r.r[0] = 0x1122a500;
    f.execute(0x2101, r);  // MOV.W R0,@R1, unhandled P4 register goes to the bus.
    assert(f.memory.peripheralWord == 0xa500);
    f.execute(0x6211, r);  // MOV.W @R1,R2
    assert(result.r[2] == 0xffffa500 && f.memory.peripheralReads == 1);
    f.cpu.setRegisters(f.registers(md, 0xffffff86));
    assert(f.cpu.step() == Sh3::StepResult::exception && f.cpu.lastEvent() == 0xe0);
    assert(result.spc == 0xffffff86 && f.memory.peripheralReads == 1);

    r.r[1] = ramBase + 1;
    f.cpu.setRegisters(r);
    f.instruction(pc, 0x6216);  // MOV.L @R1+,R2, misaligned
    assert(f.cpu.step() == Sh3::StepResult::exception);
    assert(f.cpu.lastEvent() == 0x0e0 && result.spc == pc);
    assert(result.bank[1] == r.r[1] && result.bank[2] == 0);
    uint32_t tea = 0;
    assert(f.cpu.mmu().readInternal(0xfffffffc, 4, tea) && tea == r.r[1]);

    r.r[1] = 0x80000204;
    r.r[2] = 0x11223344;
    f.memory.blockedAddress = 0x200;
    f.cpu.setRegisters(r);
    f.instruction(pc, 0x2126);  // MOV.L R2,@-R1, failed bus write
    assert(f.cpu.step() == Sh3::StepResult::exception);
    assert(f.cpu.lastEvent() == 0x100 && result.spc == pc);
    assert(result.bank[1] == r.r[1] && result.bank[2] == r.r[2]);
}

void branches() {
    Fixture f;
    const auto& result = f.cpu.registers();
    f.cpu.setRegisters(f.registers());
    f.instruction(pc, 0xa003);      // BRA pc + 10
    f.instruction(pc + 2, 0x9100);  // MOV.W @(0,PC),R1 in the slot
    f.instruction(pc + 12, 0xbeef);
    assert(f.cpu.step() == Sh3::StepResult::retired && f.cpu.inDelaySlot());
    assert(result.pc == pc + 2);
    assert(f.cpu.step() == Sh3::StepResult::retired && !f.cpu.inDelaySlot());
    assert(result.pc == pc + 10 && result.r[1] == 0xffffbeef);

    f.cpu.setRegisters(f.registers(md | t));
    f.instruction(pc, 0x8f03);      // BF/S not taken
    f.instruction(pc + 2, 0xa002);  // BRA, legal after the not-taken BF/S
    f.instruction(pc + 4, 0x0009);
    assert(f.cpu.step() == Sh3::StepResult::retired && !f.cpu.inDelaySlot());
    assert(f.cpu.step() == Sh3::StepResult::retired && f.cpu.inDelaySlot());
    assert(f.cpu.step() == Sh3::StepResult::retired && result.pc == pc + 10);

    f.cpu.setRegisters(f.registers());
    f.instruction(pc, 0xb003);      // BSR pc + 10
    f.instruction(pc + 2, 0x000b);  // RTS is slot-illegal
    assert(f.cpu.step() == Sh3::StepResult::retired && result.pr == pc + 4);
    assert(f.cpu.step() == Sh3::StepResult::exception && !f.cpu.inDelaySlot());
    assert(f.cpu.lastEvent() == 0x1a0 && result.spc == pc && result.pc == vbr + 0x100);

    auto r = f.registers();
    r.r[1] = 0x80000201;
    f.cpu.setRegisters(r);
    f.instruction(pc, 0x410b);      // JSR @R1
    f.instruction(pc + 2, 0x7101);  // ADD #1,R1 cannot change the latched target.
    assert(f.cpu.step() == Sh3::StepResult::retired && f.cpu.inDelaySlot());
    assert(f.cpu.step() == Sh3::StepResult::retired && result.pc == r.r[1]);
    assert(result.r[1] == r.r[1] + 1);
    assert(f.cpu.step() == Sh3::StepResult::exception && f.cpu.lastEvent() == 0xe0);
    assert(result.spc == r.r[1] && result.pc == vbr + 0x100 && result.pr == pc + 4);
}

void exceptionsAndInterrupts() {
    Fixture f;
    const auto& result = f.cpu.registers();
    auto r = f.registers(0, 0x100);
    r.r[1] = 0x12;
    r.bank[1] = 0x35;
    f.cpu.setRegisters(r);
    f.instruction(r.pc, 0xc342);  // TRAPA #0x42
    assert(f.cpu.step() == Sh3::StepResult::exception);
    assert(f.cpu.lastEvent() == 0x160 && result.spc == 0x102 && result.ssr == 0);
    assert(result.pc == vbr + 0x100 && (result.sr & (md | rb | bl)) == (md | rb | bl));
    assert(result.r[1] == 0x35 && result.bank[1] == 0x12);
    uint32_t event;
    assert(f.cpu.mmu().readInternal(0xffffffd0, 4, event) && event == 0x108);
    assert(f.cpu.mmu().readInternal(0xffffffd4, 4, event) && event == 0x160);

    f.instruction(result.pc, 0x002b);      // RTE
    f.instruction(result.pc + 2, 0x7101);  // ADD #1,R1, using the restored bank
    assert(f.cpu.step() == Sh3::StepResult::retired && f.cpu.inDelaySlot());
    assert(f.cpu.step() == Sh3::StepResult::retired && result.pc == 0x102);
    assert(result.sr == 0 && result.r[1] == 0x13 && result.bank[1] == 0x35);

    f.execute(0x411e, r);  // LDC R1,GBR is allowed in user mode
    assert(result.gbr == 0x12);
    f.instruction(r.pc + 2, 0x0038);  // LDTLB is privileged
    assert(f.cpu.step() == Sh3::StepResult::exception && f.cpu.lastEvent() == 0x180);
    assert(result.spc == r.pc + 2);

    f.cpu.setRegisters(f.registers(md | 0x30));
    f.instruction(pc, 0xa003);
    f.instruction(pc + 2, 0x7110);
    assert(f.cpu.step() == Sh3::StepResult::retired);
    f.cpu.setInterrupt(0x400, 4);
    assert(f.cpu.step() == Sh3::StepResult::retired && result.r[1] == 0x10);
    assert(f.cpu.step() == Sh3::StepResult::exception);
    assert(result.pc == vbr + 0x600 && result.spc == pc + 10 && result.bank[1] == 0x10);
    assert(f.cpu.lastEvent() == 0x400);
    f.cpu.clearInterrupt();

    f.cpu.setRegisters(f.registers(md | 0x30));
    f.instruction(pc, 0x001b);  // SLEEP
    assert(f.cpu.step() == Sh3::StepResult::retired);
    f.cpu.setInterrupt(0x400, 3);
    assert(f.cpu.step() == Sh3::StepResult::sleeping);
    f.cpu.setInterrupt(0x400, 4);
    assert(f.cpu.step() == Sh3::StepResult::exception && result.spc == pc + 2);
    f.cpu.clearInterrupt();

    f.cpu.setRegisters(f.registers(md | bl | 0xf0));
    f.instruction(pc, 0x0009);
    f.cpu.setInterrupt(0x1c0, 0x1c0, 16);
    assert(f.cpu.step() == Sh3::StepResult::retired);  // BL masks the NMI.
    f.cpu.setInterrupt(0x1c0, 0x1c0, 16, true);  // The board's BLMSK override.
    assert(f.cpu.step() == Sh3::StepResult::exception && f.cpu.lastEvent() == 0x1c0);
    assert(result.spc == pc + 2 && result.pc == vbr + 0x600);

    f.cpu.setRegisters(f.registers());
    f.cpu.setInterrupt(0x3c0, 0x400, 1);
    assert(f.cpu.step() == Sh3::StepResult::exception);
    assert(f.cpu.mmu().readInternal(0xffffffd8, 4, event) && event == 0x3c0);  // INTEVT
    assert(f.cpu.mmu().readInternal(0x04000000, 4, event) && event == 0x400);   // INTEVT2
    f.cpu.clearInterrupt();
    r = f.registers();
    r.r[1] = 0xa4000000;
    r.r[2] = 0x4321;
    f.execute(0x2121, r);  // MOV.W R2,@R1 cannot change the read-only event.
    f.execute(0x6211, r);  // MOV.W @R1,R2 reads INTEVT2 without using the bus.
    assert(result.r[2] == 0x400);
}

struct MmuFixture {
    Memory memory;
    Sh3::Mmu mmu;

    void write(uint32_t address, uint32_t value, unsigned size = 4) {
        Sh3::Translation fault;
        assert(mmu.writeInternal(address, size, value, memory.bus(), fault));
        assert(!fault.event);
    }

    uint32_t read(uint32_t address, unsigned size = 4) {
        uint32_t value;
        assert(mmu.readInternal(address, size, value));
        return value;
    }

    void load(uint32_t pteh, uint32_t ptel, uint32_t mode) {
        write(0xfffffff0, pteh);
        write(0xfffffff4, ptel);
        write(0xffffffe0, mode);
        mmu.loadTlb();
    }
};

void memoryManagement() {
    using Sh3::Access;
    constexpr uint32_t mmucr = 0xffffffe0;
    constexpr uint32_t ccr = 0xffffffec;
    constexpr uint32_t pteh = 0xfffffff0;
    constexpr uint32_t tea = 0xfffffffc;
    constexpr uint32_t va = 0x00123124;
    constexpr uint32_t page = va & ~0xfffu;
    constexpr uint32_t asid = 0x2a;
    constexpr uint32_t valid = 0x100, size4K = 0x10, readWrite = 0x60, cacheable = 8;
    constexpr uint32_t dirty = 4, shared = 2;
    MmuFixture f;

    f.write(ccr, 1);
    assert(f.mmu.translate(0x80000124, Access::fetch, true).address == 0x124);
    auto translated = f.mmu.translate(0xa0000124, Access::read, true);
    assert(!translated.event && translated.address == 0x124 && !translated.cacheable);
    assert(f.mmu.translate(0xc0000124, Access::read, true).address == 0x124);
    f.write(pteh, asid);
    assert(f.mmu.translate(0xa0000124, Access::read, false).event == 0xe0);
    assert(f.mmu.translate(0xffffffec, Access::write, false).event == 0x100);
    assert(f.read(tea) == 0xffffffec && f.read(pteh) == (0xfffffc00 | asid));
    assert(f.mmu.translate(0xffffffec, Access::write, true).internal);
    assert(f.mmu.translate(0xa4000040, Access::fetch, true).event == 0xe0);
    f.load(page | asid, 0x04000000 | valid | size4K | readWrite, 0x21);
    assert(f.mmu.translate(va, Access::fetch, false).event == 0xe0);
    assert(f.mmu.translate(va, Access::read, false).address == 0x04000124);

    f.load(page | asid, 0x0c001000 | valid | size4K | readWrite | cacheable, 0x21);
    translated = f.mmu.translate(va, Access::read, false);
    assert(!translated.event && translated.address == 0x0c001124 && translated.cacheable);
    translated = f.mmu.translate(va + 0x834, Access::write, false);
    assert(translated.event == 0x80 && translated.vector == 0x100);
    assert(f.read(tea) == va + 0x834 && (f.read(mmucr) & 0x30) == 0x20);

    constexpr uint32_t tag = 0xf2000000 | (page & 0x1f000) | 0x200;
    constexpr uint32_t data = 0xf3000000 | (page & 0x1f000) | 0x200;
    assert((f.read(tag) & 0x1ff) == (valid | asid));
    f.write(data, f.read(data) | dirty);
    assert(f.mmu.translate(va, Access::write, false).address == 0x0c001124);
    f.write(pteh, page | (asid + 1));
    translated = f.mmu.translate(va, Access::read, false);
    assert(translated.event == 0x40 && translated.vector == 0x400);
    f.write(data, f.read(data) | shared);
    assert(f.mmu.translate(va, Access::read, false).address == 0x0c001124);

    f.write(data, f.read(data) & ~readWrite);
    translated = f.mmu.translate(va, Access::read, false);
    assert(translated.event == 0xa0 && translated.vector == 0x100);
    assert(f.mmu.translate(va, Access::write, true).event == 0xc0);
    f.write(pteh, page | asid);
    f.write(tag | 0x80, page | asid);  // Associative write clears V on the matching way.
    assert(!(f.read(tag) & valid));
    translated = f.mmu.translate(va, Access::read, true);
    assert(translated.event == 0x40 && translated.vector == 0x100);

    f.mmu.reset();
    constexpr uint32_t smallPage = 0x02345800;
    f.load(smallPage | 0x09, 0x0c000400 | valid | readWrite | dirty, 0x13);
    const auto small = f.mmu.translate(smallPage + 0x25c, Access::write, false);
    assert(!small.event && small.address == 0x0c00065c && !small.cacheable);
    translated = f.mmu.translate(smallPage - 0x400, Access::read, false);
    assert(translated.event == 0x40 && translated.vector == 0x400);
    constexpr uint32_t hashedData = 0xf3000000 | (smallPage & 0x1f000) | 0x100;
    assert(f.read(hashedData) & valid);
    f.write(mmucr, f.read(mmucr) | 4);
    assert(!(f.read(hashedData) & valid) && !(f.read(mmucr) & 4));

    f.mmu.reset();
    // Four pages whose VPNs select the same TLB set.
    for (unsigned way : {0u, 2u, 3u})
        f.load((page + way * 0x20000) | asid,
               (0x0c001000 + way * 0x1000) | valid | size4K | readWrite | dirty,
               (way << 4) | 1);
    constexpr uint32_t secondPage = page + 0x20000;
    translated = f.mmu.translate(secondPage, Access::read, false);
    assert(translated.event == 0x40 && (f.read(mmucr) & 0x30) == 0x10);
    f.write(0xfffffff4, 0x0c002000 | valid | size4K | readWrite | dirty);
    f.mmu.loadTlb();
    assert(f.mmu.translate(secondPage, Access::read, false).address == 0x0c002000);

    // On a full set the hardware increments the current RC, then LDTLB uses it.
    constexpr uint32_t fifthPage = page + 4 * 0x20000;
    translated = f.mmu.translate(fifthPage, Access::read, false);
    assert(translated.event == 0x40 && (f.read(mmucr) & 0x30) == 0x20);
    f.write(0xfffffff4, 0x0c009000 | valid | size4K | readWrite | dirty);
    f.mmu.loadTlb();
    assert(f.mmu.translate(fifthPage, Access::read, false).address == 0x0c009000);
    assert(f.mmu.translate(page, Access::read, false).address == 0x0c001000);
    assert(f.mmu.translate(page + 2 * 0x20000, Access::read, false).event == 0x40);
}

void translatedExecution() {
    Fixture f;
    constexpr uint32_t page = 0x00100000;
    auto& mmu = f.cpu.mmu();
    Sh3::Translation fault;
    assert(mmu.writeInternal(0xfffffff0, 4, page | 7, f.memory.bus(), fault));
    assert(mmu.writeInternal(0xfffffff4, 4, 0x400 | 0x164, f.memory.bus(), fault));
    assert(mmu.writeInternal(0xffffffe0, 4, 1, f.memory.bus(), fault));
    f.execute(0x0038, f.registers());  // LDTLB

    f.memory.write(0x404, 2, 0x6212);  // MOV.L @R1,R2
    f.memory.write(0x408, 4, 0xfedcba98);
    auto r = f.registers(0, page + 4);
    r.r[1] = page + 8;
    f.cpu.setRegisters(r);
    assert(f.cpu.step() == Sh3::StepResult::retired);
    assert(f.cpu.registers().pc == page + 6 && f.cpu.registers().r[2] == 0xfedcba98);

    r.r[1] = page + 0x400;
    f.cpu.setRegisters(r);
    assert(f.cpu.step() == Sh3::StepResult::exception && f.cpu.lastEvent() == 0x40);
    assert(f.cpu.registers().pc == vbr + 0x400 && f.cpu.registers().spc == r.pc);
}

void cacheArrays() {
    constexpr uint32_t way = 2 << 11;
    constexpr uint32_t index = 13 << 4;
    constexpr uint32_t tag = 0xf0000000 | way | index;
    constexpr uint32_t data = 0xf1000000 | way | index;
    constexpr uint32_t paTag = 0x800;
    constexpr uint32_t ccr = 0xffffffec;
    MmuFixture f;
    f.write(tag, paTag | 0x33);
    assert(f.read(tag) == (paTag | 0x33));
    assert((f.read(tag & ~way) & 0x3f0) == 0x30);
    for (unsigned word = 0; word < 4; ++word)
        f.write(data + word * 4, 0x12340000 + word);
    f.write((tag & ~way) | 8, paTag);  // Compare the tag, then invalidate and write back.
    assert(!(f.read(tag) & 3));
    for (unsigned word = 0; word < 4; ++word)
        assert(f.memory.read(paTag + index + word * 4, 4) == 0x12340000 + word);

    f.write(tag, paTag | 3);
    f.write(data, 0x89abcdef);
    f.write(ccr, 9);  // CF clears the tags without writing back dirty data.
    assert(!(f.read(tag) & 3) && f.read(ccr) == 1);
    assert(f.memory.read(paTag + index, 4) == 0x12340000);
    assert(f.read(data) == 0x89abcdef);

    f.write(tag, paTag | 3);
    f.write(data, 0x87654321);
    f.write(0xffffffe0, 1);  // AT on with no TLB entry for zero.
    f.write(tag, 0);          // A direct invalidation writes back the old physical line.
    assert(f.read(tag) == 0 && f.read(0xffffffe0) == 1 && f.read(0xfffffffc) == 0);
    assert(f.memory.read(paTag + index, 4) == 0x87654321);

    f.write(ccr, 0x21);
    assert(f.mmu.translate(0x7f001020, Sh3::Access::read, true).internal);
    f.write(0x7f000020, 0xfedcba98);
    f.write(0x7f001021, 0x01, 1);
    assert(f.read(0x7ffff020) == 0xfedc0198);
    assert(f.read(0x7f000022, 2) == 0xfedc);
    f.write(data, 0x33445566);
    assert(f.read(data & ~way) == 0x33445566);
}

void disassembly() {
    assert(Sh3::disassemble(0x0009, pc) == "nop");
    assert(Sh3::disassemble(0xe180, pc) == "mov #-128,r1");
    assert(Sh3::disassemble(0x334e, pc) == "addc r4,r3");
    assert(Sh3::disassemble(0x01f2, pc) == "stc r7_bank,r1");
    assert(Sh3::disassemble(0x4b36, pc) == ".word 0x4b36");
    assert(Sh3::disassemble(0x8bfc, pc) == "bf 0x800000fc");
    assert(Sh3::disassemble(0xc51c, pc) == "mov.w @(0x38,gbr),r0");
    assert(Sh3::disassemble(0x4e0b, pc) == "jsr @r14");
    assert(Sh3::disassemble(0xffff, pc) == ".word 0xffff");
}
}  // namespace

int main() {
    arithmetic();
    memoryOperations();
    branches();
    exceptionsAndInterrupts();
    memoryManagement();
    translatedExecution();
    cacheArrays();
    disassembly();
}
