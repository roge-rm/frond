/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/emit_arm64_memory.h"

#include <optional>
#include <utility>

#include <mcl/bit_cast.hpp>
#include <oaknut/oaknut.hpp>

#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/backend/arm64/abi.h"
#include "dynarmic/backend/arm64/emit_arm64.h"
#include "dynarmic/backend/arm64/emit_context.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/backend/arm64/fastmem.h"
#include "dynarmic/backend/arm64/fpsr_manager.h"
#include "dynarmic/backend/arm64/reg_alloc.h"
#include "dynarmic/ir/acc_type.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

namespace Dynarmic::Backend::Arm64 {

using namespace oaknut::util;

namespace {

bool IsOrdered(IR::AccType acctype) {
    return acctype == IR::AccType::ORDERED || acctype == IR::AccType::ORDEREDRW || acctype == IR::AccType::LIMITEDORDERED;
}

LinkTarget ReadMemoryLinkTarget(size_t bitsize) {
    switch (bitsize) {
    case 8:
        return LinkTarget::ReadMemory8;
    case 16:
        return LinkTarget::ReadMemory16;
    case 32:
        return LinkTarget::ReadMemory32;
    case 64:
        return LinkTarget::ReadMemory64;
    case 128:
        return LinkTarget::ReadMemory128;
    }
    UNREACHABLE();
}

LinkTarget WriteMemoryLinkTarget(size_t bitsize) {
    switch (bitsize) {
    case 8:
        return LinkTarget::WriteMemory8;
    case 16:
        return LinkTarget::WriteMemory16;
    case 32:
        return LinkTarget::WriteMemory32;
    case 64:
        return LinkTarget::WriteMemory64;
    case 128:
        return LinkTarget::WriteMemory128;
    }
    UNREACHABLE();
}

LinkTarget WrappedReadMemoryLinkTarget(EmitContext& ctx, size_t bitsize) {
    // Frond: called once the whole block is allocated, for its deferred code.
    const bool gpr = ctx.conf.frond_page_guard_config && !ctx.reg_alloc.UsedFprs();
    switch (bitsize) {
    case 8:
        return gpr ? LinkTarget::FrondWrappedReadMemory8Gpr : LinkTarget::WrappedReadMemory8;
    case 16:
        return gpr ? LinkTarget::FrondWrappedReadMemory16Gpr : LinkTarget::WrappedReadMemory16;
    case 32:
        return gpr ? LinkTarget::FrondWrappedReadMemory32Gpr : LinkTarget::WrappedReadMemory32;
    case 64:
        return LinkTarget::WrappedReadMemory64;
    case 128:
        return LinkTarget::WrappedReadMemory128;
    }
    UNREACHABLE();
}

LinkTarget WrappedWriteMemoryLinkTarget(EmitContext& ctx, size_t bitsize) {
    // Frond: called once the whole block is allocated, for its deferred code.
    const bool gpr = ctx.conf.frond_page_guard_config && !ctx.reg_alloc.UsedFprs();
    switch (bitsize) {
    case 8:
        return gpr ? LinkTarget::FrondWrappedWriteMemory8Gpr : LinkTarget::WrappedWriteMemory8;
    case 16:
        return gpr ? LinkTarget::FrondWrappedWriteMemory16Gpr : LinkTarget::WrappedWriteMemory16;
    case 32:
        return gpr ? LinkTarget::FrondWrappedWriteMemory32Gpr : LinkTarget::WrappedWriteMemory32;
    case 64:
        return LinkTarget::WrappedWriteMemory64;
    case 128:
        return LinkTarget::WrappedWriteMemory128;
    }
    UNREACHABLE();
}

LinkTarget ExclusiveReadMemoryLinkTarget(size_t bitsize) {
    switch (bitsize) {
    case 8:
        return LinkTarget::ExclusiveReadMemory8;
    case 16:
        return LinkTarget::ExclusiveReadMemory16;
    case 32:
        return LinkTarget::ExclusiveReadMemory32;
    case 64:
        return LinkTarget::ExclusiveReadMemory64;
    case 128:
        return LinkTarget::ExclusiveReadMemory128;
    }
    UNREACHABLE();
}

LinkTarget ExclusiveWriteMemoryLinkTarget(size_t bitsize) {
    switch (bitsize) {
    case 8:
        return LinkTarget::ExclusiveWriteMemory8;
    case 16:
        return LinkTarget::ExclusiveWriteMemory16;
    case 32:
        return LinkTarget::ExclusiveWriteMemory32;
    case 64:
        return LinkTarget::ExclusiveWriteMemory64;
    case 128:
        return LinkTarget::ExclusiveWriteMemory128;
    }
    UNREACHABLE();
}

// Frond: with the cost hint, the data cache model's clock in a memory callback counts the block's cycles
// through the accessing instruction, as the interpreter's clock does (Jit::FrondCyclesInBlockNow). The count
// is noted for the access's checks (frond_through) and stored in the hint's word at 12300 around its
// callback calls. Xscratch0 and Xscratch1 are free where these are emitted.
u32 FrondNoteThrough(EmitContext& ctx, IR::Inst* inst) {
    ctx.frond_through = 0;
    if (!ctx.conf.frond_cost_hint || !ctx.conf.enable_cycle_counting) return 0;
    const u64 through = ctx.block.FrondCyclesThrough(static_cast<u32>(inst->GetArg(0).GetU64()));
    // Late charges on clocks << 32 | instructions ticks: the clocks.
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    ctx.frond_through = static_cast<u32>(ctx.conf.frond_late_log_offset && a32 && a32->frond_late_high_ticks ? through >> 32 : through);
    return ctx.frond_through;
}

// With A32::UserConfig::frond_access_pc, the accessing instruction's PC with bit 32 set, stored before its callback
// calls (FrondCyclesNow); 0 without.
u64 FrondAccessPcOf(EmitContext& ctx, IR::Inst* inst) {
    if (!ctx.conf.frond_page_guard_config || !ctx.conf.frond_page_guard_config->frond_access_pc) return 0;
    return (u64(1) << 32) | static_cast<u32>(inst->GetArg(0).GetU64());
}

void FrondCyclesNow(oaknut::CodeGenerator& code, EmitContext& ctx, u32 through, bool set, u64 access_pc = 0) {
    if (set && access_pc) {
        code.MOV(Wscratch0, static_cast<u32>(access_pc));
        code.STR(Wscratch0, Xstate, offsetof(A32JitState, frond_access_pc));
    }
    if (!through) return;
    code.LDR(Xscratch1, Xstate, offsetof(A32JitState, frond_cost_hint));
    if (set) {
        code.MOV(Wscratch0, through);
        code.STR(Wscratch0, Xscratch1, 12300);
        // With deadline checks the block's guard goes with it (Jit::FrondBlockGuardNow).
        if (ctx.conf.frond_page_guard_config && ctx.conf.frond_page_guard_config->FrondDeadlineChecks()) {
            code.MOV(Wscratch0, ctx.frond_guard);
            code.STR(Wscratch0, Xstate, offsetof(A32JitState, frond_block_guard));
        }
    } else {
        code.STR(WZR, Xscratch1, 12300);
    }
}

// Zero-extends a read callback's result in X0, which can have anything above bitsize.
template<size_t bitsize>
void ZeroExtendReadResult(oaknut::CodeGenerator& code) {
    if constexpr (bitsize == 8) {
        code.UXTB(W0, W0);
    } else if constexpr (bitsize == 16) {
        code.UXTH(W0, W0);
    } else if constexpr (bitsize == 32) {
        code.MOV(W0, W0);
    }
}

template<size_t bitsize>
void CallbackOnlyEmitReadMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.PrepareForCall({}, args[1]);
    const bool ordered = IsOrdered(args[2].GetImmediateAccType());
    const u32 through = FrondNoteThrough(ctx, inst);
    const u64 apc = FrondAccessPcOf(ctx, inst);
    ctx.frond_through = 0;

