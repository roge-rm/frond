/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <bit>
#include <mcl/bit/bit_field.hpp>
#include <oaknut/oaknut.hpp>

#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/backend/arm64/address_space.h"
#include "dynarmic/backend/arm64/abi.h"
#include "dynarmic/backend/arm64/emit_arm64.h"
#include "dynarmic/backend/arm64/emit_context.h"
#include "dynarmic/backend/arm64/fpsr_manager.h"
#include "dynarmic/backend/arm64/reg_alloc.h"
#include "dynarmic/frontend/A32/a32_types.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/halt_reason.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

namespace Dynarmic::Backend::Arm64 {

using namespace oaknut::util;

void EmitInstructionLineGuard(oaknut::CodeGenerator& code, EmitContext& ctx, u32 pc) {
    const auto* config = ctx.conf.frond_page_guard_config;
    if (!config || !config->frond_instruction_line_guard) return;
    oaknut::Label open;
    code.MOV(Xscratch0, reinterpret_cast<u64>(config->FrondInstructionLineGuard(pc)));
    code.LDR(Wscratch0, Xscratch0);
    code.MOV(Wscratch1, config->FrondInstructionLineTag(pc));
    code.EOR(Wscratch0, Wscratch0, Wscratch1);
    code.CBZ(Wscratch0, open);
    code.MOV(W1, pc);
    code.STR(W1, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
    EmitRelocation(code, ctx, LinkTarget::FrondInstructionLineMiss);
    code.TBNZ(W0, 0, open);
    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
    code.l(open);
}

oaknut::Label EmitA32Cond(oaknut::CodeGenerator& code, EmitContext&, IR::Cond cond) {
    oaknut::Label pass;
    // TODO: Flags in host flags
    code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
    // Frond: a condition on one flag (or on N == V) tests the saved bits (N 31, Z 30, C 29, V 28) without moving
    // them to the host flags. Only the branch reads them here.
    switch (cond) {
    case IR::Cond::EQ: code.TBNZ(Wscratch0, 30, pass); return pass;
    case IR::Cond::NE: code.TBZ(Wscratch0, 30, pass); return pass;
    case IR::Cond::CS: code.TBNZ(Wscratch0, 29, pass); return pass;
    case IR::Cond::CC: code.TBZ(Wscratch0, 29, pass); return pass;
    case IR::Cond::MI: code.TBNZ(Wscratch0, 31, pass); return pass;
    case IR::Cond::PL: code.TBZ(Wscratch0, 31, pass); return pass;
    case IR::Cond::VS: code.TBNZ(Wscratch0, 28, pass); return pass;
    case IR::Cond::VC: code.TBZ(Wscratch0, 28, pass); return pass;
    case IR::Cond::GE:
    case IR::Cond::LT:
        // Bit 31 of nzcv ^ (nzcv << 3) is N ^ V.
        code.EOR(Wscratch0, Wscratch0, Wscratch0, oaknut::LogShift::LSL, 3);
        if (cond == IR::Cond::GE) code.TBZ(Wscratch0, 31, pass);
        else code.TBNZ(Wscratch0, 31, pass);
        return pass;
    default:
        break;
    }
    code.MSR(oaknut::SystemReg::NZCV, Xscratch0);
    code.B(static_cast<oaknut::Cond>(cond), pass);
    return pass;
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::Terminal terminal, IR::LocationDescriptor initial_location, bool is_single_step);

// Frond: as the x64 back end, PC is set to the instruction and InterpreterFallback is called
// for it, then back to the dispatcher.
void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::Interpret terminal, IR::LocationDescriptor initial_location, bool) {
    ASSERT_MSG(A32::LocationDescriptor{terminal.next}.TFlag() == A32::LocationDescriptor{initial_location}.TFlag(), "Unimplemented");
    ASSERT_MSG(A32::LocationDescriptor{terminal.next}.EFlag() == A32::LocationDescriptor{initial_location}.EFlag(), "Unimplemented");
    ASSERT_MSG(terminal.num_instructions == 1, "Unimplemented");

    code.MOV(W1, A32::LocationDescriptor{terminal.next}.PC());
    code.STR(W1, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
    code.MOV(X2, 1);
    EmitRelocation(code, ctx, LinkTarget::InterpreterFallback);
    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::ReturnToDispatch, IR::LocationDescriptor, bool) {
    const auto* config = ctx.conf.frond_page_guard_config;
    EmitRelocation(code, ctx, config && config->frond_translate ? LinkTarget::ReturnFromRunCode : LinkTarget::ReturnToDispatcher);
}

static void EmitSetUpperLocationDescriptor(oaknut::CodeGenerator& code, EmitContext& ctx, IR::LocationDescriptor new_location, IR::LocationDescriptor old_location) {
    auto get_upper = [](const IR::LocationDescriptor& desc) -> u32 {
        return static_cast<u32>(A32::LocationDescriptor{desc}.SetSingleStepping(false).UniqueHash() >> 32);
    };

    const u32 old_upper = get_upper(old_location);
    const u32 new_upper = [&] {
        const u32 mask = ~u32(ctx.conf.always_little_endian ? 0x2 : 0);
        return get_upper(new_location) & mask;
    }();

    if (old_upper != new_upper) {
        code.MOV(Wscratch0, new_upper);
        code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
    }
}

static void EmitFrondKeyTag(oaknut::CodeGenerator& code, const A32::UserConfig& conf);

// Frond: a link target as its block is kept (UserConfig::frond_shared_from): at or above frond_shared_from under
// the shared tag. down: a shared block (at initial) links to a lower PC, which goes through the dispatcher.
static IR::LocationDescriptor FrondLinkKey(EmitContext& ctx, IR::LocationDescriptor next, IR::LocationDescriptor initial, bool& down) {
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    down = false;
    if (!a32 || !a32->frond_shared_from) {
        return next;
    }
    const bool shared = a32->FrondShared(A32::LocationDescriptor{next}.PC());
    down = !shared && a32->FrondShared(A32::LocationDescriptor{initial}.PC());
    if (!shared) {
        return next;
    }
    const u64 mask = u64(a32->frond_tag_mask) << 32;
    return IR::LocationDescriptor{(next.Value() & ~mask) | (u64(a32->frond_shared_tag) << 32)};
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    bool down;
    terminal.next = FrondLinkKey(ctx, terminal.next, initial_location, down);
    is_single_step = is_single_step || down;
    EmitSetUpperLocationDescriptor(code, ctx, terminal.next, initial_location);

    oaknut::Label fail;

    // Frond: with deadline checks the next block checks the cycles left at its start.
    const bool entry_checked = ctx.conf.frond_page_guard_config && ctx.conf.frond_page_guard_config->FrondDeadlineChecks();
    if (ctx.conf.HasOptimization(OptimizationFlag::BlockLinking) && !is_single_step) {
        if (ctx.conf.enable_cycle_counting) {
            // Frond: a halt requested by a callback ends the run at the next linked branch.
            if (ctx.conf.check_halt_on_link) {
                code.LDAR(Wscratch0, Xhalt);
                code.CBNZ(Wscratch0, fail);
            }
            if (!entry_checked) {
                code.CMP(Xticks, 0);
                code.B(LE, fail);
            }
            EmitBlockLinkRelocation(code, ctx, terminal.next, BlockRelocationType::Branch);
        } else {
            code.LDAR(Wscratch0, Xhalt);
            code.CBNZ(Wscratch0, fail);
            EmitBlockLinkRelocation(code, ctx, terminal.next, BlockRelocationType::Branch);
        }
    }

    code.l(fail);
    code.MOV(Wscratch0, A32::LocationDescriptor{terminal.next}.PC());
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    bool down;
    terminal.next = FrondLinkKey(ctx, terminal.next, initial_location, down);
    is_single_step = is_single_step || down;
    EmitSetUpperLocationDescriptor(code, ctx, terminal.next, initial_location);

    oaknut::Label fail;

    if (ctx.conf.HasOptimization(OptimizationFlag::BlockLinking) && !is_single_step) {
        // Frond: with max_unchecked_instructions this link checks the cycles left too (not
        // the halt flag, as before), and leaves through the dispatcher once they run out.
        if (ctx.conf.max_unchecked_instructions && !(ctx.conf.frond_page_guard_config && ctx.conf.frond_page_guard_config->FrondDeadlineChecks())) {
            code.CMP(Xticks, 0);
            code.B(LE, fail);
        }
        EmitBlockLinkRelocation(code, ctx, terminal.next, BlockRelocationType::Branch);
    }

    code.l(fail);
    code.MOV(Wscratch0, A32::LocationDescriptor{terminal.next}.PC());
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::PopRSBHint, IR::LocationDescriptor, bool is_single_step) {
    if (ctx.conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) && !is_single_step) {
        oaknut::Label fail;

        // Frond: loops through returns go back to the dispatcher once the cycles run out or
        // a halt is requested.
        if (ctx.conf.check_halt_on_link && ctx.conf.enable_cycle_counting) {
            code.CMP(Xticks, 0);
            code.B(LE, fail);
            code.LDAR(Wscratch0, Xhalt);
            code.CBNZ(Wscratch0, fail);
        }

        code.LDR(Wscratch2, SP, offsetof(StackLayout, rsb_ptr));
        code.AND(Wscratch2, Wscratch2, RSBIndexMask);
        code.ADD(X2, SP, Xscratch2);
        code.SUB(Wscratch2, Wscratch2, sizeof(RSBEntry));
        code.STR(Wscratch2, SP, offsetof(StackLayout, rsb_ptr));

        static_assert(offsetof(A32JitState, regs) + 16 * sizeof(u32) == offsetof(A32JitState, upper_location_descriptor));
        code.LDUR(X0, Xstate, offsetof(A32JitState, regs) + 15 * sizeof(u32));
        if (const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config; a32 && a32->frond_shared_from) {
            EmitFrondKeyTag(code, *a32);
        }

        code.LDP(Xscratch0, Xscratch1, X2, offsetof(StackLayout, rsb));

        code.CMP(X0, Xscratch0);
        code.B(NE, fail);
        code.BR(Xscratch1);

        code.l(fail);
    }

    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
}

// Frond: X0 (the PC and the upper location descriptor) with the tag bits as the PC's block is kept
// (UserConfig::frond_shared_from). Uses W1 and Xscratch0.
static void EmitFrondKeyTag(oaknut::CodeGenerator& code, const A32::UserConfig& conf) {
    ASSERT(std::has_single_bit(conf.frond_shared_from));
    code.LDR(W1, Xstate, offsetof(A32JitState, frond_low_tag));
    code.MOV(Wscratch0, conf.frond_shared_tag);
    code.TST(W0, ~(conf.frond_shared_from - 1));
    code.CSEL(W1, Wscratch0, W1, NE);
    code.MOV(Xscratch0, u64(conf.frond_tag_mask) << 32);
    code.BIC(X0, X0, Xscratch0);
    code.ORR(X0, X0, X1, LSL, 32);
}

void EmitA32FastDispatch(oaknut::CodeGenerator& code, oaknut::Label& miss, const A32::UserConfig* shared) {
    static_assert(offsetof(A32JitState, regs) + 16 * sizeof(u32) == offsetof(A32JitState, upper_location_descriptor));
    static_assert(offsetof(AddressSpace::FastDispatchEntry, location_descriptor) == 0);
    static_assert(offsetof(AddressSpace::FastDispatchEntry, code_ptr) == 8);

    // The index as AddressSpace::FastDispatchIndex works it out.
    code.LDUR(X0, Xstate, offsetof(A32JitState, regs) + 15 * sizeof(u32));
    if (shared) {
        EmitFrondKeyTag(code, *shared);
    }
    code.EOR(X1, X0, X0, LSR, 31);
    code.EOR(W1, W1, W1, LSR, 12);
    code.UBFX(W1, W1, 1, AddressSpace::fast_dispatch_bits);
    code.ADD(Xscratch1, Xscratch1, X1, LSL, 4);
    code.LDP(X1, Xscratch0, Xscratch1);
    code.CMP(X1, X0);
    code.B(NE, miss);
    code.BR(Xscratch0);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::FastDispatchHint, IR::LocationDescriptor, bool is_single_step) {
    // Frond: the dispatcher's halt and cycle checks, then the table, in the block itself so
    // each indirect branch gets its own branch prediction. A miss goes to the dispatcher.
    if (ctx.conf.HasOptimization(OptimizationFlag::FastDispatch) && !is_single_step) {
        oaknut::Label miss;
        code.LDAR(Wscratch0, Xhalt);
        code.CBNZ(Wscratch0, miss);
        if (ctx.conf.enable_cycle_counting) {
            code.CMP(Xticks, 0);
            code.B(LE, miss);
        }
        code.LDR(Xscratch1, SP, offsetof(StackLayout, fast_dispatch_table));
        const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
        EmitA32FastDispatch(code, miss, a32 && a32->frond_shared_from ? a32 : nullptr);
        code.l(miss);
    }

    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    oaknut::Label pass = EmitA32Cond(code, ctx, terminal.if_);
    EmitA32Terminal(code, ctx, terminal.else_, initial_location, is_single_step);
    code.l(pass);
    EmitA32Terminal(code, ctx, terminal.then_, initial_location, is_single_step);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    oaknut::Label fail;
    code.LDRB(Wscratch0, SP, offsetof(StackLayout, check_bit));
    code.CBZ(Wscratch0, fail);
    EmitA32Terminal(code, ctx, terminal.then_, initial_location, is_single_step);
    code.l(fail);
    EmitA32Terminal(code, ctx, terminal.else_, initial_location, is_single_step);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    oaknut::Label fail;
    code.LDAR(Wscratch0, Xhalt);
    code.CBNZ(Wscratch0, fail);
    EmitA32Terminal(code, ctx, terminal.else_, initial_location, is_single_step);
    code.l(fail);
    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Term::Terminal terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    boost::apply_visitor([&](const auto& t) { EmitA32Terminal(code, ctx, t, initial_location, is_single_step); }, terminal);
}

void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx) {
    const A32::LocationDescriptor location{ctx.block.Location()};
    EmitA32Terminal(code, ctx, ctx.block.GetTerminal(), location.SetSingleStepping(false), location.SingleStepping());
}

