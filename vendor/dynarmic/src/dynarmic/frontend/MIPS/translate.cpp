// SPDX-License-Identifier: 0BSD

#include "dynarmic/frontend/MIPS/translate.h"

#include <array>
#include <bitset>

#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "dynarmic/frontend/A32/a32_types.h"
#include "dynarmic/interface/A32/arch_version.h"

namespace Dynarmic::MIPS {
namespace {

using IR::Cond;
using IR::U32;
using IR::U64;

// Use the A32 backend's register file and little-endian memory operations.
class Emitter final : public A32::IREmitter {
public:
    explicit Emitter(IR::Block& out)
            : A32::IREmitter(out, A32::LocationDescriptor{out.Location()}, A32::ArchVersion::v7) {
        regs[0] = Imm64(0);
    }

    bool Instruction(u32 op, const TraceStep* step = nullptr, u32 index = 0) {
        const u32 major = op >> 26;
        const u32 rs = (op >> 21) & 31;
        const u32 rt = (op >> 16) & 31;
        const s32 imm = static_cast<s16>(op);
        switch (major) {
        case 0: return Special(op, rs, rt);
        case 9: SetWord(rt, Add(Word(rs), Imm32(imm))); break;  // ADDIU
        case 10: Set(rt, Less(Get(rs), Imm64(imm), Cond::LT)); break;
        case 11: Set(rt, Less(Get(rs), Imm64(imm), Cond::LO)); break;
        case 12: Set(rt, And(Get(rs), Imm64(op & 0xffff))); break;
        case 13: Set(rt, Or(Get(rs), Imm64(op & 0xffff))); break;
        case 14: Set(rt, Eor(Get(rs), Imm64(op & 0xffff))); break;
        case 15:
            if (rs != 0) return false;
            Set(rt, Imm64(static_cast<s32>(op << 16)));  // LUI
            break;
        case 25: Set(rt, Add(Get(rs), Imm64(imm))); break;  // DADDIU
        case 32: case 33: case 35: case 36: case 37: case 39:
        case 40: case 41: case 43: {
            auto address = Add(Word(rs), Imm32(imm));
            if (step) address = GuardMemory(major, address, step->expected, index);
            Memory(major, address, rt);
            break;
        }
        default: return false;
        }
        return true;
    }

    // Resolve the branch before the slot can overwrite its inputs. Link writes
    // are visible to the slot, including on a REGIMM branch that falls through.
    bool Branch(u32 op, u32 pc, u32 start, const TraceStep* step = nullptr) {
        const u32 major = op >> 26;
        const u32 rs = (op >> 21) & 31;
        const u32 rt = (op >> 16) & 31;
        u32 target = pc + 4 + 4 * static_cast<s16>(op);
        const U64 link = Imm64(static_cast<s32>(pc + 8));
        Cond cond = Cond::AL;
        switch (major) {
        case 0: {  // JR, JALR
            const u32 rd = (op >> 11) & 31;
            const u32 fn = op & 63;
            if ((fn != 8 && fn != 9) || rt || (op & 0x7c0) || (fn == 8 && rd)) return false;
            next = Word(rs);
            if (fn == 9) Set(rd, link);
            taken = Imm32(1);
            if (step) {
                if (!step->taken) return false;
                Guard(next, Imm32(step->expected));
            }
            return true;
        }
        case 1:  // BLTZ, BGEZ, BLTZAL, BGEZAL
            if (rt & ~17u) return false;
            cond = (rt & 1) ? Cond::GE : Cond::LT;
            Compare(Get(rs), Imm64(0));
            if (rt & 16) Set(31, link);
            break;
        case 2: case 3:  // J, JAL
            target = ((pc + 4) & 0xf0000000) | ((op & 0x03ffffff) << 2);
            if (major == 3) Set(31, link);
            break;
        case 4: case 5:  // BEQ, BNE
            cond = major == 4 ? Cond::EQ : Cond::NE;
            Compare(Get(rs), Get(rt));
            break;
        case 6: case 7:  // BLEZ, BGTZ
            if (rt != 0) return false;
            cond = major == 6 ? Cond::LE : Cond::GT;
            Compare(Get(rs), Imm64(0));
            break;
        default: return false;
        }
        if (step) {
            if (step->expected != (step->taken ? target : pc + 8)) return false;
            if (cond == Cond::AL) return step->taken != 0;
            // Check the decision even when both paths reach the same PC.
            Guard(ConditionalSelect(cond, Imm32(1), Imm32(0)), Imm32(step->taken));
            return true;
        }
        repeat = target == start;
        if (cond == Cond::AL) {
            taken = Imm32(1);
            next = Imm32(target);
        } else {
            taken = ConditionalSelect(cond, Imm32(1), Imm32(0));
            next = ConditionalSelect(cond, Imm32(target), Imm32(pc + 8));
        }
        return true;
    }