    FrondCyclesNow(code, ctx, through, true, apc);
    EmitRelocation(code, ctx, ReadMemoryLinkTarget(bitsize));
    ZeroExtendReadResult<bitsize>(code);
    FrondCyclesNow(code, ctx, through, false);
    oaknut::Label end;
    ctx.conf.emit_check_memory_abort(code, ctx, inst, end);
    code.l(end);
    if (ordered) {
        code.DMB(oaknut::BarrierOp::ISH);
    }

    if constexpr (bitsize == 128) {
        code.MOV(Q8.B16(), Q0.B16());
        ctx.reg_alloc.DefineAsRegister(inst, Q8);
    } else {
        ctx.reg_alloc.DefineAsRegister(inst, X0);
    }
}

template<size_t bitsize>
void CallbackOnlyEmitExclusiveReadMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.PrepareForCall({}, args[1]);
    const bool ordered = IsOrdered(args[2].GetImmediateAccType());

    code.MOV(Wscratch0, 1);
    code.STRB(Wscratch0, Xstate, ctx.conf.state_exclusive_state_offset);
    EmitRelocation(code, ctx, ExclusiveReadMemoryLinkTarget(bitsize));
    ZeroExtendReadResult<bitsize>(code);
    if (ordered) {
        code.DMB(oaknut::BarrierOp::ISH);
    }

    if constexpr (bitsize == 128) {
        code.MOV(Q8.B16(), Q0.B16());
        ctx.reg_alloc.DefineAsRegister(inst, Q8);
    } else {
        ctx.reg_alloc.DefineAsRegister(inst, X0);
    }
}

template<size_t bitsize>
void CallbackOnlyEmitWriteMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.PrepareForCall({}, args[1], args[2]);
    const bool ordered = IsOrdered(args[3].GetImmediateAccType());
    const u32 through = FrondNoteThrough(ctx, inst);
    const u64 apc = FrondAccessPcOf(ctx, inst);
    ctx.frond_through = 0;

    if (ordered) {
        code.DMB(oaknut::BarrierOp::ISH);
    }
    FrondCyclesNow(code, ctx, through, true, apc);
    EmitRelocation(code, ctx, WriteMemoryLinkTarget(bitsize));
    FrondCyclesNow(code, ctx, through, false);
    oaknut::Label end;
    ctx.conf.emit_check_memory_abort(code, ctx, inst, end);
    code.l(end);
    if (ordered) {
        code.DMB(oaknut::BarrierOp::ISH);
    }
}

template<size_t bitsize>
void CallbackOnlyEmitExclusiveWriteMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.PrepareForCall({}, args[1], args[2]);
    const bool ordered = IsOrdered(args[3].GetImmediateAccType());

    oaknut::Label end;

    if (ordered) {
        code.DMB(oaknut::BarrierOp::ISH);
    }
    code.MOV(W0, 1);
    code.LDRB(Wscratch0, Xstate, ctx.conf.state_exclusive_state_offset);
    code.CBZ(Wscratch0, end);
    code.STRB(WZR, Xstate, ctx.conf.state_exclusive_state_offset);
    EmitRelocation(code, ctx, ExclusiveWriteMemoryLinkTarget(bitsize));
    if (ordered) {
        code.DMB(oaknut::BarrierOp::ISH);
    }
    code.l(end);
    ctx.reg_alloc.DefineAsRegister(inst, X0);
}

constexpr size_t page_bits = 12;
constexpr size_t page_size = 1 << page_bits;
constexpr size_t page_mask = (1 << page_bits) - 1;

// This function may use Xscratch0 as a scratch register
// Trashes NZCV
template<size_t bitsize>
void EmitDetectMisalignedVAddr(oaknut::CodeGenerator& code, EmitContext& ctx, oaknut::XReg Xaddr, const SharedLabel& fallback) {
    static_assert(bitsize == 8 || bitsize == 16 || bitsize == 32 || bitsize == 64 || bitsize == 128);

    if (bitsize == 8 || (ctx.conf.detect_misaligned_access_via_page_table & bitsize) == 0) {
        return;
    }

    if (!ctx.conf.only_detect_misalignment_via_page_table_on_page_boundary) {
        const u64 align_mask = []() -> u64 {
            switch (bitsize) {
            case 16:
                return 0b1;
            case 32:
                return 0b11;
            case 64:
                return 0b111;
            case 128:
                return 0b1111;
            default:
                UNREACHABLE();
            }
        }();

        code.TST(Xaddr, align_mask);
        code.B(NE, *fallback);
    } else {
        // If (addr & page_mask) > page_size - byte_size, use fallback.
        code.AND(Xscratch0, Xaddr, page_mask);
        code.CMP(Xscratch0, page_size - bitsize / 8);
        code.B(HI, *fallback);
    }
}

// Frond: late charges (A32::UserConfig::frond_late_log) are on for this block: no hint check, a log record
// for each access the page table takes.
static bool FrondLateOn(const EmitContext& ctx) {
    return ctx.conf.frond_late_log_offset && ctx.conf.frond_cost_hint && ctx.conf.frond_cost_hint_on && *ctx.conf.frond_cost_hint_on && ctx.conf.enable_cycle_counting;
}

// Frond: the data cache hint (A32::UserConfig::frond_cost_hint) is on for this block.
static bool FrondHintOn(const EmitContext& ctx) {
    return !ctx.conf.frond_late_log_offset && ctx.conf.frond_cost_hint && ctx.conf.frond_cost_hint_entries && ctx.conf.frond_cost_hint_on && *ctx.conf.frond_cost_hint_on && ctx.conf.enable_cycle_counting;
}