void EmitA32ConditionFailedTerminal(oaknut::CodeGenerator& code, EmitContext& ctx) {
    const A32::LocationDescriptor location{ctx.block.Location()};
    EmitA32Terminal(code, ctx, IR::Term::LinkBlock{ctx.block.ConditionFailedLocation()}, location.SetSingleStepping(false), location.SingleStepping());
}

static void EmitA32CheckMemoryAbortAt(oaknut::CodeGenerator& code, EmitContext& ctx, const A32::LocationDescriptor& current_location, oaknut::Label& end, u32 halt_mask = static_cast<u32>(HaltReason::MemoryAbort));

void EmitA32CheckMemoryAbort(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst, oaknut::Label& end) {
    EmitA32CheckMemoryAbortAt(code, ctx, A32::LocationDescriptor{IR::LocationDescriptor{inst->GetArg(0).GetU64()}}, end);
}

// Frond: LDC and STC carry their location as argument 2. A callback that faults halts with
// MemoryAbort and the run ends on the instruction, before the base writeback.
void EmitA32CheckCoprocessorAbort(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    oaknut::Label end;
    EmitA32CheckMemoryAbortAt(code, ctx, A32::LocationDescriptor{IR::LocationDescriptor{inst->GetArg(2).GetU64()}}, end);
    code.l(end);
}

