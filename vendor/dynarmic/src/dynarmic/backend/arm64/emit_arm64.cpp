/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/emit_arm64.h"

#include <oaknut/oaknut.hpp>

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

EmittedBlockInfo EmitArm64(oaknut::CodeGenerator& code, IR::Block block, const EmitConfig& conf, FastmemManager& fastmem_manager) {
    if (conf.very_verbose_debugging_output) {
        std::puts(IR::DumpBlock(block).c_str());
    }

    EmittedBlockInfo ebi;

    FpsrManager fpsr_manager{code, conf.state_fpsr_offset};
    // Never freed: compile workers can still be using it while exit runs static destructors.
    static const std::vector<int>& gpr_order = *new std::vector<int>{GPR_ORDER};
    static const std::vector<int>& fpr_order = *new std::vector<int>{FPR_ORDER};
    RegAlloc reg_alloc{code, fpsr_manager, gpr_order, fpr_order};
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