    bool TraceBranch(const TraceStep& step, bool& annul) {
        u32 op = step.word;
        const u32 major = op >> 26;
        const bool likely = (major >= 20 && major <= 23) || (major == 1 && (op & (2 << 16)));
        if (likely) op ^= major == 1 ? 2 << 16 : 16 << 26;
        if (step.taken > 1 || (step.expected & 3)) return false;
        annul = likely && !step.taken;
        return Branch(op, step.pc, 0, &step);
    }

    void FinishTrace() {
        Flush();
        SetRegister(A32::Reg::R0, failed.IsEmpty() ? Imm32(0) : failed);
        SetRegister(A32::Reg::R2, Imm32(1));
        block.SetTerminal(IR::Term::ReturnToDispatch{});
        block.CycleCount() = 1;
    }

    void Finish(u32 end) {
        Flush();
        SetRegister(A32::Reg::R0, taken.IsEmpty() ? Imm32(0) : taken);
        SetRegister(A32::Reg::R1, next.IsEmpty() ? Imm32(end) : next);
        SetRegister(A32::Reg::R2, Add(GetRegister(A32::Reg::R2), Imm32(1)));
        block.SetEndLocation(current_location.SetPC(end));
        block.CycleCount() = 1;
        if (repeat) {
            SetCheckBit(TestBit(taken, Imm8(0)));
            block.SetTerminal(IR::Term::CheckBit{IR::Term::LinkBlock{block.Location()}, IR::Term::ReturnToDispatch{}});
        } else {
            block.SetTerminal(IR::Term::ReturnToDispatch{});
        }
    }

private:
    void Flush() {
        for (std::size_t i = 1; i < regs.size(); ++i) {
            if (dirty[i]) SetExtendedRegister(A32::ExtReg::D0 + i, regs[i]);
        }
    }

    void Guard(U32 actual, U32 expected) {
        const auto mismatch = Eor(actual, expected);
        failed = failed.IsEmpty() ? mismatch : Or(failed, mismatch);
    }

    U32 GuardMemory(u32 major, U32 address, u32 page, u32 index) {
        constexpr auto access = IR::AccType::NORMAL;
        // Even after a guard fails, only touch aligned offsets in this step's
        // checked RAM. Save each store's previous value before writing it.
        const u32 alignment_mask = major & 3;
        const auto offset = And(address, Imm32(1023 & ~alignment_mask));
        Guard(address, Or(Imm32(page & ~1023u), offset));
        WriteMemory32(Imm32(TRACE_ADDRESSES + index * 4), address, access);
        const auto mapped = Or(Imm32(index * TRACE_PAGE_SIZE), offset);
        if (major >= 40) {
            const auto old = major == 40 ? ZeroExtendToWord(ReadMemory8(mapped, access))
                           : major == 41 ? ZeroExtendToWord(ReadMemory16(mapped, access))
                                         : ReadMemory32(mapped, access);
            WriteMemory32(Imm32(TRACE_SAVED + index * 4), old, access);
        }
        return mapped;
    }

    U64 Get(u32 r) {
        if (regs[r].IsEmpty()) regs[r] = GetExtendedRegister(A32::ExtReg::D0 + r);
        return regs[r];
    }

    U32 Word(u32 r) {
        return LeastSignificantWord(Get(r));
    }

    void Set(u32 r, U64 value) {
        if (r == 0) return;
        regs[r] = value;
        dirty.set(r);
    }

    void SetWord(u32 r, U32 value) {
        Set(r, SignExtendWordToLong(value));
    }

    void Compare(U64 a, U64 b) {
        SetCpsrNZCV(NZCVFrom(Sub(a, b)));
    }

    U64 Less(U64 a, U64 b, Cond cond) {
        Compare(a, b);
        return ConditionalSelect(cond, Imm64(1), Imm64(0));
    }