static void EmitA32CheckMemoryAbortAt(oaknut::CodeGenerator& code, EmitContext& ctx, const A32::LocationDescriptor& current_location, oaknut::Label& end, u32 halt_mask) {
    if (!ctx.conf.check_halt_on_memory_access) {
        return;
    }

    // Frond: halt_reason is a u32, so a 64-bit load faults (SIGBUS) where it isn't 8-aligned.
    code.LDAR(Wscratch0, Xhalt);
    if (halt_mask == static_cast<u32>(HaltReason::MemoryAbort)) {
        code.TST(Wscratch0, halt_mask);
    } else {
        code.MOV(Wscratch1, halt_mask);
        code.TST(Wscratch0, Wscratch1);
    }
    code.B(EQ, end);
    EmitSetUpperLocationDescriptor(code, ctx, current_location, ctx.block.Location());
    code.MOV(Wscratch0, current_location.PC());
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
    // Frond: the block's instructions before this one ran; the interpreter charges this one.
    if (ctx.conf.enable_cycle_counting) {
        if (const u64 before = ctx.block.FrondCyclesBefore(current_location.PC())) {
            code.MOV(Xscratch0, before);
            code.SUB(Xticks, Xticks, Xscratch0);
        }
    }
    EmitRelocation(code, ctx, LinkTarget::ReturnFromRunCode);
}

