/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/emit_arm64.h"

#include <oaknut/oaknut.hpp>

#include "dynarmic/backend/arm64/a32_address_space.h"
#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/backend/arm64/abi.h"
#include "dynarmic/backend/arm64/emit_context.h"
#include "dynarmic/backend/arm64/fpsr_manager.h"
#include "dynarmic/backend/arm64/reg_alloc.h"
#include "dynarmic/backend/arm64/verbose_debugging_output.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

namespace Dynarmic::Backend::Arm64 {

using namespace oaknut::util;

template<>
void EmitIR<IR::Opcode::Void>(oaknut::CodeGenerator&, EmitContext&, IR::Inst*) {}

template<>
void EmitIR<IR::Opcode::Identity>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    ctx.reg_alloc.DefineAsExisting(inst, args[0]);
}

template<>
void EmitIR<IR::Opcode::Breakpoint>(oaknut::CodeGenerator& code, EmitContext&, IR::Inst*) {
    code.BRK(0);
}

template<>
void EmitIR<IR::Opcode::CallHostFunction>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    ctx.reg_alloc.PrepareForCall(args[1], args[2], args[3]);
    code.MOV(Xscratch0, args[0].GetImmediateU64());
    code.BLR(Xscratch0);
}

template<>
void EmitIR<IR::Opcode::PushRSB>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    if (!ctx.conf.HasOptimization(OptimizationFlag::ReturnStackBuffer)) {
        return;
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate());
    const IR::LocationDescriptor target{args[0].GetImmediateU64()};

    code.LDR(Wscratch2, SP, offsetof(StackLayout, rsb_ptr));
    code.ADD(Wscratch2, Wscratch2, sizeof(RSBEntry));
    code.AND(Wscratch2, Wscratch2, RSBIndexMask);
    code.STR(Wscratch2, SP, offsetof(StackLayout, rsb_ptr));
    code.ADD(Xscratch2, SP, Xscratch2);

    code.MOV(Xscratch0, target.Value());
    EmitBlockLinkRelocation(code, ctx, target, BlockRelocationType::MoveToScratch1);
    code.STP(Xscratch0, Xscratch1, Xscratch2, offsetof(StackLayout, rsb));
}

template<>
void EmitIR<IR::Opcode::GetCarryFromOp>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    [[maybe_unused]] auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(ctx.reg_alloc.WasValueDefined(inst));
}

template<>
void EmitIR<IR::Opcode::GetOverflowFromOp>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    [[maybe_unused]] auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(ctx.reg_alloc.WasValueDefined(inst));
}

template<>
void EmitIR<IR::Opcode::GetGEFromOp>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    [[maybe_unused]] auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(ctx.reg_alloc.WasValueDefined(inst));
}

template<>
void EmitIR<IR::Opcode::GetNZCVFromOp>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (ctx.reg_alloc.WasValueDefined(inst)) {
        return;
    }

    switch (args[0].GetType()) {
    case IR::Type::U32: {
        auto Wvalue = ctx.reg_alloc.ReadW(args[0]);
        auto flags = ctx.reg_alloc.WriteFlags(inst);
        RegAlloc::Realize(Wvalue, flags);

        code.TST(*Wvalue, Wvalue);
        break;
    }
    case IR::Type::U64: {
        auto Xvalue = ctx.reg_alloc.ReadX(args[0]);
        auto flags = ctx.reg_alloc.WriteFlags(inst);
        RegAlloc::Realize(Xvalue, flags);

        code.TST(*Xvalue, Xvalue);
        break;
    }
    default:
        ASSERT_FALSE("Invalid type for GetNZCVFromOp");
        break;
    }
}

template<>
void EmitIR<IR::Opcode::GetNZFromOp>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (ctx.reg_alloc.WasValueDefined(inst)) {
        return;
    }

    switch (args[0].GetType()) {
    case IR::Type::U32: {
        auto Wvalue = ctx.reg_alloc.ReadW(args[0]);
        auto flags = ctx.reg_alloc.WriteFlags(inst);
        RegAlloc::Realize(Wvalue, flags);

        code.TST(*Wvalue, *Wvalue);
        break;
    }
    case IR::Type::U64: {
        auto Xvalue = ctx.reg_alloc.ReadX(args[0]);
        auto flags = ctx.reg_alloc.WriteFlags(inst);
        RegAlloc::Realize(Xvalue, flags);

        code.TST(*Xvalue, *Xvalue);
        break;
    }
    default:
        ASSERT_FALSE("Invalid type for GetNZFromOp");
        break;
    }
}