// Frond: the late charge log record of an access the page table took, after the access: the address in
// Xoffset's low word, then the cycles left less through plus 1 << 21, bit 22 for a store, bit 23 for 64 bits.
// Uses Xscratch0 and Xscratch2.
template<size_t bitsize, bool write>
void EmitFrondLateLog(oaknut::CodeGenerator& code, EmitContext& ctx, oaknut::XReg Xoffset, u32 through) {
    if (!FrondLateOn(ctx)) return;
    const u32 flags = (1u << 21) | (write ? 1u << 22 : 0) | (bitsize == 64 ? 1u << 23 : 0);
    const size_t slot = *ctx.conf.frond_late_log_offset;
    const A32::UserConfig* a32 = ctx.conf.frond_page_guard_config;
    if (a32 && a32->frond_late_high_ticks) {
        // Ticks are clocks << 32 | instructions: the clocks left, less the clocks through.
        code.LSR(Xscratch0, Xticks, 32);
        if (through >= 4096) {
            code.MOV(Wscratch2, through);
            code.SUB(Wscratch0, Wscratch0, Wscratch2);
        } else if (through) {
            code.SUB(Wscratch0, Wscratch0, through);
        }
        code.ADD(Wscratch0, Wscratch0, flags);
        code.LDR(Xscratch2, Xstate, slot);
    } else {
    code.LDR(Xscratch2, Xstate, slot);
    if (through < 4096) {
        if (through) {
            code.SUB(Wscratch0, Xticks.toW(), through);
            code.ADD(Wscratch0, Wscratch0, flags);
        } else {
            code.ADD(Wscratch0, Xticks.toW(), flags);
        }
    } else {
        code.MOV(Wscratch0, flags - through);
        code.ADD(Wscratch0, Wscratch0, Xticks.toW());
    }
    }
    // One 64-bit store, single-copy atomic: the model thread never sees half a record.
    code.LSL(Xscratch0, Xscratch0, 32);
    code.BFI(Xscratch0, Xoffset, 0, 32);
    code.STR(Xscratch0, Xscratch2, POST_INDEXED, 8);
    code.STR(Xscratch2, Xstate, slot);
    // The code cache counts the record as the two-word store it replaced (LSL and BFI aren't counted), so blocks
    // fill it as before.
    ctx.ebi.frond_stub_bytes += 8;
}

template<size_t bitsize, bool write>
void EmitMemoryAccessChecks(oaknut::CodeGenerator& code, EmitContext& ctx, oaknut::XReg Xaddr, const SharedLabel& fallback) {
    EmitDetectMisalignedVAddr<bitsize>(code, ctx, Xaddr, fallback);

    // Frond: the data cache hint (A32::UserConfig::frond_cost_hint).
    if (FrondHintOn(ctx)) {
        // With frond_fcse_mva the entries are by MVA below 32 MiB (A32::UserConfig::frond_fcse_mva), in Wkey
        // (Wscratch2) for the compares; the index bits are the address's.
        const bool mva = ctx.conf.frond_fcse_pid_offset.has_value();
        const oaknut::WReg Wkey = mva ? Wscratch2 : Xaddr.toW();
        const auto key_into = [&code, &ctx, Xaddr](oaknut::WReg out, oaknut::WReg pid) {
            code.LDR(pid, Xstate, *ctx.conf.frond_fcse_pid_offset);
            code.TST(Xaddr.toW(), 0xfe000000);
            code.CSEL(pid, pid, WZR, EQ);
            code.ORR(out, pid, Xaddr.toW());
        };
        if (mva) key_into(Wscratch2, Wscratch2);
        code.LDR(Wscratch0, X23, 3072 * 4);
        code.CMP(Xticks, Xscratch0);
        {
            const SharedLabel check = GenSharedLabel(), resume = GenSharedLabel();
            code.B(LE, *check);
            code.l(*resume);
            ctx.deferred_emits.emplace_back([&code, check, resume, fallback] {
                code.l(*check);
                code.LDR(Wscratch0, X23, 12296);
                code.CBZ(Wscratch0, *fallback);
                code.B(*resume);
            });
        }
        if constexpr (write) {
            // A store: a dirty half (store) or a write buffer entry it joins (join, joinStart[i] at or after
            // its clock runBase - Xticks + pending, with Xticks at most budget). Xscratch2 is free here.
            // One that does neither goes to the store thunk (EmitFrondStoreThunk) when there is one, and to
            // the callbacks when that leaves it.
            const SharedLabel hit = GenSharedLabel();
            SharedLabel miss = fallback;
            if (ctx.conf.frond_store_thunk && bitsize <= 32) {
                const SharedLabel thunk_entry = GenSharedLabel();
                miss = thunk_entry;
                // The thunk takes the block's guard above the cycles through the store (EmitFrondStoreThunk).
                const u64 through = ctx.frond_through | u64(ctx.frond_guard) << 32;
                ctx.deferred_emits.emplace_back([&code, &ctx, Xaddr, fallback, hit, thunk_entry, through, mva, key_into] {
                    const std::ptrdiff_t before = code.offset();
                    code.l(*thunk_entry);
                    // The thunk takes the MVA with frond_fcse_mva (Wscratch2 has been reused).
                    if (mva) key_into(Wscratch0, Wscratch1);
                    else code.MOV(Wscratch0, Xaddr.toW());
                    code.MOV(Xscratch1, through);
                    EmitRelocation(code, ctx, LinkTarget::FrondStoreThunk);
                    code.CBNZ(Wscratch0, *fallback);
                    if (mva) key_into(Wscratch2, Wscratch2);
                    code.B(*hit);
                    ctx.ebi.frond_stub_bytes += static_cast<size_t>(code.offset() - before);
                });
            }
            code.UBFX(Wscratch0, Xaddr.toW(), 4, 11);
            code.ADD(Wscratch0, Wscratch0, 1024);
            code.LDR(Wscratch0, X23, Xscratch0, LSL, 2);
            code.EOR(Wscratch0, Wscratch0, Wkey);
            code.CMP(Wscratch0, 15);
            const auto through = ctx.frond_through;
            const auto join = [&code, Xaddr, Wkey, through, miss, fallback] {
                code.UBFX(Wscratch0, Xaddr.toW(), 4, 11);
                code.ADD(Wscratch0, Wscratch0, 12320 / 4);
                code.LDR(Wscratch0, X23, Xscratch0, LSL, 2);
                code.EOR(Wscratch0, Wscratch0, Wkey);
                code.CMP(Wscratch0, 15);
                code.B(HI, *miss);
                code.UBFX(Wscratch0, Xaddr.toW(), 4, 11);
                code.ADD(Wscratch0, Wscratch0, 20512 / 8);
                code.LDR(Xscratch0, X23, Xscratch0, LSL, 3);
                code.ADD(Xscratch0, Xscratch0, Xticks);
                code.LDR(Xscratch2, X23, 12288);
                code.SUB(Xscratch0, Xscratch0, Xscratch2);
                // The store's clock counts this block's cycles through its instruction, as the interpreter's does.
                if (through) {
                    code.MOV(Xscratch2, through);
                    code.SUB(Xscratch0, Xscratch0, Xscratch2);
                }
                code.LDR(Xscratch2, X23, 12304);
                code.CMP(Xscratch0, Xscratch2);
                code.B(LT, *miss);
                code.LDR(Xscratch2, X23, 12312);
                code.CMP(Xticks, Xscratch2);
                code.B(GT, *fallback);
            };
            const SharedLabel check = GenSharedLabel();
            code.B(HI, *check);
            ctx.deferred_emits.emplace_back([&code, check, hit, join, key_into, mva] {
                code.l(*check);
                join();
                if (mva) key_into(Wscratch2, Wscratch2);
                code.B(*hit);
            });
            code.l(*hit);
        } else {
            // With the lite cost model a load whose entry misses goes to the load thunk (EmitFrondLoadThunk)
            // first, and to the callbacks when that leaves it.
            oaknut::Label* miss = &*fallback;
            const SharedLabel hit = GenSharedLabel();
            const bool lite = ctx.conf.frond_load_thunk && ctx.conf.frond_cost_lite && *ctx.conf.frond_cost_lite && bitsize <= 32;
            if (lite) {
                const SharedLabel thunk_entry = GenSharedLabel();
                miss = &*thunk_entry;
                const u64 guard = u64(ctx.frond_guard) << 32;
                ctx.deferred_emits.emplace_back([&code, &ctx, Xaddr, fallback, hit, thunk_entry, guard, mva, key_into] {
                    const std::ptrdiff_t before = code.offset();
                    code.l(*thunk_entry);
                    if (mva) key_into(Wscratch0, Wscratch1);
                    else code.MOV(Wscratch0, Xaddr.toW());
                    code.MOV(Xscratch1, guard);
                    EmitRelocation(code, ctx, LinkTarget::FrondLoadThunk);
                    code.CBNZ(Wscratch0, *fallback);
                    if (mva) key_into(Wscratch2, Wscratch2);
                    code.B(*hit);
                    ctx.ebi.frond_stub_bytes += static_cast<size_t>(code.offset() - before);
                });
            }
            code.UBFX(Wscratch0, Xaddr.toW(), 5, 10);
            code.LDR(Wscratch0, X23, Xscratch0, LSL, 2);
            code.EOR(Wscratch0, Wscratch0, Wkey);
            code.CMP(Wscratch0, 31);
            code.B(HI, *miss);
            if (lite) code.l(*hit);
        }
    }

}