// Frond: in a checked block, the run ends before this instruction when the cycles left don't reach it, as an
// interpreter checking before each instruction would end it. The block's instructions before it are charged.
template<>
void EmitIR<IR::Opcode::A32FrondCheckCycles>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    if (!a32 || !ctx.conf.enable_cycle_counting) return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const u64 before = ctx.block.FrondCyclesBefore(current_location.PC());
    const auto exit = GenSharedLabel();
    // A run can also start here, from an entry out of line (frond_resumes), when nothing the instructions before
    // left in host registers is used later (the get/set pass keeps no values across this check).
    // Only where an instruction of the block follows: a check at its end location runs nothing, and an entry there
    // would send a block that doesn't fit back to itself.
    const bool inside = current_location.PC() < A32::LocationDescriptor{ctx.block.EndLocation()}.PC();
    if (ctx.frond_checked && inside && ctx.block.GetCondition() == IR::Cond::AL && ctx.reg_alloc.NoMoreUses()) {
        ctx.fpsr.Spill();
        const auto here = GenSharedLabel();
        code.l(*here);
        ctx.deferred_emits.emplace_back([&code, &ctx, here, current_location, before, a32] {
            ctx.ebi.frond_resumes.emplace_back(current_location.SetFrondChecked(true), code.xptr<CodePtr>() - ctx.ebi.entry_point);
            // The dispatcher enters with the checked bit set; it comes off here, as at the block's start.
            code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
            code.MOV(Wscratch1, ~u32(8));
            code.AND(Wscratch0, Wscratch0, Wscratch1);
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
            // The page guard for the pages from here on, as at the block's start.
            const u32 pc = current_location.PC();
            EmitInstructionLineGuard(code, ctx, pc);
            const u32 last = A32::LocationDescriptor{ctx.block.EndLocation()}.PC() - 1;
            if (const auto* guard = a32->FrondPageGuard(A32::LocationDescriptor{ctx.block.Location()}.FPSCR().Value())) {
                for (u32 page = pc >> 12; page <= last >> 12 && page < (a32->frond_page_guard_end >> 12); page++) {
                    oaknut::Label open;
                    code.MOV(Xscratch0, reinterpret_cast<u64>(guard + page));
                    code.LDRB(Wscratch0, Xscratch0);
                    code.CBZ(Wscratch0, open);
                    code.MOV(W1, pc);
                    code.STR(W1, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
                    code.MOV(W1, page << 12);
                    EmitRelocation(code, ctx, LinkTarget::FrondPageGuardExit);
                    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
                    code.l(open);
                }
            }
            // The block's code counts the cycles left from its start.
            if (before) {
                if (oaknut::AddSubImm::is_valid(before)) {
                    code.ADD(Xticks, Xticks, before);
                } else {
                    code.MOV(Xscratch0, before);
                    code.ADD(Xticks, Xticks, Xscratch0);
                }
            }
            code.B(*here);
        });
    }
    // Exits when Xticks - before - 1 is negative; NZCV may hold the guest's flags, so no compare.
    if (before + 1 < 4096) {
        code.SUB(Xscratch0, Xticks, static_cast<u32>(before + 1));
    } else {
        code.MOV(Xscratch0, before + 1);
        code.SUB(Xscratch0, Xticks, Xscratch0);
    }
    code.TBNZ(Xscratch0, 63, *exit);
    ctx.deferred_emits.emplace_back([&code, &ctx, exit, current_location, before] {
        code.l(*exit);
        EmitSetUpperLocationDescriptor(code, ctx, current_location, ctx.block.Location());
        code.MOV(Wscratch0, current_location.PC());
        code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
        if (before) {
            code.MOV(Xscratch0, before);
            code.SUB(Xticks, Xticks, Xscratch0);
        }
        EmitRelocation(code, ctx, LinkTarget::ReturnFromRunCode);
    });
}

// Frond: the late charge log record of the code line the instruction is fetched from (A32::UserConfig::
// frond_late_fetch_lines): its address, then the cycles left less the block's cycles before it, plus 1 << 21, with
// bits 22 and 23 set. Only where the memory accesses log too (EmitFrondLateLog).
template<>
void EmitIR<IR::Opcode::A32FrondFetchLine>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    if (!a32 || !a32->frond_late_fetch_lines || !ctx.conf.frond_late_log_offset || !ctx.conf.frond_cost_hint ||
        !ctx.conf.frond_cost_hint_on || !*ctx.conf.frond_cost_hint_on || !ctx.conf.enable_cycle_counting)
        return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const u32 pc = current_location.PC();
    u64 before = ctx.block.FrondCyclesBefore(pc);
    if (a32->frond_late_high_ticks) {
        code.LSR(Xscratch0, Xticks, 32);
        before >>= 32;
    } else {
        code.MOV(Wscratch0, Xticks.toW());
    }
    const u32 word = (7u << 21) - static_cast<u32>(before);
    code.MOV(Wscratch1, word);
    code.ADD(Wscratch0, Wscratch0, Wscratch1);
    code.LSL(Xscratch0, Xscratch0, 32);
    code.MOV(Wscratch1, pc);
    code.ORR(Xscratch0, Xscratch0, Xscratch1);
    const size_t slot = *ctx.conf.frond_late_log_offset;
    code.LDR(Xscratch2, Xstate, slot);
    code.STR(Xscratch0, Xscratch2, POST_INDEXED, 8);
    code.STR(Xscratch2, Xstate, slot);
}

// Frond: before a Thumb BL or BLX pair, when the cycles left end within its first half, the interpreter runs
// from the pair, as for a block's tail (frond_deadline_halt). The block's instructions before it are charged.
template<>
void EmitIR<IR::Opcode::A32FrondCheckPair>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    if (!a32 || !ctx.conf.enable_cycle_counting || !a32->frond_deadline_halt) return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const u64 before = ctx.block.FrondCyclesBefore(current_location.PC());
    const u64 need = before + inst->GetArg(1).GetU64();
    const u32 halt = a32->frond_deadline_halt;
    const auto exit = GenSharedLabel();
    // Exits when Xticks - need - 1 is negative; NZCV may hold the guest's flags, so no compare.
    code.MOV(Xscratch0, need + 1);
    code.SUB(Xscratch0, Xticks, Xscratch0);
    code.TBNZ(Xscratch0, 63, *exit);
    ctx.deferred_emits.emplace_back([&code, &ctx, exit, current_location, before, halt] {
        oaknut::Label retry;
        code.l(*exit);
        EmitSetUpperLocationDescriptor(code, ctx, current_location, ctx.block.Location());
        code.MOV(Wscratch0, current_location.PC());
        code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
        if (before) {
            code.MOV(Xscratch0, before);
            code.SUB(Xticks, Xticks, Xscratch0);
        }
        code.MOV(Wscratch1, halt);
        code.l(retry);
        code.LDAXR(Wscratch0, Xhalt);
        code.ORR(Wscratch0, Wscratch0, Wscratch1);
        code.STLXR(Wscratch2, Wscratch0, Xhalt);
        code.CBNZ(Wscratch2, retry);
        EmitRelocation(code, ctx, LinkTarget::ReturnFromRunCode);
    });
}