template<>
void EmitIR<IR::Opcode::GetUpperFromOp>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    [[maybe_unused]] auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(ctx.reg_alloc.WasValueDefined(inst));
}

template<>
void EmitIR<IR::Opcode::GetLowerFromOp>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    [[maybe_unused]] auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(ctx.reg_alloc.WasValueDefined(inst));
}

template<>
void EmitIR<IR::Opcode::GetCFlagFromNZCV>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    auto Wc = ctx.reg_alloc.WriteW(inst);
    auto Wnzcv = ctx.reg_alloc.ReadW(args[0]);
    RegAlloc::Realize(Wc, Wnzcv);

    code.AND(Wc, Wnzcv, 1 << 29);
}

template<>
void EmitIR<IR::Opcode::NZCVFromPackedFlags>(oaknut::CodeGenerator&, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    ctx.reg_alloc.DefineAsExisting(inst, args[0]);
}

static void EmitAddCycles(oaknut::CodeGenerator& code, EmitContext& ctx, size_t cycles_to_add) {
    if (!ctx.conf.enable_cycle_counting) {
        return;
    }
    if (cycles_to_add == 0) {
        return;
    }

    if (oaknut::AddSubImm::is_valid(cycles_to_add)) {
        code.SUB(Xticks, Xticks, cycles_to_add);
    } else {
        code.MOV(Xscratch1, cycles_to_add);
        code.SUB(Xticks, Xticks, Xscratch1);
    }
}

#if defined(__linux__)
static void EmitLearnedLoop(oaknut::CodeGenerator& code, EmitContext& ctx) {
    const auto& loop = ctx.block.frond_loop;
    const auto& conf = *ctx.conf.frond_page_guard_config;
    const auto reg = [](u32 r) { return offsetof(A32JitState, regs) + 4 * r; };
    const auto before = code.offset();
    oaknut::Label hot, slow;
    code.LDR(W0, Xhalt);
    code.CBNZ(W0, slow);
    // The guest thread owns the warmup byte until the code cache is cleared.
    code.MOV(X1, reinterpret_cast<u64>(ctx.conf.frond_call_owner->NewLoopWarmup()));
    code.LDRB(W0, X1);
    code.CBZ(W0, hot);
    code.SUB(W0, W0, 1);
    code.STRB(W0, X1);
    code.B(slow);
    code.l(hot);
    code.LDR(W0, Xstate, reg(loop.count));
    code.CMP(W0, 2);
    code.B(LT, slow);
    // Keep the final iteration in the ordinary block, including the exit condition.
    if (loop.kind == IR::Block::FrondLoop::Countdown) {
        code.SUB(W1, W0, 1);
        code.MOV(W2, 64);
        code.CMP(W1, W2);
        code.CSEL(W1, W1, W2, LO);
        code.ADD(W2, W1, W1, LSL, 2);
        code.CMP(Xticks, X2);
        code.B(LE, slow);
        code.SUB(Xticks, Xticks, X2);
        code.SUB(W0, W0, W1);
    } else {
        oaknut::Label next, done;
        code.MOV(X1, reinterpret_cast<u64>(conf.frond_cost_hint_on));
        code.LDRB(W1, X1);
        code.CBZ(W1, slow);
        code.MOV(X2, reinterpret_cast<u64>(conf.frond_cost_hint));
        code.LDR(W1, X2, 3072 * 4);
        code.CBNZ(W1, slow);
        code.LDR(W3, Xstate, reg(loop.src));
        code.LDR(W4, Xstate, reg(loop.table));
        code.TST(W4, 3);
        code.B(NE, slow);
        code.AND(W1, W4, 4095);
        code.CMP(W1, 3072);
        code.B(HI, slow);
        // Split read tables hold a bias. Ordinary tables hold a tagged page base.
        const auto page = [&](oaknut::XReg addr, oaknut::XReg bias) {
            code.LSR(X1, addr, 12);
            code.LDR(bias, Xpagetable, X1, LSL, 3);
            if (!ctx.conf.frond_split_page_tables) code.AND(bias, bias, ~u64(1));
            code.CBZ(bias, slow);
            if (!ctx.conf.frond_split_page_tables) code.SUB(bias, bias, X1, LSL, 12);
        };
        const auto hit = [&](oaknut::WReg addr, oaknut::Label& miss) {
            code.UBFX(W1, addr, 5, 10);
            code.LDR(W1, X2, X1, LSL, 2);
            code.EOR(W1, W1, addr);
            code.CMP(W1, 31);
            code.B(HI, miss);
        };
        hit(W3, slow);
        page(X3, X5);
        page(X4, X6);
        code.LDR(W7, Xstate, reg(loop.sum));
        code.l(next);
        code.CMP(Xticks, 12 + ctx.frond_guard);
        code.B(LE, done);
        code.LDR(W1, Xhalt);
        code.CBNZ(W1, done);
        code.ADD(X8, X5, X3);
        code.LDRB(W8, X8);
        code.EOR(W8, W8, W7);
        code.AND(W8, W8, 255);
        code.ADD(W9, W4, W8, LSL, 2);
        hit(W9, done);
        code.ADD(X9, X6, X9);
        code.LDR(W9, X9);
        code.STR(W8, Xstate, reg(loop.index));
        code.STR(W9, Xstate, reg(loop.value));
        code.EOR(W7, W9, W7, LSR, 8);
        code.SUB(Xticks, Xticks, 12);
        code.ADD(W3, W3, 1);
        code.SUB(W0, W0, 1);
        code.CMP(W0, 1);
        code.B(EQ, done);
        code.TST(W3, 31);
        code.B(NE, next);
        code.l(done);
        code.LDR(W1, Xstate, reg(loop.count));
        code.SUBS(W1, W1, W0);
        code.B(EQ, slow);
        code.STR(W3, Xstate, reg(loop.src));
        code.STR(W7, Xstate, reg(loop.sum));
    }
    if (conf.frond_loop_passes) {
        code.MOV(X2, reinterpret_cast<u64>(conf.frond_loop_passes));
        code.LDR(X3, X2);
        code.ADD(X3, X3, X1);
        code.STR(X3, X2);
    }
    code.STR(W0, Xstate, reg(loop.count));
    code.MOV(W1, 1u << 29);
    code.STR(W1, Xstate, offsetof(A32JitState, cpsr_nzcv));
    code.l(slow);
    ctx.ebi.frond_stub_bytes += static_cast<size_t>(code.offset() - before);
}