template<size_t bitsize>
std::pair<oaknut::XReg, oaknut::XReg> FrondArm926DataLineLookup(oaknut::CodeGenerator& code, oaknut::WReg addr,
                                                            const A32::FrondArm926ReadLine* table,
                                                            const SharedLabel& fallback) {
    using Line = A32::FrondArm926ReadLine;
    static_assert(sizeof(Line) == 16 && Line::count == 1024 && offsetof(Line, bytes) == 8);
    if constexpr (bitsize > 8) {
        code.TST(addr, bitsize / 8 - 1);
        code.B(NE, *fallback);
    }

    code.UBFX(Wscratch0, addr, 5, 10);
    code.MOV(Xscratch1, reinterpret_cast<u64>(table));
    code.ADD(Xscratch0, Xscratch1, Xscratch0, LSL, 4);
    code.LDP(Xscratch2, Xscratch0, Xscratch0);
    code.CMP(Wscratch2, addr, LSR, 5);
    code.B(NE, *fallback);
    code.AND(Wscratch1, addr, 31);
    return {Xscratch0, Xscratch1};
}

// A guarded store stays within one cache line. Mark each of its dirty halves.
void FrondArm926Dirty(oaknut::CodeGenerator& code, oaknut::XReg line, oaknut::WReg offset, unsigned bytes) {
    const auto dirty = A32::FrondArm926ReadLine::dirtyOffset;
    if (bytes > 16) {
        code.MOV(Wscratch2, 3);
    } else {
        oaknut::Label upper, done;
        code.TBNZ(offset, 4, upper);
        code.LDRB(Wscratch2, line, dirty);
        code.ORR(Wscratch2, Wscratch2, 1);
        if (bytes > 1) {
            oaknut::Label low_only;
            code.CMP(offset, 16 - bytes);
            code.B(LS, low_only);
            code.ORR(Wscratch2, Wscratch2, 2);
            code.l(low_only);
        }
        code.B(done);
        code.l(upper);
        code.LDRB(Wscratch2, line, dirty);
        code.ORR(Wscratch2, Wscratch2, 2);
        code.l(done);
    }
    code.STRB(Wscratch2, line, dirty);
}

template<size_t bitsize, bool write = false>
std::pair<oaknut::XReg, oaknut::XReg> InlinePageTableEmitVAddrLookup(oaknut::CodeGenerator& code, EmitContext& ctx, oaknut::XReg Xaddr, const SharedLabel& fallback) {
    const size_t valid_page_index_bits = ctx.conf.page_table_address_space_bits - page_bits;
    const size_t unused_top_bits = 64 - ctx.conf.page_table_address_space_bits;

    if constexpr (bitsize <= 32) {
        if (const auto* config = ctx.conf.frond_page_guard_config) {
            const auto* table = write ? config->frond_arm926_write_lines : config->frond_arm926_read_lines;
            if (table) {
                const auto [base, offset] = FrondArm926DataLineLookup<bitsize>(code, Xaddr.toW(), table, fallback);
                if constexpr (write) FrondArm926Dirty(code, base, offset.toW(), 1);
                return {base, offset};
            }
        }
    }
    EmitMemoryAccessChecks<bitsize, write>(code, ctx, Xaddr, fallback);
    if (ctx.conf.frond_split_page_tables) {
        // Frond: with the hint on, a store the hint or the store thunk took, to a page without a store table entry,
        // goes on when the page's store word mask (A32::UserConfig::frond_hint_write_words) has its word clear,
        // to the load table's page; the address (MVA with frond_fcse_mva) is in Waddr. Uses Xscratch2.
        const bool masked = write && bitsize <= 32 && ctx.conf.frond_hint_write_words && !ctx.conf.frond_split_write_table && (FrondHintOn(ctx) || FrondLateOn(ctx));
        const auto missing = [&code, &ctx, &fallback, masked](oaknut::WReg Waddr) {
            if (!masked) {
                code.CBZ(Xscratch0, *fallback);
                return;
            }
            const SharedLabel masked_entry = GenSharedLabel(), resume = GenSharedLabel();
            code.CBZ(Xscratch0, *masked_entry);
            code.l(*resume);
            const u64 words = mcl::bit_cast<u64>(ctx.conf.frond_hint_write_words);
            ctx.deferred_emits.emplace_back([&code, &ctx, fallback, masked_entry, resume, words, Waddr] {
                const std::ptrdiff_t before = code.offset();
                code.l(*masked_entry);
                code.MOV(Xscratch0, words);
                code.LSR(Wscratch2, Waddr, page_bits);
                code.LDR(Xscratch0, Xscratch0, Xscratch2, LSL, 3);
                code.CBZ(Xscratch0, *fallback);
                code.UBFX(Wscratch2, Waddr, 8, 4);
                code.LDR(Xscratch0, Xscratch0, Xscratch2, LSL, 3);
                code.LSR(Wscratch2, Waddr, 2);
                code.LSR(Xscratch0, Xscratch0, Xscratch2);
                code.TBNZ(Xscratch0, 0, *fallback);
                code.LSR(Wscratch2, Waddr, page_bits);
                code.LDR(Xscratch0, Xpagetable, Xscratch2, LSL, 3);
                code.CBZ(Xscratch0, *fallback);
                code.B(*resume);
                ctx.ebi.frond_stub_bytes += static_cast<size_t>(code.offset() - before);
            });
        };
        // The table entry is the host page less the guest page, null for the callbacks.
        oaknut::XReg table = Xpagetable;
        if constexpr (write) {
            table = Xfastmem;
            if (ctx.conf.frond_split_write_table) {
                code.MOV(Xscratch1, ctx.conf.frond_split_write_table);
                table = Xscratch1;
            }
        }
        if (ctx.conf.frond_fcse_pid_offset) {
            // Below 32 MiB the tables are kept by MVA (A32::UserConfig::frond_fcse_mva), and their entries are
            // the host page less the MVA page.
            ASSERT(!ctx.conf.frond_split_write_table);
            if (FrondHintOn(ctx)) {
                // The hint leaves the MVA in Wscratch2. The store word mask needs that register.
                code.MOV(Wscratch1, Wscratch2);
            } else {
                code.LDR(Wscratch1, Xstate, *ctx.conf.frond_fcse_pid_offset);
                code.TST(Xaddr.toW(), 0xfe000000);
                code.CSEL(Wscratch1, Wscratch1, WZR, EQ);
                code.ORR(Wscratch1, Wscratch1, Xaddr.toW());
            }
            code.UBFX(Xscratch0, Xscratch1, page_bits, valid_page_index_bits);
            code.LDR(Xscratch0, table, Xscratch0, LSL, 3);
            missing(Wscratch1);
            return std::make_pair(Xscratch0, Xscratch1);
        }
        code.UBFX(Xscratch0, Xaddr, page_bits, valid_page_index_bits);
        code.LDR(Xscratch0, table, Xscratch0, LSL, 3);
        missing(Xaddr.toW());
        return std::make_pair(Xscratch0, Xaddr);
    }
    ASSERT(!ctx.conf.frond_fcse_pid_offset);

    if (ctx.conf.silently_mirror_page_table || unused_top_bits == 0) {
        code.UBFX(Xscratch0, Xaddr, page_bits, valid_page_index_bits);
    } else {
        code.LSR(Xscratch0, Xaddr, page_bits);
        code.TST(Xscratch0, u64(~u64(0)) << valid_page_index_bits);
        code.B(NE, *fallback);
    }

    code.LDR(Xscratch0, Xpagetable, Xscratch0, LSL, 3);

    if (write && ctx.conf.page_table_write_protect_bit) {
        code.TST(Xscratch0, u64(1));
        code.B(NE, *fallback);
    }

    if (ctx.conf.page_table_pointer_mask_bits != 0) {
        const u64 mask = u64(~u64(0)) << ctx.conf.page_table_pointer_mask_bits;
        code.AND(Xscratch0, Xscratch0, mask);
    }

    code.CBZ(Xscratch0, *fallback);

    if (ctx.conf.absolute_offset_page_table) {
        return std::make_pair(Xscratch0, Xaddr);
    }
    code.AND(Xscratch1, Xaddr, page_mask);
    return std::make_pair(Xscratch0, Xscratch1);
}