// Frond: the run ends before this instruction when a callback in the one before set a deadline bit.
template<>
void EmitIR<IR::Opcode::A32FrondCheckDeadline>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    if (!a32 || !a32->frond_deadline_check || !ctx.conf.check_halt_on_memory_access) return;
    // Taken rarely: the test leaves NZCV alone and the exit is out of line.
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const auto exit = GenSharedLabel();
    const u32 mask = a32->frond_deadline_check;
    code.LDR(Wscratch0, Xhalt);
    if ((mask & (mask - 1)) == 0) {
        code.TBNZ(Wscratch0, static_cast<u8>(std::countr_zero(mask)), *exit);
    } else {
        code.MOV(Wscratch1, mask);
        code.AND(Wscratch0, Wscratch0, Wscratch1);
        code.CBNZ(Wscratch0, *exit);
    }
    const bool tails = a32->frond_compiled_tails && !ctx.frond_checked && ctx.conf.enable_cycle_counting;
    ctx.deferred_emits.emplace_back([&code, &ctx, exit, current_location, mask, tails] {
        code.l(*exit);
        EmitSetUpperLocationDescriptor(code, ctx, current_location, ctx.block.Location());
        code.MOV(Wscratch0, current_location.PC());
        code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
        // The block's instructions before this one ran; the interpreter charges this one.
        if (ctx.conf.enable_cycle_counting) {
            if (const u64 before = ctx.block.FrondCyclesBefore(current_location.PC())) {
                code.MOV(Xscratch0, before);
                code.SUB(Xticks, Xticks, Xscratch0);
            }
        }
        if (tails) {
            // The deadline bit alone (a callback's charges passed the block's guard) comes off. With cycles left the
            // dispatcher goes on in the checked version from this instruction (its frond_resumes), else the run ends.
            oaknut::Label out, retry, done;
            code.LDR(Wscratch0, Xhalt);
            code.MOV(Wscratch1, mask);
            code.CMP(Wscratch0, Wscratch1);
            code.B(NE, out);
            code.l(retry);
            code.LDAXR(Wscratch0, Xhalt);
            code.BIC(Wscratch0, Wscratch0, Wscratch1);
            code.STLXR(Wscratch2, Wscratch0, Xhalt);
            code.CBNZ(Wscratch2, retry);
            code.CMP(Xticks, 0);
            code.B(LE, out);
            code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
            code.ORR(Wscratch0, Wscratch0, 8);
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
            EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
            code.l(out);
        }
        EmitRelocation(code, ctx, LinkTarget::ReturnFromRunCode);
    });
}

template<>
void EmitIR<IR::Opcode::A32SetCheckBit>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        if (args[0].GetImmediateU1()) {
            code.MOV(Wscratch0, 1);
            code.STRB(Wscratch0, SP, offsetof(StackLayout, check_bit));
        } else {
            code.STRB(WZR, SP, offsetof(StackLayout, check_bit));
        }
    } else {
        auto Wbit = ctx.reg_alloc.ReadW(args[0]);
        RegAlloc::Realize(Wbit);
        code.STRB(Wbit, SP, offsetof(StackLayout, check_bit));
    }
}

template<>
void EmitIR<IR::Opcode::A32GetRegister>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::Reg reg = inst->GetArg(0).GetA32RegRef();

    auto Wresult = ctx.reg_alloc.WriteW(inst);
    RegAlloc::Realize(Wresult);

    // TODO: Detect if Gpr vs Fpr is more appropriate

    code.LDR(Wresult, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * static_cast<size_t>(reg));
}

template<>
void EmitIR<IR::Opcode::A32GetExtendedRegister32>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsSingleExtReg(reg));
    const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::S0);

    auto Sresult = ctx.reg_alloc.WriteS(inst);
    RegAlloc::Realize(Sresult);

    // TODO: Detect if Gpr vs Fpr is more appropriate

    code.LDR(Sresult, Xstate, offsetof(A32JitState, ext_regs) + sizeof(u32) * index);
}

template<>
void EmitIR<IR::Opcode::A32GetVector>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg) || A32::IsQuadExtReg(reg));

    if (A32::IsDoubleExtReg(reg)) {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::D0);
        auto Dresult = ctx.reg_alloc.WriteD(inst);
        RegAlloc::Realize(Dresult);
        code.LDR(Dresult, Xstate, offsetof(A32JitState, ext_regs) + sizeof(u64) * index);
    } else {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::Q0);
        auto Qresult = ctx.reg_alloc.WriteQ(inst);
        RegAlloc::Realize(Qresult);
        code.LDR(Qresult, Xstate, offsetof(A32JitState, ext_regs) + 2 * sizeof(u64) * index);
    }
}

template<>
void EmitIR<IR::Opcode::A32GetExtendedRegister64>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg));
    const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::D0);

    auto Dresult = ctx.reg_alloc.WriteD(inst);
    RegAlloc::Realize(Dresult);

    // TODO: Detect if Gpr vs Fpr is more appropriate

    code.LDR(Dresult, Xstate, offsetof(A32JitState, ext_regs) + 2 * sizeof(u32) * index);
}