    bool Special(u32 op, u32 rs, u32 rt) {
        const u32 rd = (op >> 11) & 31;
        const u32 sa = (op >> 6) & 31;
        const u32 fn = op & 63;
        if ((fn <= 3 || fn >= 56) ? rs != 0 : sa != 0) return false;
        switch (fn) {
        case 0:  SetWord(rd, LogicalShiftLeftMasked(Word(rt), Imm32(sa))); break;
        case 2:  SetWord(rd, LogicalShiftRightMasked(Word(rt), Imm32(sa))); break;
        case 3:  SetWord(rd, ArithmeticShiftRightMasked(Word(rt), Imm32(sa))); break;
        case 4:  SetWord(rd, LogicalShiftLeftMasked(Word(rt), Word(rs))); break;
        case 6:  SetWord(rd, LogicalShiftRightMasked(Word(rt), Word(rs))); break;
        case 7:  SetWord(rd, ArithmeticShiftRightMasked(Word(rt), Word(rs))); break;
        case 20: Set(rd, LogicalShiftLeftMasked(Get(rt), Get(rs))); break;
        case 22: Set(rd, LogicalShiftRightMasked(Get(rt), Get(rs))); break;
        case 23: Set(rd, ArithmeticShiftRightMasked(Get(rt), Get(rs))); break;
        case 33: SetWord(rd, Add(Word(rs), Word(rt))); break;
        case 35: SetWord(rd, Sub(Word(rs), Word(rt))); break;
        case 36: Set(rd, And(Get(rs), Get(rt))); break;
        case 37: Set(rd, Or(Get(rs), Get(rt))); break;
        case 38: Set(rd, Eor(Get(rs), Get(rt))); break;
        case 39: Set(rd, Not(Or(Get(rs), Get(rt)))); break;
        case 42: Set(rd, Less(Get(rs), Get(rt), Cond::LT)); break;
        case 43: Set(rd, Less(Get(rs), Get(rt), Cond::LO)); break;
        case 45: Set(rd, Add(Get(rs), Get(rt))); break;
        case 47: Set(rd, Sub(Get(rs), Get(rt))); break;
        case 56: case 60: Set(rd, LogicalShiftLeftMasked(Get(rt), Imm64(sa + (fn & 4 ? 32 : 0)))); break;
        case 58: case 62: Set(rd, LogicalShiftRightMasked(Get(rt), Imm64(sa + (fn & 4 ? 32 : 0)))); break;
        case 59: case 63: Set(rd, ArithmeticShiftRightMasked(Get(rt), Imm64(sa + (fn & 4 ? 32 : 0)))); break;
        default: return false;
        }
        return true;
    }

    void Memory(u32 major, U32 address, u32 rt) {
        constexpr auto access = IR::AccType::NORMAL;
        switch (major) {
        case 32: Set(rt, SignExtendToLong(ReadMemory8(address, access))); break;
        case 33: Set(rt, SignExtendToLong(ReadMemory16(address, access))); break;
        case 35: SetWord(rt, ReadMemory32(address, access)); break;
        case 36: Set(rt, ZeroExtendToLong(ReadMemory8(address, access))); break;
        case 37: Set(rt, ZeroExtendToLong(ReadMemory16(address, access))); break;
        case 39: Set(rt, ZeroExtendToLong(ReadMemory32(address, access))); break;
        case 40: WriteMemory8(address, LeastSignificantByte(Get(rt)), access); break;
        case 41: WriteMemory16(address, LeastSignificantHalf(Get(rt)), access); break;
        case 43: WriteMemory32(address, Word(rt), access); break;
        }
    }

    std::array<U64, 32> regs;
    std::bitset<32> dirty;
    U32 failed;
    U32 taken;
    U32 next;
    bool repeat = false;
};

}  // namespace

bool TranslateTrace(IR::Block& block, const TraceStep* steps, std::size_t count) {
    Emitter ir{block};
    u32 pc = steps[0].pc;
    for (u32 i = 0; i < count; ++i) {
        const auto& step = steps[i];
        if (step.pc != pc || (pc & 3)) return false;
        block.frond_pc = pc;
        ir.current_location = ir.current_location.SetPC(pc);
        if (ir.Instruction(step.word, &step, i)) {
            pc += 4;
            continue;
        }
        bool annul = false;
        if (!ir.TraceBranch(step, annul)) return false;
        if (!annul) {
            pc += 4;
            if (++i == count || steps[i].pc != pc) return false;
            block.frond_pc = pc;
            ir.current_location = ir.current_location.SetPC(pc);
            if (!ir.Instruction(steps[i].word, &steps[i], i)) return false;
        }
        pc = step.expected;
    }
    ir.FinishTrace();
    return true;
}

bool Translate(IR::Block& block, u32 pc, const u32* words, std::size_t count) {
    if (!words || !count || (pc & 3)) return false;
    Emitter ir{block};
    u32 here = pc;
    for (std::size_t i = 0; i < count; ++i, here += 4) {
        block.frond_pc = here;
        ir.current_location = ir.current_location.SetPC(here);
        if (ir.Instruction(words[i])) continue;
        if (count - i != 2 || !ir.Branch(words[i], here, pc)) return false;
    }
    ir.Finish(here);
    return true;
}

}  // namespace Dynarmic::MIPS