template<std::size_t bitsize>
CodePtr EmitMemoryLdr(oaknut::CodeGenerator& code, int value_idx, oaknut::XReg Xbase, oaknut::XReg Xoffset, bool ordered, bool extend32 = false) {
    const auto index_ext = extend32 ? oaknut::IndexExt::UXTW : oaknut::IndexExt::LSL;
    const auto add_ext = extend32 ? oaknut::AddSubExt::UXTW : oaknut::AddSubExt::LSL;
    const auto Roffset = extend32 ? oaknut::RReg{Xoffset.toW()} : oaknut::RReg{Xoffset};

    CodePtr fastmem_location = code.xptr<CodePtr>();

    if (ordered) {
        code.ADD(Xscratch0, Xbase, Roffset, add_ext);

        fastmem_location = code.xptr<CodePtr>();

        switch (bitsize) {
        case 8:
            code.LDARB(oaknut::WReg{value_idx}, Xscratch0);
            break;
        case 16:
            code.LDARH(oaknut::WReg{value_idx}, Xscratch0);
            break;
        case 32:
            code.LDAR(oaknut::WReg{value_idx}, Xscratch0);
            break;
        case 64:
            code.LDAR(oaknut::XReg{value_idx}, Xscratch0);
            break;
        case 128:
            code.LDR(oaknut::QReg{value_idx}, Xscratch0);
            code.DMB(oaknut::BarrierOp::ISH);
            break;
        default:
            ASSERT_FALSE("Invalid bitsize");
        }
    } else {
        fastmem_location = code.xptr<CodePtr>();

        switch (bitsize) {
        case 8:
            code.LDRB(oaknut::WReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 16:
            code.LDRH(oaknut::WReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 32:
            code.LDR(oaknut::WReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 64:
            code.LDR(oaknut::XReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 128:
            code.LDR(oaknut::QReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        default:
            ASSERT_FALSE("Invalid bitsize");
        }
    }

    return fastmem_location;
}

template<std::size_t bitsize>
CodePtr EmitMemoryStr(oaknut::CodeGenerator& code, int value_idx, oaknut::XReg Xbase, oaknut::XReg Xoffset, bool ordered, bool extend32 = false) {
    const auto index_ext = extend32 ? oaknut::IndexExt::UXTW : oaknut::IndexExt::LSL;
    const auto add_ext = extend32 ? oaknut::AddSubExt::UXTW : oaknut::AddSubExt::LSL;
    const auto Roffset = extend32 ? oaknut::RReg{Xoffset.toW()} : oaknut::RReg{Xoffset};

    CodePtr fastmem_location;

    if (ordered) {
        code.ADD(Xscratch0, Xbase, Roffset, add_ext);

        fastmem_location = code.xptr<CodePtr>();

        switch (bitsize) {
        case 8:
            code.STLRB(oaknut::WReg{value_idx}, Xscratch0);
            break;
        case 16:
            code.STLRH(oaknut::WReg{value_idx}, Xscratch0);
            break;
        case 32:
            code.STLR(oaknut::WReg{value_idx}, Xscratch0);
            break;
        case 64:
            code.STLR(oaknut::XReg{value_idx}, Xscratch0);
            break;
        case 128:
            code.DMB(oaknut::BarrierOp::ISH);
            code.STR(oaknut::QReg{value_idx}, Xscratch0);
            code.DMB(oaknut::BarrierOp::ISH);
            break;
        default:
            ASSERT_FALSE("Invalid bitsize");
        }
    } else {
        fastmem_location = code.xptr<CodePtr>();

        switch (bitsize) {
        case 8:
            code.STRB(oaknut::WReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 16:
            code.STRH(oaknut::WReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 32:
            code.STR(oaknut::WReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 64:
            code.STR(oaknut::XReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        case 128:
            code.STR(oaknut::QReg{value_idx}, Xbase, Roffset, index_ext);
            break;
        default:
            ASSERT_FALSE("Invalid bitsize");
        }
    }

    return fastmem_location;
}

template<size_t bitsize>
void InlinePageTableEmitReadMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Xaddr = ctx.reg_alloc.ReadX(args[1]);
    auto Rvalue = [&] {
        if constexpr (bitsize == 128) {
            return ctx.reg_alloc.WriteQ(inst);
        } else {
            return ctx.reg_alloc.WriteReg<std::max<std::size_t>(bitsize, 32)>(inst);
        }
    }();
    const bool ordered = IsOrdered(args[2].GetImmediateAccType());
    ctx.fpsr.Spill();
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Rvalue);

    SharedLabel fallback = GenSharedLabel(), end = GenSharedLabel();

    const u32 through = FrondNoteThrough(ctx, inst);

    const u64 apc = FrondAccessPcOf(ctx, inst);
    const auto [Xbase, Xoffset] = InlinePageTableEmitVAddrLookup<bitsize>(code, ctx, Xaddr, fallback);
    ctx.frond_through = 0;
    EmitMemoryLdr<bitsize>(code, Rvalue->index(), Xbase, Xoffset, ordered);
    EmitFrondLateLog<bitsize, false>(code, ctx, Xoffset, through);

    ctx.deferred_emits.emplace_back([&code, &ctx, inst, Xaddr = *Xaddr, Rvalue = *Rvalue, ordered, fallback, end, through, apc] {
        code.l(*fallback);
        FrondCyclesNow(code, ctx, through, true, apc);
        code.MOV(Xscratch0, Xaddr);
        EmitRelocation(code, ctx, WrappedReadMemoryLinkTarget(ctx, bitsize));
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        if constexpr (bitsize == 128) {
            code.MOV(Rvalue.B16(), Q0.B16());
        } else {
            code.MOV(Rvalue.toX(), Xscratch0);
        }
        FrondCyclesNow(code, ctx, through, false);
        ctx.conf.emit_check_memory_abort(code, ctx, inst, *end);
        code.B(*end);
    });

    code.l(*end);
}

template<size_t bitsize>
void InlinePageTableEmitWriteMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Xaddr = ctx.reg_alloc.ReadX(args[1]);
    auto Rvalue = [&] {
        if constexpr (bitsize == 128) {
            return ctx.reg_alloc.ReadQ(args[2]);
        } else {
            return ctx.reg_alloc.ReadReg<std::max<std::size_t>(bitsize, 32)>(args[2]);
        }
    }();
    const bool ordered = IsOrdered(args[3].GetImmediateAccType());
    ctx.fpsr.Spill();
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Rvalue);

    SharedLabel fallback = GenSharedLabel(), end = GenSharedLabel();

    const u32 through = FrondNoteThrough(ctx, inst);

    const u64 apc = FrondAccessPcOf(ctx, inst);
    const auto [Xbase, Xoffset] = InlinePageTableEmitVAddrLookup<bitsize, true>(code, ctx, Xaddr, fallback);
    ctx.frond_through = 0;
    EmitMemoryStr<bitsize>(code, Rvalue->index(), Xbase, Xoffset, ordered);
    EmitFrondLateLog<bitsize, true>(code, ctx, Xoffset, through);

    ctx.deferred_emits.emplace_back([&code, &ctx, inst, Xaddr = *Xaddr, Rvalue = *Rvalue, ordered, fallback, end, through, apc] {
        code.l(*fallback);
        FrondCyclesNow(code, ctx, through, true, apc);
        if constexpr (bitsize == 128) {
            code.MOV(Xscratch0, Xaddr);
            code.MOV(Q0.B16(), Rvalue.B16());
        } else {
            code.MOV(Xscratch0, Xaddr);
            code.MOV(Xscratch1, Rvalue.toX());
        }
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        EmitRelocation(code, ctx, WrappedWriteMemoryLinkTarget(ctx, bitsize));
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        FrondCyclesNow(code, ctx, through, false);
        ctx.conf.emit_check_memory_abort(code, ctx, inst, *end);
        code.B(*end);
    });

    code.l(*end);
}

std::optional<DoNotFastmemMarker> ShouldFastmem(EmitContext& ctx, IR::Inst* inst) {
    if (!ctx.conf.fastmem_pointer || !ctx.fastmem.SupportsFastmem()) {
        return std::nullopt;
    }

    const auto marker = std::make_tuple(ctx.block.Location(), inst->GetName());
    if (ctx.fastmem.ShouldFastmem(marker)) {
        return marker;
    }
    return std::nullopt;
}

inline bool ShouldExt32(EmitContext& ctx) {
    return ctx.conf.fastmem_address_space_bits == 32 && ctx.conf.silently_mirror_fastmem;
}

template<size_t bitsize, bool write = false>
std::pair<oaknut::XReg, oaknut::XReg> FastmemEmitVAddrLookup(oaknut::CodeGenerator& code, EmitContext& ctx, oaknut::XReg Xaddr, const SharedLabel& fallback) {
    if (ctx.conf.frond_fastmem_enabled_offset) {
        // A failed remap can disable the arena from a callback in this block.
        code.LDRB(Wscratch0, Xstate, *ctx.conf.frond_fastmem_enabled_offset);
        code.CBZ(Wscratch0, *fallback);
        EmitMemoryAccessChecks<bitsize, write>(code, ctx, Xaddr, fallback);
    }
    if (ctx.conf.fastmem_address_space_bits == 64 || ShouldExt32(ctx)) {
        return std::make_pair(Xfastmem, Xaddr);
    }

    if (ctx.conf.silently_mirror_fastmem) {
        code.UBFX(Xscratch0, Xaddr, 0, ctx.conf.fastmem_address_space_bits);
        return std::make_pair(Xfastmem, Xscratch0);
    }

    code.LSR(Xscratch0, Xaddr, ctx.conf.fastmem_address_space_bits);
    code.CBNZ(Xscratch0, *fallback);
    return std::make_pair(Xfastmem, Xaddr);
}

template<size_t bitsize>
void FastmemEmitReadMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst, DoNotFastmemMarker marker) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Xaddr = ctx.reg_alloc.ReadX(args[1]);
    auto Rvalue = [&] {
        if constexpr (bitsize == 128) {
            return ctx.reg_alloc.WriteQ(inst);
        } else {
            return ctx.reg_alloc.WriteReg<std::max<std::size_t>(bitsize, 32)>(inst);
        }
    }();
    const bool ordered = IsOrdered(args[2].GetImmediateAccType());
    ctx.fpsr.Spill();
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Rvalue);

    SharedLabel fallback = GenSharedLabel(), end = GenSharedLabel();

    const u32 through = FrondNoteThrough(ctx, inst);

    const u64 apc = FrondAccessPcOf(ctx, inst);
    const auto [Xbase, Xoffset] = FastmemEmitVAddrLookup<bitsize>(code, ctx, Xaddr, fallback);
    ctx.frond_through = 0;
    const auto fastmem_location = EmitMemoryLdr<bitsize>(code, Rvalue->index(), Xbase, Xoffset, ordered, ShouldExt32(ctx));

    ctx.deferred_emits.emplace_back([&code, &ctx, inst, marker, Xaddr = *Xaddr, Rvalue = *Rvalue, ordered, fallback, end, fastmem_location, through, apc] {
        ctx.ebi.fastmem_patch_info.emplace(
            fastmem_location - ctx.ebi.entry_point,
            FastmemPatchInfo{
                .marker = marker,
                .fc = FakeCall{
                    .call_pc = mcl::bit_cast<u64>(code.xptr<void*>()),
                },
                .recompile = ctx.conf.recompile_on_fastmem_failure,
                .defer = ctx.conf.frond_fastmem_enabled_offset.has_value(),
            });

        code.l(*fallback);
        FrondCyclesNow(code, ctx, through, true, apc);
        code.MOV(Xscratch0, Xaddr);
        EmitRelocation(code, ctx, WrappedReadMemoryLinkTarget(ctx, bitsize));
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        if constexpr (bitsize == 128) {
            code.MOV(Rvalue.B16(), Q0.B16());
        } else {
            code.MOV(Rvalue.toX(), Xscratch0);
        }
        FrondCyclesNow(code, ctx, through, false);
        ctx.conf.emit_check_memory_abort(code, ctx, inst, *end);
        code.B(*end);
    });

    code.l(*end);
}

template<size_t bitsize>
void FastmemEmitWriteMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst, DoNotFastmemMarker marker) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Xaddr = ctx.reg_alloc.ReadX(args[1]);
    auto Rvalue = [&] {
        if constexpr (bitsize == 128) {
            return ctx.reg_alloc.ReadQ(args[2]);
        } else {
            return ctx.reg_alloc.ReadReg<std::max<std::size_t>(bitsize, 32)>(args[2]);
        }
    }();
    const bool ordered = IsOrdered(args[3].GetImmediateAccType());
    ctx.fpsr.Spill();
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Rvalue);

    SharedLabel fallback = GenSharedLabel(), end = GenSharedLabel();

    const u32 through = FrondNoteThrough(ctx, inst);

    const u64 apc = FrondAccessPcOf(ctx, inst);
    const auto [Xbase, Xoffset] = FastmemEmitVAddrLookup<bitsize, true>(code, ctx, Xaddr, fallback);
    ctx.frond_through = 0;
    const auto fastmem_location = EmitMemoryStr<bitsize>(code, Rvalue->index(), Xbase, Xoffset, ordered, ShouldExt32(ctx));

    ctx.deferred_emits.emplace_back([&code, &ctx, inst, marker, Xaddr = *Xaddr, Rvalue = *Rvalue, ordered, fallback, end, fastmem_location, through, apc] {
        ctx.ebi.fastmem_patch_info.emplace(
            fastmem_location - ctx.ebi.entry_point,
            FastmemPatchInfo{
                .marker = marker,
                .fc = FakeCall{
                    .call_pc = mcl::bit_cast<u64>(code.xptr<void*>()),
                },
                .recompile = ctx.conf.recompile_on_fastmem_failure,
                .defer = ctx.conf.frond_fastmem_enabled_offset.has_value(),
            });

        code.l(*fallback);
        FrondCyclesNow(code, ctx, through, true, apc);
        if constexpr (bitsize == 128) {
            code.MOV(Xscratch0, Xaddr);
            code.MOV(Q0.B16(), Rvalue.B16());
        } else {
            code.MOV(Xscratch0, Xaddr);
            code.MOV(Xscratch1, Rvalue.toX());
        }
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        EmitRelocation(code, ctx, WrappedWriteMemoryLinkTarget(ctx, bitsize));
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        FrondCyclesNow(code, ctx, through, false);
        ctx.conf.emit_check_memory_abort(code, ctx, inst, *end);
        code.B(*end);
    });

    code.l(*end);
}

}  // namespace