template<>
void EmitIR<IR::Opcode::A32SetRegister>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::Reg reg = inst->GetArg(0).GetA32RegRef();

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto Wvalue = ctx.reg_alloc.ReadW(args[1]);
    RegAlloc::Realize(Wvalue);

    // TODO: Detect if Gpr vs Fpr is more appropriate

    code.STR(Wvalue, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * static_cast<size_t>(reg));
}

template<>
void EmitIR<IR::Opcode::A32SetExtendedRegister32>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsSingleExtReg(reg));
    const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::S0);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Svalue = ctx.reg_alloc.ReadS(args[1]);
    RegAlloc::Realize(Svalue);

    // TODO: Detect if Gpr vs Fpr is more appropriate

    code.STR(Svalue, Xstate, offsetof(A32JitState, ext_regs) + sizeof(u32) * index);
}

template<>
void EmitIR<IR::Opcode::A32SetExtendedRegister64>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg));
    const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::D0);

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Dvalue = ctx.reg_alloc.ReadD(args[1]);
    RegAlloc::Realize(Dvalue);

    // TODO: Detect if Gpr vs Fpr is more appropriate

    code.STR(Dvalue, Xstate, offsetof(A32JitState, ext_regs) + 2 * sizeof(u32) * index);
}

template<>
void EmitIR<IR::Opcode::A32SetVector>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg) || A32::IsQuadExtReg(reg));
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (A32::IsDoubleExtReg(reg)) {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::D0);
        auto Dvalue = ctx.reg_alloc.ReadD(args[1]);
        RegAlloc::Realize(Dvalue);
        code.STR(Dvalue, Xstate, offsetof(A32JitState, ext_regs) + sizeof(u64) * index);
    } else {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::Q0);
        auto Qvalue = ctx.reg_alloc.ReadQ(args[1]);
        RegAlloc::Realize(Qvalue);
        code.STR(Qvalue, Xstate, offsetof(A32JitState, ext_regs) + 2 * sizeof(u64) * index);
    }
}

template<>
void EmitIR<IR::Opcode::A32GetCpsr>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto Wcpsr = ctx.reg_alloc.WriteW(inst);
    RegAlloc::Realize(Wcpsr);

    static_assert(offsetof(A32JitState, cpsr_nzcv) + sizeof(u32) == offsetof(A32JitState, cpsr_q));

    code.LDP(Wscratch0, Wscratch1, Xstate, offsetof(A32JitState, cpsr_nzcv));
    code.LDR(Wcpsr, Xstate, offsetof(A32JitState, cpsr_jaifm));
    code.ORR(Wcpsr, Wcpsr, Wscratch0);
    code.ORR(Wcpsr, Wcpsr, Wscratch1);

    code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_ge));
    code.AND(Wscratch0, Wscratch0, 0x80808080);
    code.MOV(Wscratch1, 0x00204081);
    code.MUL(Wscratch0, Wscratch0, Wscratch1);
    code.AND(Wscratch0, Wscratch0, 0xf0000000);
    code.ORR(Wcpsr, Wcpsr, Wscratch0, LSR, 12);

    code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
    code.AND(Wscratch0, Wscratch0, 0b11);
    // 9 8 7 6 5
    //       E T
    code.ORR(Wscratch0, Wscratch0, Wscratch0, LSL, 3);
    code.AND(Wscratch0, Wscratch0, 0x11111111);
    code.ORR(Wcpsr, Wcpsr, Wscratch0, LSL, 5);
}

template<>
void EmitIR<IR::Opcode::A32SetCpsr>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wcpsr = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wcpsr);

    // NZCV, Q flags
    code.AND(Wscratch0, Wcpsr, 0xF0000000);
    code.AND(Wscratch1, Wcpsr, 1 << 27);

    static_assert(offsetof(A32JitState, cpsr_nzcv) + sizeof(u32) == offsetof(A32JitState, cpsr_q));
    code.STP(Wscratch0, Wscratch1, Xstate, offsetof(A32JitState, cpsr_nzcv));

    // GE flags
    // this does the following:
    // cpsr_ge |= mcl::bit::get_bit<19>(cpsr) ? 0xFF000000 : 0;
    // cpsr_ge |= mcl::bit::get_bit<18>(cpsr) ? 0x00FF0000 : 0;
    // cpsr_ge |= mcl::bit::get_bit<17>(cpsr) ? 0x0000FF00 : 0;
    // cpsr_ge |= mcl::bit::get_bit<16>(cpsr) ? 0x000000FF : 0;
    code.UBFX(Wscratch0, Wcpsr, 16, 4);
    code.MOV(Wscratch1, 0x00204081);
    code.MUL(Wscratch0, Wscratch0, Wscratch1);
    code.AND(Wscratch0, Wscratch0, 0x01010101);
    code.LSL(Wscratch1, Wscratch0, 8);
    code.SUB(Wscratch0, Wscratch1, Wscratch0);

    // Other flags
    code.MOV(Wscratch1, 0x010001DF);
    code.AND(Wscratch1, Wcpsr, Wscratch1);

    static_assert(offsetof(A32JitState, cpsr_jaifm) + sizeof(u32) == offsetof(A32JitState, cpsr_ge));
    code.STP(Wscratch1, Wscratch0, Xstate, offsetof(A32JitState, cpsr_jaifm));

    // IT state
    code.AND(Wscratch0, Wcpsr, 0xFC00);
    code.LSR(Wscratch1, Wcpsr, 17);
    code.AND(Wscratch1, Wscratch1, 0x300);
    code.ORR(Wscratch0, Wscratch0, Wscratch1);

    // E flag, T flag
    code.LSR(Wscratch1, Wcpsr, 8);
    code.AND(Wscratch1, Wscratch1, 0x2);
    code.ORR(Wscratch0, Wscratch0, Wscratch1);
    code.LDR(Wscratch1, Xstate, offsetof(A32JitState, upper_location_descriptor));
    code.BFXIL(Wscratch0, Wcpsr, 5, 1);
    code.AND(Wscratch1, Wscratch1, 0xFFFF0000);
    code.ORR(Wscratch0, Wscratch0, Wscratch1);
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
}