static void EmitLearnedCall(oaknut::CodeGenerator& code, EmitContext& ctx) {
    const A32::LocationDescriptor loc{ctx.block.Location()};
    if (loc.SingleStepping() || loc.TFlag() || loc.EFlag() || loc.IT().Value() ||
        loc.PC() < 0x02000000 || loc.PC() >= 0x80000000) return;
    auto* site = ctx.conf.frond_call_owner->NewLearnedSite(loc.PC(), loc.FPSCR().Value());
    if (!site) return;

    // At entry the guest registers and NZCV are in memory. Xticks and Xstate are callee-saved.
    const auto before = code.offset();
    oaknut::Label fallback;
    code.MOV(X0, Xstate);
    code.MOV(X1, Xticks);
    code.MOV(X2, reinterpret_cast<u64>(site));
    code.MOV(X3, Xhalt);
    code.MOV(Xscratch0, reinterpret_cast<u64>(&A32AddressSpace::VisitLearnedCall));
    code.BLR(Xscratch0);
    code.CBZ(X0, fallback);
    code.SUB(Xticks, Xticks, X0);
    EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
    code.l(fallback);
    ctx.ebi.frond_stub_bytes += static_cast<size_t>(code.offset() - before);
}
#endif

EmittedBlockInfo EmitArm64(oaknut::CodeGenerator& code, IR::Block block, const EmitConfig& conf, FastmemManager& fastmem_manager) {
    if (conf.very_verbose_debugging_output) {
        std::puts(IR::DumpBlock(block).c_str());
    }

    EmittedBlockInfo ebi;

    FpsrManager fpsr_manager{code, conf.state_fpsr_offset};
    // Never freed: compile workers can still be using it while exit runs static destructors.
    static const std::vector<int>& gpr_order = *new std::vector<int>{GPR_ORDER};
    static const std::vector<int>& fpr_order = *new std::vector<int>{FPR_ORDER};
    // A32 blocks with cache hints keep their address in the callee-saved X23.
    static const auto& hint_order = *([] {
        auto* order = new std::vector<int>;
        for (int reg : GPR_ORDER) if (reg != 23) order->push_back(reg);
        return order;
    }());
    RegAlloc reg_alloc{code, fpsr_manager, conf.frond_cost_hint && conf.frond_cost_hint_entries ? hint_order : gpr_order, fpr_order};
    EmitContext ctx{block, reg_alloc, conf, ebi, fpsr_manager, fastmem_manager, {}};

    ebi.entry_point = code.xptr<CodePtr>();

    EmitInstructionLineGuard(code, ctx, A32::LocationDescriptor{block.Location()}.PC());

    // Frond: the page guard (A32::UserConfig::frond_page_guard), before anything runs.
    const auto* guard_config = conf.frond_page_guard_config;
    const auto* guard = guard_config
                          ? guard_config->FrondPageGuard(A32::LocationDescriptor{block.Location()}.FPSCR().Value())
                          : nullptr;
    if (guard) {
        const u32 first = A32::LocationDescriptor{block.Location()}.PC();
        const u32 last = A32::LocationDescriptor{block.EndLocation()}.PC() - 1;
        for (u32 page = first >> 12; page <= last >> 12 && page < (guard_config->frond_page_guard_end >> 12); page++) {
            const auto guarded = GenSharedLabel();
            code.MOV(Xscratch0, reinterpret_cast<u64>(guard + page));
            code.LDRB(Wscratch0, Xscratch0);
            code.CBNZ(Wscratch0, *guarded);
            ctx.deferred_emits.emplace_back([&code, &ctx, guarded, first, page] {
                code.l(*guarded);
                code.MOV(W1, first);
                code.STR(W1, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
                code.MOV(W1, page << 12);
                EmitRelocation(code, ctx, LinkTarget::FrondPageGuardExit);
                EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
            });
        }
    }

    // Frond: a checked block is only entered from a normal block's tail exit through the dispatcher, which looked it up
    // with the checked bit in the upper location descriptor; the bit comes off at once.
    const bool frond_checked = guard_config && A32::LocationDescriptor{block.Location()}.FrondChecked();
    if (frond_checked) {
        ctx.frond_checked = true;
        code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
        code.MOV(Wscratch1, ~u32(8));
        code.AND(Wscratch0, Wscratch0, Wscratch1);
        code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
    }

    // Frond: a block whose instructions before its last don't fit in the cycles left, condition passed or failed, goes
    // to its checked version (A32::UserConfig::frond_compiled_tails) or to the interpreter (frond_deadline_halt).
    if (guard_config && guard_config->FrondDeadlineChecks() && !frond_checked) {
        const u32 first = A32::LocationDescriptor{block.Location()}.PC();
        const u32 end_pc = A32::LocationDescriptor{block.EndLocation()}.PC();
        ctx.frond_guard = static_cast<u32>(block.FrondLastStart(end_pc));
        const u64 last = block.FrondEntryNeed(end_pc);
        // Every block has the check, so links to it needn't check the cycles left: one with no cycles left
        // returns at its start.
        const auto tail = GenSharedLabel();
        if (last < 4096) {
            code.CMP(Xticks, static_cast<u32>(last));
        } else {
            code.MOV(Xscratch0, last);
            code.CMP(Xticks, Xscratch0);
        }
        code.B(LE, *tail);
        const u32 halt = guard_config->frond_deadline_halt;
        const bool compiled_tails = guard_config->frond_compiled_tails;
        ctx.deferred_emits.emplace_back([&code, &ctx, tail, first, halt, last, compiled_tails] {
            code.l(*tail);
            code.MOV(Wscratch0, first);
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
            if (last && compiled_tails) {
                // Cycles are left (the dispatcher only enters with some): the checked version runs them.
                oaknut::Label out;
                code.CMP(Xticks, 0);
                code.B(LE, out);
                code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
                code.MOV(Wscratch1, 8);
                code.ORR(Wscratch0, Wscratch0, Wscratch1);
                code.STR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
                EmitRelocation(code, ctx, LinkTarget::ReturnToDispatcher);
                code.l(out);
            } else if (last) {
                // Cycles are left (the dispatcher only enters with some): the interpreter runs them.
                oaknut::Label out, retry;
                code.CMP(Xticks, 0);
                code.B(LE, out);
                code.MOV(Wscratch1, halt);
                code.l(retry);
                code.LDAXR(Wscratch0, Xhalt);
                code.ORR(Wscratch0, Wscratch0, Wscratch1);
                code.STLXR(Wscratch2, Wscratch0, Xhalt);
                code.CBNZ(Wscratch2, retry);
                code.l(out);
            }
            EmitRelocation(code, ctx, LinkTarget::ReturnFromRunCode);
        });
#if defined(__linux__)
        if (block.frond_loop.kind != IR::Block::FrondLoop::None && conf.frond_call_owner) EmitLearnedLoop(code, ctx);
        if (block.frond_learn_call && conf.frond_call_owner) EmitLearnedCall(code, ctx);
#endif
    }

    if (ctx.block.GetCondition() == IR::Cond::AL) {
        ASSERT(!ctx.block.HasConditionFailedLocation());
    } else {
        ASSERT(ctx.block.HasConditionFailedLocation());
        oaknut::Label pass;

        pass = conf.emit_cond(code, ctx, ctx.block.GetCondition());
        // Frond: in a checked block, failed instructions that may not all fit go to the interpreter.
        if (frond_checked && ctx.block.ConditionFailedCycleCount() > 1) {
            const u64 need = ctx.block.ConditionFailedCycleCount() - 1;
            const u32 first = A32::LocationDescriptor{block.Location()}.PC();
            const u32 halt = guard_config->frond_deadline_halt;
            const auto tail = GenSharedLabel();
            code.MOV(Xscratch0, need);
            code.CMP(Xticks, Xscratch0);
            code.B(LE, *tail);
            ctx.deferred_emits.emplace_back([&code, &ctx, tail, first, halt] {
                oaknut::Label retry;
                code.l(*tail);
                code.MOV(Wscratch0, first);
                code.STR(Wscratch0, Xstate, offsetof(A32JitState, regs) + sizeof(u32) * 15);
                code.MOV(Wscratch1, halt);
                code.l(retry);
                code.LDAXR(Wscratch0, Xhalt);
                code.ORR(Wscratch0, Wscratch0, Wscratch1);
                code.STLXR(Wscratch2, Wscratch0, Xhalt);
                code.CBNZ(Wscratch2, retry);
                EmitRelocation(code, ctx, LinkTarget::ReturnFromRunCode);
            });
        }
        EmitAddCycles(code, ctx, ctx.block.ConditionFailedCycleCount());
        conf.emit_condition_failed_terminal(code, ctx);

        code.l(pass);
    }

    for (auto iter = block.begin(); iter != block.end(); ++iter) {
        IR::Inst* inst = &*iter;

        switch (inst->GetOpcode()) {
#define OPCODE(name, type, ...)                    \
    case IR::Opcode::name:                         \
        EmitIR<IR::Opcode::name>(code, ctx, inst); \
        break;
#define A32OPC(name, type, ...)                         \
    case IR::Opcode::A32##name:                         \
        EmitIR<IR::Opcode::A32##name>(code, ctx, inst); \
        break;
#define A64OPC(name, type, ...)                         \
    case IR::Opcode::A64##name:                         \
        EmitIR<IR::Opcode::A64##name>(code, ctx, inst); \
        break;
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC
        default:
            ASSERT_FALSE("Invalid opcode: {}", inst->GetOpcode());
            break;
        }

        reg_alloc.UpdateAllUses();
#ifndef NDEBUG
        reg_alloc.AssertAllUnlocked();
#endif

        if (conf.very_verbose_debugging_output) {
            EmitVerboseDebuggingOutput(code, ctx);
        }
    }

    fpsr_manager.Spill();

    reg_alloc.AssertNoMoreUses();

    EmitAddCycles(code, ctx, block.CycleCount());
    conf.emit_terminal(code, ctx);
    code.BRK(0);

    for (const auto& deferred_emit : ctx.deferred_emits) {
        deferred_emit();
    }
    code.BRK(0);

    ebi.size = code.xptr<CodePtr>() - ebi.entry_point;
    return ebi;
}

void EmitRelocation(oaknut::CodeGenerator& code, EmitContext& ctx, LinkTarget link_target) {
    ctx.ebi.relocations.emplace_back(Relocation{code.xptr<CodePtr>() - ctx.ebi.entry_point, link_target});
    code.NOP();
}

void EmitBlockLinkRelocation(oaknut::CodeGenerator& code, EmitContext& ctx, const IR::LocationDescriptor& descriptor, BlockRelocationType type) {
    ctx.ebi.block_relocations[descriptor].emplace_back(BlockRelocation{code.xptr<CodePtr>() - ctx.ebi.entry_point, type});
    switch (type) {
    case BlockRelocationType::Branch:
        code.NOP();
        break;
    case BlockRelocationType::MoveToScratch1:
        code.BRK(0);
        code.NOP();
        break;
    default:
        UNREACHABLE();
    }
}

}  // namespace Dynarmic::Backend::Arm64