template<size_t bitsize>
void EmitReadMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    if (const auto marker = ShouldFastmem(ctx, inst)) {
        FastmemEmitReadMemory<bitsize>(code, ctx, inst, *marker);
    } else if (ctx.conf.page_table_pointer != 0) {
        InlinePageTableEmitReadMemory<bitsize>(code, ctx, inst);
    } else {
        CallbackOnlyEmitReadMemory<bitsize>(code, ctx, inst);
    }
}

template<size_t bitsize>
void EmitExclusiveReadMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    CallbackOnlyEmitExclusiveReadMemory<bitsize>(code, ctx, inst);
}

template<size_t bitsize>
void EmitWriteMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    if (const auto marker = ShouldFastmem(ctx, inst)) {
        FastmemEmitWriteMemory<bitsize>(code, ctx, inst, *marker);
    } else if (ctx.conf.page_table_pointer != 0) {
        InlinePageTableEmitWriteMemory<bitsize>(code, ctx, inst);
    } else {
        CallbackOnlyEmitWriteMemory<bitsize>(code, ctx, inst);
    }
}

template<size_t bitsize>
void EmitExclusiveWriteMemory(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    CallbackOnlyEmitExclusiveWriteMemory<bitsize>(code, ctx, inst);
}

// Frond: LDM and STM runs (A32::UserConfig::frond_memory_runs), split page tables only. The run's bias is the
// host address of its first word less that word's address. A zero bias takes the per-word path.
void EmitFrondMemoryRun(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const u32 bytes = args[1].GetImmediateU32();
    const bool write = args[2].GetImmediateU1();
    const bool hint = FrondHintOn(ctx);
    const bool on = ctx.conf.frond_memory_runs && ctx.conf.frond_split_page_tables && !ctx.conf.frond_split_write_table &&
                    !ctx.conf.fastmem_pointer && ctx.conf.page_table_pointer != 0 && !hint && bytes >= 8 && bytes <= 64;
    auto Xbias = ctx.reg_alloc.WriteX(inst);
    const auto* config = ctx.conf.frond_page_guard_config;
    if (config && config->frond_arm926_write_lines) {
        const auto* lines = write ? config->frond_arm926_write_lines : config->frond_arm926_read_lines;
        if (!bytes || bytes > 32) {
            RegAlloc::Realize(Xbias);
            code.MOV(Xbias, XZR);
            return;
        }
        auto Xaddr = ctx.reg_alloc.ReadX(args[0]);
        ctx.reg_alloc.SpillFlags();
        RegAlloc::Realize(Xaddr, Xbias);
        const auto miss = GenSharedLabel();
        oaknut::Label done;
        const auto [base, offset] = FrondArm926DataLineLookup<32>(code, Xaddr->toW(), lines, miss);
        code.CMP(offset.toW(), 32 - bytes);
        code.B(HI, *miss);
        if (write) FrondArm926Dirty(code, base, offset.toW(), bytes);
        code.ADD(base, base, offset);
        code.SUB(Xbias, base, Xaddr->toW(), oaknut::AddSubExt::UXTW);
        code.B(done);
        code.l(*miss);
        code.MOV(Xbias, XZR);
        code.l(done);
        return;
    }
    if (!on) {
        RegAlloc::Realize(Xbias);
        code.MOV(Xbias, XZR);
        return;
    }
    auto Xaddr = ctx.reg_alloc.ReadX(args[0]);
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Xbias);

    oaknut::Label none, end;
    code.TST(Xaddr->toW(), 3);
    code.B(NE, none);
    code.AND(Wscratch0, Xaddr->toW(), static_cast<u32>(page_mask));
    code.CMP(Wscratch0, static_cast<u32>(page_size - bytes));
    code.B(HI, none);
    const oaknut::XReg table = write ? Xfastmem : Xpagetable;
    const size_t index_bits = ctx.conf.page_table_address_space_bits - page_bits;
    if (ctx.conf.frond_fcse_pid_offset) {
        // The entries are the host page less the MVA page, so the bias adds the PID below 32 MiB.
        code.LDR(Wscratch1, Xstate, *ctx.conf.frond_fcse_pid_offset);
        code.TST(Xaddr->toW(), 0xfe000000);
        code.CSEL(Wscratch1, Wscratch1, WZR, EQ);
        code.ORR(Wscratch0, Wscratch1, Xaddr->toW());
        code.UBFX(Xscratch0, Xscratch0, page_bits, index_bits);
        code.LDR(Xscratch0, table, Xscratch0, LSL, 3);
        code.CBZ(Xscratch0, none);
        code.ADD(Xbias, Xscratch0, Xscratch1);
    } else {
        code.UBFX(Xscratch0, Xaddr->toX(), page_bits, index_bits);
        code.LDR(Xbias, table, Xscratch0, LSL, 3);
    }
    // One record for all the words on this page. The top byte gives the length in bytes.
    if (FrondLateOn(ctx)) {
        if (ctx.conf.frond_fcse_pid_offset) {
            code.ORR(Wscratch1, Wscratch1, Xaddr->toW());
        } else {
            code.CBZ(Xbias, none);
            code.MOV(Wscratch1, Xaddr->toW());
        }
        const u32 through = static_cast<u32>(ctx.block.FrondCyclesThrough(inst->frond_pc));
        const u32 flags = (bytes << 24) | (1u << 21) | (write ? 1u << 22 : 0);
        const size_t slot = *ctx.conf.frond_late_log_offset;
        code.LDR(Xscratch2, Xstate, slot);
        code.MOV(Wscratch0, flags - through);
        code.ADD(Wscratch0, Wscratch0, Xticks.toW());
        code.ORR(Xscratch0, Xscratch1, Xscratch0, LSL, 32);
        code.STR(Xscratch0, Xscratch2, POST_INDEXED, 8);
        code.STR(Xscratch2, Xstate, slot);
    }
    code.B(end);
    code.l(none);
    code.MOV(Xbias, XZR);
    code.l(end);
}