template<>
void EmitIR<IR::Opcode::A32SetCpsrNZCV>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wnzcv = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wnzcv);

    code.STR(Wnzcv, Xstate, offsetof(A32JitState, cpsr_nzcv));
}

template<>
void EmitIR<IR::Opcode::A32SetCpsrNZCVRaw>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wnzcv = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wnzcv);

    code.STR(Wnzcv, Xstate, offsetof(A32JitState, cpsr_nzcv));
}

template<>
void EmitIR<IR::Opcode::A32SetCpsrNZCVQ>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wnzcv = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wnzcv);

    static_assert(offsetof(A32JitState, cpsr_nzcv) + sizeof(u32) == offsetof(A32JitState, cpsr_q));

    code.AND(Wscratch0, Wnzcv, 0xf000'0000);
    code.AND(Wscratch1, Wnzcv, 0x0800'0000);
    code.STP(Wscratch0, Wscratch1, Xstate, offsetof(A32JitState, cpsr_nzcv));
}

template<>
void EmitIR<IR::Opcode::A32SetCpsrNZ>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto Wnz = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wnz);

    // TODO: Track latent value

    code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
    code.AND(Wscratch0, Wscratch0, 0x30000000);
    code.ORR(Wscratch0, Wscratch0, Wnz);
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
}

template<>
void EmitIR<IR::Opcode::A32SetCpsrNZC>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    // TODO: Track latent value

    if (args[0].IsImmediate()) {
        if (args[1].IsImmediate()) {
            const u32 carry = args[1].GetImmediateU1() ? 0x2000'0000 : 0;

            code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
            code.AND(Wscratch0, Wscratch0, 0x10000000);
            if (carry) {
                code.ORR(Wscratch0, Wscratch0, carry);
            }
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
        } else {
            auto Wc = ctx.reg_alloc.ReadW(args[1]);
            RegAlloc::Realize(Wc);

            code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
            code.AND(Wscratch0, Wscratch0, 0x10000000);
            code.ORR(Wscratch0, Wscratch0, Wc);
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
        }
    } else {
        if (args[1].IsImmediate()) {
            const u32 carry = args[1].GetImmediateU1() ? 0x2000'0000 : 0;
            auto Wnz = ctx.reg_alloc.ReadW(args[0]);
            RegAlloc::Realize(Wnz);

            code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
            code.AND(Wscratch0, Wscratch0, 0x10000000);
            code.ORR(Wscratch0, Wscratch0, Wnz);
            if (carry) {
                code.ORR(Wscratch0, Wscratch0, carry);
            }
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
        } else {
            auto Wnz = ctx.reg_alloc.ReadW(args[0]);
            auto Wc = ctx.reg_alloc.ReadW(args[1]);
            RegAlloc::Realize(Wnz, Wc);

            code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
            code.AND(Wscratch0, Wscratch0, 0x10000000);
            code.ORR(Wscratch0, Wscratch0, Wnz);
            code.ORR(Wscratch0, Wscratch0, Wc);
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_nzcv));
        }
    }
}

template<>
void EmitIR<IR::Opcode::A32GetCFlag>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto Wflag = ctx.reg_alloc.WriteW(inst);
    RegAlloc::Realize(Wflag);

    code.LDR(Wflag, Xstate, offsetof(A32JitState, cpsr_nzcv));
    code.AND(Wflag, Wflag, 1 << 29);
}

template<>
void EmitIR<IR::Opcode::A32OrQFlag>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wflag = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wflag);

    code.LDR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_q));
    code.ORR(Wscratch0, Wscratch0, Wflag, LSL, 27);
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_q));
}

template<>
void EmitIR<IR::Opcode::A32GetGEFlags>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto Snzcv = ctx.reg_alloc.WriteS(inst);
    RegAlloc::Realize(Snzcv);

    code.LDR(Snzcv, Xstate, offsetof(A32JitState, cpsr_ge));
}

template<>
void EmitIR<IR::Opcode::A32SetGEFlags>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto Snzcv = ctx.reg_alloc.ReadS(args[0]);
    RegAlloc::Realize(Snzcv);

    code.STR(Snzcv, Xstate, offsetof(A32JitState, cpsr_ge));
}

template<>
void EmitIR<IR::Opcode::A32SetGEFlagsCompressed>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wge = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wge);

    code.LSR(Wscratch0, Wge, 16);
    code.MOV(Wscratch1, 0x00204081);
    code.MUL(Wscratch0, Wscratch0, Wscratch1);
    code.AND(Wscratch0, Wscratch0, 0x01010101);
    code.LSL(Wscratch1, Wscratch0, 8);
    code.SUB(Wscratch0, Wscratch1, Wscratch0);
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, cpsr_ge));
}

template<>
void EmitIR<IR::Opcode::A32BXWritePC>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const u32 upper_without_t = (A32::LocationDescriptor{ctx.block.EndLocation()}.SetSingleStepping(false).UniqueHash() >> 32) & 0xFFFFFFFE;

    static_assert(offsetof(A32JitState, regs) + 16 * sizeof(u32) == offsetof(A32JitState, upper_location_descriptor));

    if (args[0].IsImmediate()) {
        const u32 new_pc = args[0].GetImmediateU32();
        const u32 mask = mcl::bit::get_bit<0>(new_pc) ? 0xFFFFFFFE : 0xFFFFFFFC;
        const u32 new_upper = upper_without_t | (mcl::bit::get_bit<0>(new_pc) ? 1 : 0);

        code.MOV(Xscratch0, (u64{new_upper} << 32) | (new_pc & mask));
        code.STUR(Xscratch0, Xstate, offsetof(A32JitState, regs) + 15 * sizeof(u32));
    } else {
        auto Wpc = ctx.reg_alloc.ReadW(args[0]);
        RegAlloc::Realize(Wpc);
        ctx.reg_alloc.SpillFlags();

        code.ANDS(Wscratch0, Wpc, 1);
        code.MOV(Wscratch1, 3);
        code.CSEL(Wscratch1, Wscratch0, Wscratch1, NE);
        code.BIC(Wscratch1, Wpc, Wscratch1);
        code.MOV(Wscratch0, upper_without_t);
        code.CINC(Wscratch0, Wscratch0, NE);
        code.STP(Wscratch1, Wscratch0, Xstate, offsetof(A32JitState, regs) + 15 * sizeof(u32));
    }
}

template<>
void EmitIR<IR::Opcode::A32UpdateUpperLocationDescriptor>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst*) {
    for (auto& inst : ctx.block) {
        if (inst.GetOpcode() == IR::Opcode::A32BXWritePC) {
            return;
        }
    }
    EmitSetUpperLocationDescriptor(code, ctx, ctx.block.EndLocation(), ctx.block.Location());
}

template<>
void EmitIR<IR::Opcode::A32CallSupervisor>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.PrepareForCall();

    if (ctx.conf.enable_cycle_counting) {
        code.LDR(X1, SP, offsetof(StackLayout, cycles_to_run));
        code.SUB(X1, X1, Xticks);
        EmitRelocation(code, ctx, LinkTarget::AddTicks);
    }

    code.MOV(W1, args[0].GetImmediateU32());
    EmitRelocation(code, ctx, LinkTarget::CallSVC);

    if (ctx.conf.enable_cycle_counting) {
        EmitRelocation(code, ctx, LinkTarget::GetTicksRemaining);
        code.STR(X0, SP, offsetof(StackLayout, cycles_to_run));
        code.MOV(Xticks, X0);
    }
}

template<>
void EmitIR<IR::Opcode::A32ExceptionRaised>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.PrepareForCall();

    if (ctx.conf.enable_cycle_counting) {
        code.LDR(X1, SP, offsetof(StackLayout, cycles_to_run));
        code.SUB(X1, X1, Xticks);
        EmitRelocation(code, ctx, LinkTarget::AddTicks);
    }

    code.MOV(W1, args[0].GetImmediateU32());
    code.MOV(W2, args[1].GetImmediateU32());
    EmitRelocation(code, ctx, LinkTarget::ExceptionRaised);

    if (ctx.conf.enable_cycle_counting) {
        EmitRelocation(code, ctx, LinkTarget::GetTicksRemaining);
        code.STR(X0, SP, offsetof(StackLayout, cycles_to_run));
        code.MOV(Xticks, X0);
    }
}

template<>
void EmitIR<IR::Opcode::A32DataSynchronizationBarrier>(oaknut::CodeGenerator& code, EmitContext&, IR::Inst*) {
    code.DSB(oaknut::BarrierOp::SY);
}

template<>
void EmitIR<IR::Opcode::A32DataMemoryBarrier>(oaknut::CodeGenerator& code, EmitContext&, IR::Inst*) {
    code.DMB(oaknut::BarrierOp::SY);
}

template<>
void EmitIR<IR::Opcode::A32InstructionSynchronizationBarrier>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst*) {
    if (!ctx.conf.hook_isb) {
        return;
    }

    ctx.reg_alloc.PrepareForCall();
    EmitRelocation(code, ctx, LinkTarget::InstructionSynchronizationBarrierRaised);
}

template<>
void EmitIR<IR::Opcode::A32GetFpscr>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto Wfpscr = ctx.reg_alloc.WriteW(inst);
    RegAlloc::Realize(Wfpscr);
    ctx.fpsr.Spill();

    static_assert(offsetof(A32JitState, fpsr) + sizeof(u32) == offsetof(A32JitState, fpsr_nzcv));

    code.LDR(Wfpscr, Xstate, offsetof(A32JitState, upper_location_descriptor));
    code.LDP(Wscratch0, Wscratch1, Xstate, offsetof(A32JitState, fpsr));
    code.AND(Wfpscr, Wfpscr, 0xffff'0000);
    code.ORR(Wscratch0, Wscratch0, Wscratch1);
    code.ORR(Wfpscr, Wfpscr, Wscratch0);
}

template<>
void EmitIR<IR::Opcode::A32SetFpscr>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wfpscr = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wfpscr);
    ctx.fpsr.Overwrite();

    static_assert(offsetof(A32JitState, fpsr) + sizeof(u32) == offsetof(A32JitState, fpsr_nzcv));

    code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
    code.MOV(Wscratch1, 0x07f7'0000);
    code.AND(Wscratch1, Wfpscr, Wscratch1);
    code.AND(Wscratch0, Wscratch0, 0x0000'ffff);
    code.ORR(Wscratch0, Wscratch0, Wscratch1);
    code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));

    code.MOV(Wscratch0, 0x0800'009f);
    code.AND(Wscratch0, Wfpscr, Wscratch0);
    code.AND(Wscratch1, Wfpscr, 0xf000'0000);
    code.STP(Wscratch0, Wscratch1, Xstate, offsetof(A32JitState, fpsr));
}

template<>
void EmitIR<IR::Opcode::A32GetFpscrNZCV>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto Wnzcv = ctx.reg_alloc.WriteW(inst);
    RegAlloc::Realize(Wnzcv);

    code.LDR(Wnzcv, Xstate, offsetof(A32JitState, fpsr_nzcv));
}

template<>
void EmitIR<IR::Opcode::A32SetFpscrNZCV>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Wnzcv = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wnzcv);

    code.STR(Wnzcv, Xstate, offsetof(A32JitState, fpsr_nzcv));
}

}  // namespace Dynarmic::Backend::Arm64