// With late charges, retry each word of a refused run through its usual page and permission checks.
// A transfer across pages or into a partly writable page can still use direct memory.
void EmitFrondReadRun32(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Xaddr = ctx.reg_alloc.ReadX(args[1]);
    auto Xbias = ctx.reg_alloc.ReadX(args[2]);
    auto Wvalue = ctx.reg_alloc.WriteW(inst);
    const bool ordered = IsOrdered(args[3].GetImmediateAccType());
    ctx.fpsr.Spill();
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Xbias, Wvalue);

    SharedLabel fallback = GenSharedLabel(), end = GenSharedLabel();
    const u32 through = FrondNoteThrough(ctx, inst);
    const u64 apc = FrondAccessPcOf(ctx, inst);
    ctx.frond_through = 0;
    if (FrondLateOn(ctx)) {
        oaknut::Label direct;
        code.CBNZ(Xbias, direct);
        const auto [base, offset] = InlinePageTableEmitVAddrLookup<32, false>(code, ctx, *Xaddr, fallback);
        EmitMemoryLdr<32>(code, Wvalue->index(), base, offset, ordered);
        EmitFrondLateLog<32, false>(code, ctx, offset, through);
        code.B(*end);
        code.l(direct);
    } else {
        code.CBZ(Xbias, *fallback);
    }

    if (ordered) {
        code.ADD(Xscratch0, Xbias, Xaddr->toW(), oaknut::AddSubExt::UXTW);
        code.LDAR(Wvalue, Xscratch0);
    } else {
        code.LDR(Wvalue, Xbias, Xaddr->toW(), oaknut::IndexExt::UXTW);
    }

    ctx.deferred_emits.emplace_back([&code, &ctx, inst, Xaddr = *Xaddr, Wvalue = *Wvalue, ordered, fallback, end, through, apc] {
        code.l(*fallback);
        FrondCyclesNow(code, ctx, through, true, apc);
        code.MOV(Xscratch0, Xaddr);
        EmitRelocation(code, ctx, WrappedReadMemoryLinkTarget(ctx, 32));
        if (ordered) {
            code.DMB(oaknut::BarrierOp::ISH);
        }
        code.MOV(Wvalue.toX(), Xscratch0);
        FrondCyclesNow(code, ctx, through, false);
        ctx.conf.emit_check_memory_abort(code, ctx, inst, *end);
        code.B(*end);
    });

    code.l(*end);
}

void EmitFrondWriteRun32(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto Xaddr = ctx.reg_alloc.ReadX(args[1]);
    auto Wvalue = ctx.reg_alloc.ReadW(args[2]);
    auto Xbias = ctx.reg_alloc.ReadX(args[3]);
    ctx.fpsr.Spill();
    ctx.reg_alloc.SpillFlags();
    RegAlloc::Realize(Xaddr, Wvalue, Xbias);

    SharedLabel fallback = GenSharedLabel(), end = GenSharedLabel();
    const u32 through = FrondNoteThrough(ctx, inst);
    const u64 apc = FrondAccessPcOf(ctx, inst);
    ctx.frond_through = 0;
    if (FrondLateOn(ctx)) {
        oaknut::Label direct;
        code.CBNZ(Xbias, direct);
        const auto [base, offset] = InlinePageTableEmitVAddrLookup<32, true>(code, ctx, *Xaddr, fallback);
        EmitMemoryStr<32>(code, Wvalue->index(), base, offset, false);
        EmitFrondLateLog<32, true>(code, ctx, offset, through);
        code.B(*end);
        code.l(direct);
    } else {
        code.CBZ(Xbias, *fallback);
    }

    code.STR(Wvalue, Xbias, Xaddr->toW(), oaknut::IndexExt::UXTW);

    ctx.deferred_emits.emplace_back([&code, &ctx, inst, Xaddr = *Xaddr, Wvalue = *Wvalue, fallback, end, through, apc] {
        code.l(*fallback);
        FrondCyclesNow(code, ctx, through, true, apc);
        code.MOV(Xscratch0, Xaddr);
        code.MOV(Xscratch1, Wvalue.toX());
        EmitRelocation(code, ctx, WrappedWriteMemoryLinkTarget(ctx, 32));
        FrondCyclesNow(code, ctx, through, false);
        ctx.conf.emit_check_memory_abort(code, ctx, inst, *end);
        code.B(*end);
    });

    code.l(*end);
}

template void EmitReadMemory<8>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitReadMemory<16>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitReadMemory<32>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitReadMemory<64>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitReadMemory<128>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveReadMemory<8>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveReadMemory<16>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveReadMemory<32>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveReadMemory<64>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveReadMemory<128>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitWriteMemory<8>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitWriteMemory<16>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitWriteMemory<32>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitWriteMemory<64>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitWriteMemory<128>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveWriteMemory<8>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveWriteMemory<16>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveWriteMemory<32>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveWriteMemory<64>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
template void EmitExclusiveWriteMemory<128>(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);

}  // namespace Dynarmic::Backend::Arm64
