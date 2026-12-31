/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/x64/a32_emit_x64.h"
#include "dynarmic/interface/A32/frond_arm1136_icache.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <utility>

#include <fmt/format.h>
#include <fmt/ostream.h>
#include <mcl/assert.hpp>
#include <mcl/bit/bit_field.hpp>
#include <mcl/scope_exit.hpp>
#include <mcl/stdint.hpp>

#include "dynarmic/backend/x64/a32_jitstate.h"
#include "dynarmic/backend/x64/abi.h"
#include "dynarmic/backend/x64/block_of_code.h"
#include "dynarmic/backend/x64/devirtualize.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/backend/x64/nzcv_util.h"
#include "dynarmic/backend/x64/perf_map.h"
#include "dynarmic/backend/x64/stack_layout.h"
#include "dynarmic/common/variant_util.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/a32_types.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/ir/opt/passes.h"
#include "dynarmic/ir/basic_block.h"
#include "dynarmic/ir/microinstruction.h"
#include "dynarmic/ir/opcodes.h"

#if defined(__linux__) && !defined(__ANDROID__)
#include "dynarmic/backend/frond_learn.h"
#include "dynarmic/frontend/A32/a32_ir_emitter.h"
#include "dynarmic/interface/A32/frond_call_log.h"
#endif

// TODO: Have ARM flags in host flags and not have them use up GPR registers unless necessary.
// TODO: Actually implement that proper instruction selector you've always wanted to sweetheart.

namespace Dynarmic::Backend::X64 {

using namespace Xbyak::util;

static Xbyak::Address MJitStateReg(A32::Reg reg) {
    return dword[r15 + offsetof(A32JitState, Reg) + sizeof(u32) * static_cast<size_t>(reg)];
}

static Xbyak::Address MJitStateExtReg(A32::ExtReg reg) {
    if (A32::IsSingleExtReg(reg)) {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::S0);
        return dword[r15 + offsetof(A32JitState, ExtReg) + sizeof(u32) * index];
    }
    if (A32::IsDoubleExtReg(reg)) {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::D0);
        return qword[r15 + offsetof(A32JitState, ExtReg) + sizeof(u64) * index];
    }
    if (A32::IsQuadExtReg(reg)) {
        const size_t index = static_cast<size_t>(reg) - static_cast<size_t>(A32::ExtReg::Q0);
        return xword[r15 + offsetof(A32JitState, ExtReg) + 2 * sizeof(u64) * index];
    }
    ASSERT_FALSE("Should never happen.");
}

A32EmitContext::A32EmitContext(const A32::UserConfig& conf, RegAlloc& reg_alloc, IR::Block& block)
        : EmitContext(reg_alloc, block), conf(conf) {}

A32::LocationDescriptor A32EmitContext::Location() const {
    return A32::LocationDescriptor{block.Location()};
}

A32::LocationDescriptor A32EmitContext::EndLocation() const {
    return A32::LocationDescriptor{block.EndLocation()};
}

bool A32EmitContext::IsSingleStep() const {
    return Location().SingleStepping();
}

FP::FPCR A32EmitContext::FPCR(bool fpcr_controlled) const {
    const FP::FPCR fpcr = FP::FPCR{Location().FPSCR().Value()};
    return fpcr_controlled ? fpcr : fpcr.ASIMDStandardValue();
}

A32EmitX64::A32EmitX64(BlockOfCode& code, A32::UserConfig conf, A32::Jit* jit_interface)
        : EmitX64(code), conf(std::move(conf)), jit_interface(jit_interface) {
    block_descriptors = decltype(block_descriptors)(0, IR::BlockKeyHash{this->conf.frond_mixed_block_keys});
    const char* purge = std::getenv("FROND_PURGE_PATCHES");
    if (purge && std::strcmp(purge, "1") == 0) {
        EnablePatchRetirement();
    }
    GenFastmemFallbacks();
    {
        const u8* const before = code.getCurr<const u8*>();
        GenFrondStoreThunk();
        GenFrondLoadThunk();
        if (this->conf.frond_instruction_line_guard && this->conf.arch_version == A32::ArchVersion::v6K) {
            // The call pushed a return address above the dispatcher's stack frame.
            line_miss = code.getCurr<CodePtr>();
            const auto host = dword[rsp + 8 + ABI_SHADOW_SPACE + offsetof(StackLayout, save_host_MXCSR)];
            const auto guest = dword[r15 + offsetof(A32JitState, guest_MXCSR)];
            code.mov(MJitStateReg(A32::Reg::PC), code.ABI_PARAM2.cvt32());
            code.stmxcsr(guest);
            code.ldmxcsr(host);
            code.sub(rsp, ABI_SHADOW_SPACE + 8);
            Devirtualize<&A32::UserCallbacks::FrondInstructionLineMiss>(this->conf.callbacks).EmitCall(code);
            code.add(rsp, ABI_SHADOW_SPACE + 8);
            code.stmxcsr(host);
            code.ldmxcsr(guest);
            code.ret();
            if (this->conf.frond_deadline_halt && !this->conf.frond_compiled_tails) {
                short_tail = code.getCurr<CodePtr>();
                Xbyak::Label out;
                code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
                code.jle(out);
                code.lock();
                code.or_(dword[r15 + offsetof(A32JitState, halt_reason)], this->conf.frond_deadline_halt);
                code.L(out);
                code.ForceReturnFromRunCode();
            }
        }
        size_t bytes = static_cast<size_t>(code.getCurr<const u8*>() - before);
        if (bytes) {
            for (; bytes % 16; bytes++)
                code.int3();
            code.FrondPreludeExtra(bytes);
        }
    }
    GenTerminalHandlers();
    code.PreludeComplete();
    ClearFastDispatchTable();

    exception_handler.SetFastmemCallback([this](u64 rip_) {
        return FastmemCallback(rip_);
    });
}

A32EmitX64::~A32EmitX64() = default;

A32EmitX64::BlockDescriptor A32EmitX64::Emit(IR::Block& block, Arithmetic arithmetic) {
    return Install(EmitUnregistered(block, arithmetic));
}

A32EmitX64::BlockDescriptor A32EmitX64::Install(const EmittedBlock& emitted) {
    code.EnableWriting();
    SCOPE_EXIT {
        code.DisableWriting();
    };

    const auto range = boost::icl::discrete_interval<u32>::closed(emitted.first_pc, emitted.last_pc);
    block_ranges.AddRange(range, emitted.descriptor);

    DropFrondResume(emitted.descriptor);
    const BlockDescriptor block = RegisterBlock(emitted.descriptor, emitted.entrypoint, emitted.size);
    AddFrondResumes(emitted.descriptor, emitted.frond_resumes);
    return block;
}

A32EmitX64::EmittedBlock A32EmitX64::EmitUnregistered(IR::Block& block, Arithmetic arithmetic) {
    Optimization::NamingPass(block);
    if (conf.very_verbose_debugging_output) {
        std::puts(IR::DumpBlock(block).c_str());
    }

    code.EnableWriting();
    SCOPE_EXIT {
        code.DisableWriting();
    };

    const std::vector<HostLoc> gpr_order = [this] {
        std::vector<HostLoc> gprs{any_gpr};
        if (conf.page_table) {
            gprs.erase(std::find(gprs.begin(), gprs.end(), HostLoc::R14));
        }
        if (conf.fastmem_pointer || line_miss) {
            gprs.erase(std::find(gprs.begin(), gprs.end(), HostLoc::R13));
        }
        return gprs;
    }();

    RegAlloc reg_alloc{code, gpr_order, any_xmm, block.empty() ? 0u : block.back().GetName()};
    A32EmitContext ctx{conf, reg_alloc, block};
    ctx.frond_store_thunk = frond_store_thunk;
    ctx.frond_load_thunk = frond_load_thunk;

    // Place the miss path just before the entry so both branches fit in two bytes.
    const u32 pc = A32::LocationDescriptor{block.Location()}.PC();
    Xbyak::Label miss, resume;
    if (line_miss && !conf.fastmem_pointer) {
        code.L(miss);
        code.mov(code.ABI_PARAM2.cvt32(), pc);
        code.call(line_miss);
        code.test(al, al);
        code.jnz(resume, code.T_SHORT);
        code.jmp(code.GetReturnFromRunCodeAddress());
    }
    code.align();
    const u8* const entrypoint = code.getCurr();
    if (line_miss && !conf.fastmem_pointer) {
        const auto index = A32::FrondArm1136InstructionCache::Index(pc);
        code.cmp(dword[r13 + index * sizeof(u32)], conf.FrondInstructionLineTag(pc));
        code.jne(miss, code.T_SHORT);
        code.L(resume);
    } else {
        EmitInstructionLineGuard(pc);
    }

    // Frond: the page guard (A32::UserConfig::frond_page_guard), before anything runs.
    if (const auto* guard = conf.FrondPageGuard(A32::LocationDescriptor{block.Location()}.FPSCR().Value())) {
        const u32 first = A32::LocationDescriptor{block.Location()}.PC();
        const u32 last = A32::LocationDescriptor{block.EndLocation()}.PC() - 1;
        for (u32 page = first >> 12; page <= last >> 12 && page < (conf.frond_page_guard_end >> 12); page++) {
            const auto guarded = GenSharedLabel();
            code.mov(rax, mcl::bit_cast<u64>(guard + page));
            code.cmp(byte[rax], 0);
            code.jne(*guarded, code.T_NEAR);
            ctx.deferred_emits.emplace_back([this, guarded, first, page] {
                code.L(*guarded);
                code.mov(MJitStateReg(A32::Reg::PC), first);
                code.mov(code.ABI_PARAM2.cvt32(), page << 12);
                code.SwitchMxcsrOnExit();
                Devirtualize<&A32::UserCallbacks::FrondPageGuardExit>(conf.callbacks).EmitCall(code);
                code.ReturnFromRunCode(true);
            });
        }
    }

    // Frond: a checked block is only entered from a normal block's tail exit through the dispatcher, which looked it up
    // with the checked bit in the upper location descriptor; the bit comes off at once.
    const bool frond_checked = A32::LocationDescriptor{block.Location()}.FrondChecked();
    if (frond_checked) {
        ctx.frond_checked = true;
        code.and_(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], ~u32(8));
    }

    // Frond: a block whose instructions before its last don't fit in the cycles left, condition passed or failed, goes
    // to its checked version (UserConfig::frond_compiled_tails) or to the interpreter (UserConfig::frond_deadline_halt).
    // Every block has the check, so links to it needn't check the cycles left: one with no cycles left returns at its start.
    if (conf.FrondDeadlineChecks() && !frond_checked) {
        const A32::LocationDescriptor start{block.Location()};
        const u32 end_pc = A32::LocationDescriptor{block.EndLocation()}.PC();
        ctx.frond_guard = static_cast<u32>(block.FrondLastStart(end_pc));
        const u64 last = block.FrondEntryNeed(end_pc);
        const auto tail = GenSharedLabel();
        const auto remaining = qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)];
        if (last <= 0x7fffffff) {
            code.cmp(remaining, static_cast<u32>(last));
        } else {
            code.mov(rax, last);
            code.cmp(remaining, rax);
        }
        code.jle(*tail, code.T_NEAR);
        ctx.deferred_emits.emplace_back([this, tail, start, last] {
            code.L(*tail);
            code.mov(MJitStateReg(A32::Reg::PC), start.PC());
            if (last && short_tail) {
                code.jmp(short_tail);
                return;
            }
            if (last) {
                // Cycles are left (the dispatcher only enters with some): the checked version or the interpreter runs them.
                code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
                const auto out = GenSharedLabel();
                code.jle(*out);
                if (conf.frond_compiled_tails) {
                    code.or_(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], u32(8));
                    code.ReturnFromRunCode();
                } else {
                    code.lock();
                    code.or_(dword[r15 + offsetof(A32JitState, halt_reason)], conf.frond_deadline_halt);
                }
                code.L(*out);
            }
            code.ForceReturnFromRunCode();
        });
    }

#if defined(__linux__) && !defined(__ANDROID__)
    if (arithmetic.learn_call) EmitLearnedCall(ctx);
#endif
    if (arithmetic.kind != Arithmetic::None) EmitArithmetic(ctx, arithmetic);
    EmitCondPrelude(ctx);

    for (auto iter = block.begin(); iter != block.end(); ++iter) {
        IR::Inst* inst = &*iter;

        // Call the relevant Emit* member function.
        switch (inst->GetOpcode()) {
#define OPCODE(name, type, ...)            \
    case IR::Opcode::name:                 \
        A32EmitX64::Emit##name(ctx, inst); \
        break;
#define A32OPC(name, type, ...)               \
    case IR::Opcode::A32##name:               \
        A32EmitX64::EmitA32##name(ctx, inst); \
        break;
#define A64OPC(...)
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC

        default:
            ASSERT_FALSE("Invalid opcode: {}", inst->GetOpcode());
            break;
        }

        reg_alloc.EndOfAllocScope();

        if (conf.very_verbose_debugging_output) {
            EmitVerboseDebuggingOutput(reg_alloc);
        }
    }

    reg_alloc.AssertNoMoreUses();

    if (conf.enable_cycle_counting) {
        EmitAddCycles(block.CycleCount());
    }
    EmitX64::EmitTerminal(block.GetTerminal(), ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    code.int3();

    for (auto& deferred_emit : ctx.deferred_emits) {
        deferred_emit();
    }
    if (ctx.frond_stub_bytes) {
        while (ctx.frond_stub_bytes % 16) {
            code.int3();
            ctx.frond_stub_bytes++;
        }
        code.FrondExtra(ctx.frond_stub_bytes);
    }
    code.int3();

    const size_t size = static_cast<size_t>(code.getCurr() - entrypoint);

    const A32::LocationDescriptor descriptor{block.Location()};
    const A32::LocationDescriptor end_location{block.EndLocation()};

    // A store to any word used by the shortcut must invalidate its entry too.
    const u32 last = arithmetic.kind == Arithmetic::None ? end_location.PC() - 1 : descriptor.PC() + arithmetic.Bytes() - 1;
    return EmittedBlock{descriptor, entrypoint, size, descriptor.PC(), last, std::move(ctx.frond_resumes)};
}

void A32EmitX64::ClearCache() {
    EmitX64::ClearCache();
    block_ranges.ClearCache();
    arithmetic_warmups.clear();
    arithmetic_calls.clear();
#if defined(__linux__) && !defined(__ANDROID__)
    learned_sites.clear();
    learned_count = 0;
#endif
    ClearFastDispatchTable();
    fastmem_patch_info.clear();
}

void A32EmitX64::InvalidateCacheRanges(const boost::icl::interval_set<u32>& ranges) {
#if defined(__linux__) && !defined(__ANDROID__)
    if (learned_count) InvalidateLearnedCalls(ranges);
#endif
    InvalidateBasicBlocks(block_ranges.InvalidateRanges(ranges));
}

void A32EmitX64::EmitInstructionLineGuard(u32 pc) {
    if (!conf.frond_instruction_line_guard) return;
    Xbyak::Label open;
    const auto* guard = line_miss
        ? conf.frond_instruction_line_guard + A32::FrondArm1136InstructionCache::Index(pc)
        : conf.FrondInstructionLineGuard(pc);
    code.mov(rax, mcl::bit_cast<u64>(guard));
    code.cmp(dword[rax], conf.FrondInstructionLineTag(pc));
    if (line_miss) {
        code.je(open);
        code.mov(code.ABI_PARAM2.cvt32(), pc);
        code.call(line_miss);
        code.test(al, al);
        code.jz(code.GetReturnFromRunCodeAddress());
        code.L(open);
        return;
    }
    code.je(open, code.T_NEAR);
    code.mov(MJitStateReg(A32::Reg::PC), pc);
    code.mov(code.ABI_PARAM2.cvt32(), pc);
    code.SwitchMxcsrOnExit();
    Devirtualize<&A32::UserCallbacks::FrondInstructionLineMiss>(conf.callbacks).EmitCall(code);
    Xbyak::Label retry;
    code.test(al, al);
    code.jnz(retry, code.T_NEAR);
    code.ReturnFromRunCode(true);
    code.L(retry);
    code.SwitchMxcsrOnEntry();
    code.L(open);
}

// Register-only paths. Nothing has been written if the inputs, halt flag or budget require the ordinary block.
// A direct RAM entry allows both reads and writes. A watched, subpaged or
// protected store needs the ordinary path, including the first dirty write.
struct ArithmeticMemory {
    A32JitState& state;
    u64 ticks;
    const decltype(A32::UserConfig::page_table) pages;

    u32 Key(u32 va) const {
        return va < 0x02000000 ? va | state.frond_fcse_pid : va;
    }

    u8* Writable(u32 va, u32 bytes) const {
        if ((va & 3) || (va & 4095) > 4096 - bytes) return nullptr;
        auto* page = (*pages)[Key(va) >> 12];
        if (!page || (reinterpret_cast<uintptr_t>(page) & 1)) return nullptr;
        return page + (va & 4095);
    }

    void Log(u32 va, u32 through, bool store, u32 run = 0) const {
        // Same single, aligned publication as EmitFrondMemoryRun. The worker
        // can already be waiting for the high word to become nonzero.
        const u32 flags = (run << 24) | (1u << 21) | (store ? 1u << 22 : 0);
        const u64 record = Key(va) | (u64(flags + static_cast<u32>(ticks) - through) << 32);
        std::atomic_ref<u64>(*reinterpret_cast<u64*>(state.frond_late_log)).store(record, std::memory_order_release);
        state.frond_late_log += sizeof(record);
    }
};

#if defined(__linux__) && !defined(__ANDROID__)
struct A32EmitX64::LearnedSite : FrondCall::Site {
    using FrondCall::Site::Site;

    static u64 Run(A32JitState* state, u64 ticks, LearnedSite* site) {
        FrondCall::Memory mem{state->Reg, NZCV::FromX64(state->cpsr_nzcv), state->frond_fcse_pid,
                              state->frond_late_log, &state->halt_reason, ticks, site->conf};
        const u64 cost = site->Visit(mem);
        if (cost) state->cpsr_nzcv = NZCV::ToX64(mem.flags);
        return cost;
    }
};

void A32EmitX64::InvalidateLearnedCalls(const boost::icl::interval_set<u32>& ranges) {
    FrondCall::Invalidate(learned_sites, ranges);
}

void A32EmitX64::EmitLearnedCall(A32EmitContext& ctx) {
    const u32 pc = ctx.Location().PC();
    if (learned_sites.size() >= 4096 || !LearnedSite::Supported(conf) || ctx.frond_checked || ctx.IsSingleStep() ||
        ctx.Location().TFlag() || ctx.Location().EFlag() || pc < 0x02000000 || pc >= 0x80000000) return;
    auto& site = learned_sites.emplace_back(std::make_unique<LearnedSite>(
        conf, learned_count, [this](u32 addr) { return jit_interface->HasCodeIn(addr, 1); }, pc, ctx.Location().FPSCR().Value()));
    const auto start = code.getCurr<const u8*>();
    const auto ticks = qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)];
    Xbyak::Label fallback;
    code.mov(code.ABI_PARAM3, reinterpret_cast<u64>(site.get()));
    code.mov(code.ABI_PARAM1, r15);
    code.mov(code.ABI_PARAM2, ticks);
    code.CallFunction(&LearnedSite::Run);
    code.test(rax, rax);
    code.jz(fallback, code.T_NEAR);
    code.sub(ticks, rax);
    EmitX64::EmitTerminal(IR::Term::FastDispatchHint{}, ctx.Location(), false);
    code.L(fallback);
    ctx.frond_stub_bytes += size_t(code.getCurr<const u8*>() - start);
}
#endif

// A zero return leaves all guest state untouched. The ordinary entry handles
// errors, short budgets, faults, stack aliases and changes of instruction set.
static u64 FixedPointCall(A32JitState* state, u64 ticks, decltype(A32::UserConfig::page_table) pages,
                          A32EmitX64::CallSite* site) {
    const auto kind = site->kind;
    using Op = A32EmitX64::Arithmetic;
    auto& r = state->Reg;
    if (ticks <= 23 || ticks >= (1u << 21) || !state->frond_late_log || !r[2] || (r[14] & 3)) return 0;
    const ArithmeticMemory mem{*state, ticks, pages};
    auto* dst = mem.Writable(r[2], 4);
    if (!dst) return 0;
    u32 cost = 23;
    if (kind == Op::MultiplyCall) {
        const u32 shift = r[3];
        if (shift < 2 || shift > 31) return 0;
        const s64 product = s64(static_cast<s32>(r[0])) * static_cast<s32>(r[1]);
        const u32 hi = static_cast<u32>(product >> 32);
        const s64 sign = product >> (31 + shift);
        if ((sign != 0 && sign != -1) || site->Cold(sign != 0)) return 0;
        const u32 result = static_cast<u32>(product >> shift);
        const bool carry = sign || ((hi >> (shift - 2)) & 1);
        std::memcpy(dst, &result, 4);
        mem.Log(r[2], 17, true);
        state->cpsr_nzcv = carry ? 0x4100 : 0x4000;
        r[12] = result;
        r[1] = hi;
        r[3] = 32 - shift;
    } else {
        const bool divide = kind == Op::DivideCall;
        const u32 bytes = divide ? 36 : 28;
        const u32 sp = r[13] - bytes;
        auto* stack = mem.Writable(sp, bytes);
        if (!stack || reinterpret_cast<uintptr_t>(dst) - reinterpret_cast<uintptr_t>(stack) < bytes) return 0;
        const unsigned signs = (r[0] >> 31) | ((r[1] >> 30) & 2);
        const bool negative = (r[0] ^ r[1]) >> 31;
        const u32 x = r[0] >> 31 ? -r[0] : r[0];
        const u32 y = r[1] >> 31 ? -r[1] : r[1];
        if (!y || y >> 31) return 0;
        const u32 width = std::bit_width(y);
        u32 result;
        if (divide) {
            const u32 shift = r[3];
            if (!shift || shift > 31) return 0;
            const u64 dividend = u64(x) << shift;
            const u32 hi = static_cast<u32>(dividend >> 32);
            const u32 lo = static_cast<u32>(dividend);
            const u32 bits = std::bit_width(hi);
            // At most one high-word reduction. The remaining dividend must fit in 32 bits.
            if (hi * 2 >= y || bits + width > 32) return 0;
            const auto tail = [](int shifts) { return shifts < 0 ? 6 : 14 + 11 * shifts; };
            unsigned path;
            if (!bits) {
                path = !lo ? 0 : u32(std::bit_width(lo)) < width ? 1 : 2;
                cost = 86 + tail(int(std::bit_width(lo)) - int(width));
            } else {
                const u32 rem = static_cast<u32>((dividend >> bits) % y);
                const u32 last = (rem << bits) | (lo & ((1u << bits) - 1));
                path = !rem ? 3 : last < y ? 4 : 5;
                cost = 124 + 11 * (32 - width) + (last < y ? 3 : tail(int(std::bit_width(rem) + bits) - int(width)));
            }
            if (ticks <= cost || site->Cold(path + signs * 8)) return 0;
            result = static_cast<u32>(dividend / y);
            if (negative) result = -result;
            std::memcpy(stack, &r[4], 32);
            std::memcpy(stack + 32, &r[14], 4);
            mem.Log(sp, 19, true, bytes);
            std::memcpy(dst, &result, 4);
            mem.Log(r[2], cost - 17, true);
            mem.Log(sp, cost, false, bytes);
            r[3] = result;
            r[2] = y;
            r[1] = bits ? lo << (32 - bits) : lo;
        } else {
            cost = 68;
            if (ticks <= cost || width <= 1) return 0;
            const u32 exponent = width - 1;
            const u32 m = y << (32 - exponent);
            const u32 fraction = site->fraction;
            if (m >> 31 || site->Cold((m != 0) + (exponent >= fraction) * 2 + signs * 4)) return 0;
            // Preserve each UMULL truncation in the guest's reciprocal approximation.
            const auto high = [](u32 a, u32 b) { return static_cast<u32>((u64(a) * b) >> 32); };
            const u32 square = high(m, m);
            const u32 d = m - square;
            u32 sum = d + high(d, square);
            sum += high(high(square, square), sum);
            const u32 value = high(sum ? -sum : ~0u, x);
            const u32 shift = exponent >= fraction ? exponent - fraction : fraction - exponent;
            result = exponent >= fraction ? value >> shift : value << shift;
            if (negative) result = -result;
            std::memcpy(stack, &r[4], bytes);
            mem.Log(sp, 17, true, bytes);
            std::memcpy(dst, &result, 4);
            mem.Log(r[2], 53, true);
            mem.Log(sp, 63, false, bytes);
            r[12] = shift;
            r[1] = y;
        }
        state->cpsr_nzcv = negative ? 0x4100 : 0x8001;
    }
    r[0] = 0;
    r[15] = r[14];
    return cost;
}

void A32EmitX64::EmitArithmetic(A32EmitContext& ctx, Arithmetic a) {
    const auto reg = [](u32 index) { return MJitStateReg(static_cast<A32::Reg>(index)); };
    const auto budget = qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)];
    const auto flags = dword[r15 + offsetof(A32JitState, cpsr_nzcv)];
    const auto start = code.getCurr<const u8*>();
    Xbyak::Label slow;
    code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
    code.jne(slow, code.T_NEAR);
    // Let the ordinary paths reach the compilation threshold before skipping their inner blocks.
    // Only the guest thread touches a counter after the block is installed.
    Xbyak::Label hot;
    auto& left = arithmetic_warmups.emplace_back(16);
    code.mov(rax, reinterpret_cast<u64>(&left));
    code.cmp(byte[rax], 0);
    code.je(hot);
    code.dec(byte[rax]);
    code.jmp(slow, code.T_NEAR);
    code.L(hot);
    if (a.kind == Arithmetic::Countdown || a.kind == Arithmetic::Checksum) {
        // Leave the final iteration, short budgets and misses to the original block.
        code.mov(ecx, reg(a.count));
        code.cmp(ecx, 2);
        code.jl(slow, code.T_NEAR);
        if (a.kind == Arithmetic::Countdown) {
            code.mov(edx, 64);
            code.dec(ecx);
            code.cmp(ecx, edx);
            code.cmova(ecx, edx);
            code.lea(eax, ptr[rcx + rcx * 4]);
            code.cmp(budget, rax);
            code.jle(slow, code.T_NEAR);
            code.sub(reg(a.count), ecx);
            if (conf.frond_loop_passes) {
                code.mov(rdx, reinterpret_cast<u64>(conf.frond_loop_passes));
                code.add(qword[rdx], rcx);
            }
            code.sub(budget, rax);
            code.mov(flags, 1u << NZCV::x64_c_flag_bit);
        } else {
            Xbyak::Label loop, done;
            code.mov(rax, reinterpret_cast<u64>(conf.frond_cost_hint_on));
            code.cmp(byte[rax], 0);
            code.je(slow, code.T_NEAR);
            code.mov(r8, reinterpret_cast<u64>(conf.frond_cost_hint));
            code.cmp(dword[r8 + 12288], 0);
            code.jne(slow, code.T_NEAR);
            code.mov(esi, reg(a.remainder));
            code.mov(edi, reg(a.divisor));
            code.test(edi, 3);
            code.jnz(slow, code.T_NEAR);
            const auto page = [&](Xbyak::Reg32 address, Xbyak::Reg64 base) {
                code.mov(eax, address);
                code.shr(eax, 12);
                code.mov(base, qword[r14 + rax * 8]);
                code.and_(base, -2);
                code.jz(slow, code.T_NEAR);
                code.shl(eax, 12);
                code.sub(base, rax);
            };
            const auto hit = [&](Xbyak::Reg32 address, Xbyak::Label& miss) {
                code.mov(eax, address);
                code.mov(edx, address);
                code.and_(edx, -32);
                code.shr(eax, 5);
                code.and_(eax, 1023);
                code.cmp(dword[r8 + rax * 4], edx);
                code.jne(miss, code.T_NEAR);
            };
            hit(esi, slow);
            page(esi, r9);
            code.mov(eax, edi);
            code.and_(eax, 4095);
            code.cmp(eax, 3072);
            code.ja(slow, code.T_NEAR);
            page(edi, r10);
            code.mov(r11d, reg(a.quotient));
            code.L(loop);
            code.cmp(budget, 12 + ctx.frond_guard);
            code.jle(done, code.T_NEAR);
            code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
            code.jne(done, code.T_NEAR);
            code.movzx(ebx, byte[r9 + rsi]);
            code.xor_(bl, r11b);
            code.lea(ebp, ptr[rdi + rbx * 4]);
            hit(ebp, done);
            code.mov(edx, dword[r10 + rbp]);
            code.mov(reg(a.index), ebx);
            code.mov(reg(a.value), edx);
            code.shr(r11d, 8);
            code.xor_(r11d, edx);
            code.sub(budget, 12);
            code.inc(esi);
            code.dec(ecx);
            code.cmp(ecx, 1);
            code.je(done);
            code.test(esi, 31);
            code.jnz(loop, code.T_NEAR);
            code.L(done);
            code.cmp(ecx, reg(a.count));
            code.je(slow);
            if (conf.frond_loop_passes) {
                code.mov(rax, reinterpret_cast<u64>(conf.frond_loop_passes));
                code.mov(edx, reg(a.count));
                code.sub(edx, ecx);
                code.add(qword[rax], rdx);
            }
            code.mov(reg(a.remainder), esi);
            code.mov(reg(a.quotient), r11d);
            code.mov(reg(a.count), ecx);
            code.mov(flags, 1u << NZCV::x64_c_flag_bit);
        }
        code.L(slow);
        ctx.frond_stub_bytes += static_cast<size_t>(code.getCurr<const u8*>() - start);
        return;
    }
    if (a.kind == Arithmetic::MultiplyCall || a.kind == Arithmetic::DivideCall || a.kind == Arithmetic::ReciprocalCall) {
        code.mov(code.ABI_PARAM1, r15);
        code.mov(code.ABI_PARAM2, budget);
        code.mov(code.ABI_PARAM3, r14);
        auto& site = arithmetic_calls.emplace_back(CallSite{a.kind, a.fraction});
        code.mov(code.ABI_PARAM4, reinterpret_cast<u64>(&site));
        code.CallFunction(&FixedPointCall);
        code.test(rax, rax);
        code.jz(slow, code.T_NEAR);
        code.sub(budget, rax);
        EmitX64::EmitTerminal(IR::Term::PopRSBHint{}, ctx.Location(), false);
        code.L(slow);
        ctx.frond_stub_bytes += static_cast<size_t>(code.getCurr<const u8*>() - start);
        return;
    }
    if (a.kind == Arithmetic::Divide) {
        // Eleven ticks per taken loop and eight on the last pass. CMP count, #0 leaves Z and C set.
        Xbyak::Label again, done;
        code.mov(ecx, reg(a.count));
        code.cmp(ecx, 31);
        code.ja(slow, code.T_NEAR);
        code.imul(eax, ecx, 11);
        code.add(eax, 8);
        code.cmp(budget, rax);
        code.jle(slow, code.T_NEAR);
        code.mov(edi, reg(a.remainder));
        code.mov(esi, reg(a.divisor));
        code.mov(edx, reg(a.quotient));
        code.L(again);
        code.mov(r9d, edi);
        code.sub(r9d, esi);
        code.cmovnc(edi, r9d);
        code.sbb(edx, -1);
        code.test(ecx, ecx);
        code.jz(done);
        code.shl(edx, 1);
        code.shr(esi, 1);
        code.dec(ecx);
        code.jmp(again);
        code.L(done);
        code.mov(reg(a.remainder), edi);
        code.mov(reg(a.divisor), esi);
        code.mov(reg(a.quotient), edx);
        code.mov(reg(a.count), ecx);
        code.mov(flags, 0x4100);
        code.sub(budget, rax);
    } else {
        code.cmp(budget, 11);
        code.jle(slow, code.T_NEAR);
        code.cmp(reg(2), 0);
        code.je(slow, code.T_NEAR);
        code.mov(ecx, reg(3));
        code.sub(ecx, 2);
        code.cmp(ecx, 29);
        code.ja(slow, code.T_NEAR);
        code.movsxd(rax, reg(0));
        code.movsxd(rdx, reg(1));
        code.imul(rax, rdx);
        code.mov(r8, rax);
        code.shr(r8, 32);
        code.mov(edx, r8d);
        // ASRS gives the carry for a zero high part. For -1, CMN sets both Z and C.
        code.bt(r8d, ecx);
        code.setc(dil);
        code.movzx(edi, dil);
        code.shl(edi, 8);
        code.or_(edi, 0x4000);
        code.inc(ecx);
        code.sar(edx, cl);
        Xbyak::Label ok;
        code.test(edx, edx);
        code.jz(ok);
        code.cmp(edx, -1);
        code.jne(slow, code.T_NEAR);
        code.mov(edi, 0x4100);
        code.L(ok);
        code.mov(reg(0), edx);
        code.mov(reg(1), r8d);
        code.mov(reg(12), eax);
        code.mov(flags, edi);
        code.sub(budget, 11);
    }
    EmitX64::EmitTerminal(IR::Term::LinkBlock{ctx.Location().AdvancePC(a.Bytes())}, ctx.Location(), false);
    code.L(slow);
    ctx.frond_stub_bytes += static_cast<size_t>(code.getCurr<const u8*>() - start);
}

void A32EmitX64::EmitCondPrelude(A32EmitContext& ctx) {
    if (ctx.block.GetCondition() == IR::Cond::AL) {
        ASSERT(!ctx.block.HasConditionFailedLocation());
        return;
    }

    ASSERT(ctx.block.HasConditionFailedLocation());

    // Frond: NZ and NZC update one byte. Read that same byte for simple XScale conditions.
    Xbyak::Label pass;
    const auto cond = ctx.block.GetCondition();
    if (conf.frond_late_log && conf.frond_fcse_mva && cond <= IR::Cond::PL) {
        const auto bit = cond <= IR::Cond::NE ? NZCV::x64_z_flag_bit
                       : cond <= IR::Cond::CC ? NZCV::x64_c_flag_bit : NZCV::x64_n_flag_bit;
        code.test(code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1], 1u << (bit - 8));
        if (cond == IR::Cond::EQ || cond == IR::Cond::CS || cond == IR::Cond::MI) {
            code.jnz(pass);
        } else {
            code.jz(pass);
        }
    } else {
        pass = EmitCond(cond);
    }
    // Frond: in a checked block, failed instructions that may not all fit go to the interpreter.
    if (ctx.frond_checked && ctx.block.ConditionFailedCycleCount() > 1) {
        const u64 need = ctx.block.ConditionFailedCycleCount() - 1;
        ASSERT(need <= 0x7fffffff);
        const auto tail = GenSharedLabel();
        code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], static_cast<u32>(need));
        code.jle(*tail, code.T_NEAR);
        const u32 start = ctx.Location().PC();
        ctx.deferred_emits.emplace_back([this, tail, start] {
            code.L(*tail);
            code.mov(MJitStateReg(A32::Reg::PC), start);
            code.lock();
            code.or_(dword[r15 + offsetof(A32JitState, halt_reason)], conf.frond_deadline_halt);
            code.ForceReturnFromRunCode();
        });
    }
    if (conf.enable_cycle_counting) {
        EmitAddCycles(ctx.block.ConditionFailedCycleCount());
    }
    EmitTerminal(IR::Term::LinkBlock{ctx.block.ConditionFailedLocation()}, ctx.Location().SetSingleStepping(false), ctx.IsSingleStep());
    code.L(pass);
}

void A32EmitX64::ClearFastDispatchTable() {
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        fast_dispatch_table.fill({});
    }
}

void A32EmitX64::GenTerminalHandlers() {
    // PC ends up in ebp, location_descriptor ends up in rbx
    const auto calculate_location_descriptor = [this] {
        // This calculation has to match up with IREmitter::PushRSB
        code.mov(ebx, dword[r15 + offsetof(A32JitState, upper_location_descriptor)]);
        code.mov(ecx, MJitStateReg(A32::Reg::PC));
        if (conf.frond_shared_from) {
            // Frond: the tag bits as the PC's block is kept (UserConfig::frond_shared_from).
            code.and_(ebx, ~conf.frond_tag_mask);
            code.mov(eax, conf.frond_shared_tag);
            code.cmp(ecx, conf.frond_shared_from);
            code.cmovb(eax, dword[r15 + offsetof(A32JitState, frond_low_tag)]);
            code.or_(ebx, eax);
        }
        code.shl(rbx, 32);
        code.mov(ebp, ecx);
        code.or_(rbx, rcx);
    };

    Xbyak::Label fast_dispatch_cache_miss, rsb_cache_miss;

    code.align();
    terminal_handler_pop_rsb_hint = code.getCurr<const void*>();
    calculate_location_descriptor();
    code.mov(eax, dword[r15 + offsetof(A32JitState, rsb_ptr)]);
    code.sub(eax, 1);
    code.and_(eax, u32(A32JitState::RSBPtrMask));
    code.mov(dword[r15 + offsetof(A32JitState, rsb_ptr)], eax);
    code.cmp(rbx, qword[r15 + offsetof(A32JitState, rsb_location_descriptors) + rax * sizeof(u64)]);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.jne(rsb_cache_miss);
    } else {
        code.jne(code.GetReturnFromRunCodeAddress());
    }
    code.mov(rax, qword[r15 + offsetof(A32JitState, rsb_codeptrs) + rax * sizeof(u64)]);
    code.jmp(rax);
    PerfMapRegister(terminal_handler_pop_rsb_hint, code.getCurr(), "a32_terminal_handler_pop_rsb_hint");

    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.align();
        terminal_handler_fast_dispatch_hint = code.getCurr<const void*>();
        calculate_location_descriptor();
        code.L(rsb_cache_miss);
        code.mov(r12, reinterpret_cast<u64>(fast_dispatch_table.data()));
        code.mov(rbp, rbx);
        if (code.HasHostFeature(HostFeature::SSE42)) {
            code.crc32(rbp, r12);
        }
        code.and_(ebp, fast_dispatch_table_mask);
        code.lea(rbp, ptr[r12 + rbp]);
        code.cmp(rbx, qword[rbp + offsetof(FastDispatchEntry, location_descriptor)]);
        code.jne(fast_dispatch_cache_miss);
        code.jmp(ptr[rbp + offsetof(FastDispatchEntry, code_ptr)]);
        code.L(fast_dispatch_cache_miss);
        code.mov(qword[rbp + offsetof(FastDispatchEntry, location_descriptor)], rbx);
        code.LookupBlock();
        code.mov(ptr[rbp + offsetof(FastDispatchEntry, code_ptr)], rax);
        // Frond: a block that isn't compiled yet (cold or queued) looks up as the dispatcher. That entry is
        // emptied again, or every later hit would go through the dispatcher's full lookup even once the block
        // is in (as the arm64 backend's FillFastDispatch does).
        Xbyak::Label keep;
        code.mov(rcx, reinterpret_cast<u64>(code.GetReturnFromRunCodeAddress()));
        code.cmp(rax, rcx);
        code.jne(keep);
        code.mov(rcx, 0xFFFF'FFFF'FFFF'FFFFull);
        code.mov(qword[rbp + offsetof(FastDispatchEntry, location_descriptor)], rcx);
        code.L(keep);
        code.jmp(rax);
        PerfMapRegister(terminal_handler_fast_dispatch_hint, code.getCurr(), "a32_terminal_handler_fast_dispatch_hint");

        code.align();
        fast_dispatch_table_lookup = code.getCurr<FastDispatchEntry& (*)(u64)>();
        code.mov(code.ABI_PARAM2, reinterpret_cast<u64>(fast_dispatch_table.data()));
        if (code.HasHostFeature(HostFeature::SSE42)) {
            code.crc32(code.ABI_PARAM1, code.ABI_PARAM2);
        }
        code.and_(code.ABI_PARAM1.cvt32(), fast_dispatch_table_mask);
        code.lea(code.ABI_RETURN, code.ptr[code.ABI_PARAM1 + code.ABI_PARAM2]);
        code.ret();
        PerfMapRegister(fast_dispatch_table_lookup, code.getCurr(), "a32_fast_dispatch_table_lookup");
    }
}

void A32EmitX64::EmitA32SetCheckBit(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg8 to_store = ctx.reg_alloc.UseGpr(args[0]).cvt8();
    code.mov(code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], to_store);
}

void A32EmitX64::EmitA32GetRegister(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::Reg reg = inst->GetArg(0).GetA32RegRef();
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();

    code.mov(result, MJitStateReg(reg));
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32GetExtendedRegister32(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsSingleExtReg(reg));

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    code.movss(result, MJitStateExtReg(reg));
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32GetExtendedRegister64(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg));

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    code.movsd(result, MJitStateExtReg(reg));
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32GetVector(A32EmitContext& ctx, IR::Inst* inst) {
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg) || A32::IsQuadExtReg(reg));

    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    if (A32::IsDoubleExtReg(reg)) {
        code.movsd(result, MJitStateExtReg(reg));
    } else {
        code.movaps(result, MJitStateExtReg(reg));
    }
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32SetRegister(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::Reg reg = inst->GetArg(0).GetA32RegRef();

    if (args[1].IsImmediate()) {
        code.mov(MJitStateReg(reg), args[1].GetImmediateU32());
    } else if (args[1].IsInXmm()) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
        code.movd(MJitStateReg(reg), to_store);
    } else {
        const Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(args[1]).cvt32();
        code.mov(MJitStateReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32SetExtendedRegister32(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsSingleExtReg(reg));

    if (args[1].IsInXmm()) {
        Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
        code.movss(MJitStateExtReg(reg), to_store);
    } else {
        Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(args[1]).cvt32();
        code.mov(MJitStateExtReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32SetExtendedRegister64(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg));

    if (args[1].IsInXmm()) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
        code.movsd(MJitStateExtReg(reg), to_store);
    } else {
        const Xbyak::Reg64 to_store = ctx.reg_alloc.UseGpr(args[1]);
        code.mov(MJitStateExtReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32SetVector(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const A32::ExtReg reg = inst->GetArg(0).GetA32ExtRegRef();
    ASSERT(A32::IsDoubleExtReg(reg) || A32::IsQuadExtReg(reg));

    const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[1]);
    if (A32::IsDoubleExtReg(reg)) {
        code.movsd(MJitStateExtReg(reg), to_store);
    } else {
        code.movaps(MJitStateExtReg(reg), to_store);
    }
}

void A32EmitX64::EmitA32GetCpsr(A32EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();
    const Xbyak::Reg32 tmp2 = ctx.reg_alloc.ScratchGpr().cvt32();

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        // Here we observe that cpsr_et and cpsr_ge are right next to each other in memory,
        // so we load them both at the same time with one 64-bit read. This allows us to
        // extract all of their bits together at once with one pext.
        static_assert(offsetof(A32JitState, upper_location_descriptor) + 4 == offsetof(A32JitState, cpsr_ge));
        code.mov(result.cvt64(), qword[r15 + offsetof(A32JitState, upper_location_descriptor)]);
        code.mov(tmp.cvt64(), 0x80808080'00000003ull);
        code.pext(result.cvt64(), result.cvt64(), tmp.cvt64());
        code.mov(tmp, 0x000f0220);
        code.pdep(result, result, tmp);
    } else {
        code.mov(result, dword[r15 + offsetof(A32JitState, upper_location_descriptor)]);
        code.imul(result, result, 0x120);
        code.and_(result, 0x00000220);

        code.mov(tmp, dword[r15 + offsetof(A32JitState, cpsr_ge)]);
        code.and_(tmp, 0x80808080);
        code.imul(tmp, tmp, 0x00204081);
        code.shr(tmp, 12);
        code.and_(tmp, 0x000f0000);
        code.or_(result, tmp);
    }

    code.mov(tmp, dword[r15 + offsetof(A32JitState, cpsr_q)]);
    code.shl(tmp, 27);
    code.or_(result, tmp);

    code.mov(tmp2, dword[r15 + offsetof(A32JitState, cpsr_nzcv)]);
    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        code.mov(tmp, NZCV::x64_mask);
        code.pext(tmp2, tmp2, tmp);
        code.shl(tmp2, 28);
    } else {
        code.and_(tmp2, NZCV::x64_mask);
        code.imul(tmp2, tmp2, NZCV::from_x64_multiplier);
        code.and_(tmp2, NZCV::arm_mask);
    }
    code.or_(result, tmp2);

    code.or_(result, dword[r15 + offsetof(A32JitState, cpsr_jaifm)]);

    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32SetCpsr(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg32 cpsr = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();
    const Xbyak::Reg32 tmp2 = ctx.reg_alloc.ScratchGpr().cvt32();

    if (conf.always_little_endian) {
        code.and_(cpsr, 0xFFFFFDFF);
    }

    // cpsr_q
    code.bt(cpsr, 27);
    code.setc(code.byte[r15 + offsetof(A32JitState, cpsr_q)]);

    // cpsr_nzcv
    code.mov(tmp, cpsr);
    code.shr(tmp, 28);
    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        code.mov(tmp2, NZCV::x64_mask);
        code.pdep(tmp, tmp, tmp2);
    } else {
        code.imul(tmp, tmp, NZCV::to_x64_multiplier);
        code.and_(tmp, NZCV::x64_mask);
    }
    code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], tmp);

    // cpsr_jaifm
    code.mov(tmp, cpsr);
    code.and_(tmp, 0x010001DF);
    code.mov(dword[r15 + offsetof(A32JitState, cpsr_jaifm)], tmp);

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        // cpsr_et and cpsr_ge
        static_assert(offsetof(A32JitState, upper_location_descriptor) + 4 == offsetof(A32JitState, cpsr_ge));
        // This mask is 0x7FFF0000, because we do not want the MSB to be sign extended to the upper dword.
        static_assert((A32::LocationDescriptor::FPSCR_MODE_MASK & ~0x7FFF0000) == 0);

        code.and_(qword[r15 + offsetof(A32JitState, upper_location_descriptor)], u32(0x7FFF0000));
        code.mov(tmp, 0x000f0220);
        code.pext(cpsr, cpsr, tmp);
        code.mov(tmp.cvt64(), 0x01010101'00000003ull);
        code.pdep(cpsr.cvt64(), cpsr.cvt64(), tmp.cvt64());
        // We perform SWAR partitioned subtraction here, to negate the GE bytes.
        code.mov(tmp.cvt64(), 0x80808080'00000003ull);
        code.mov(tmp2.cvt64(), tmp.cvt64());
        code.sub(tmp.cvt64(), cpsr.cvt64());
        code.xor_(tmp.cvt64(), tmp2.cvt64());
        code.or_(qword[r15 + offsetof(A32JitState, upper_location_descriptor)], tmp.cvt64());
    } else {
        code.and_(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], u32(0xFFFF0000));
        code.mov(tmp, cpsr);
        code.and_(tmp, 0x00000220);
        code.imul(tmp, tmp, 0x00900000);
        code.shr(tmp, 28);
        code.or_(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], tmp);

        code.and_(cpsr, 0x000f0000);
        code.shr(cpsr, 16);
        code.imul(cpsr, cpsr, 0x00204081);
        code.and_(cpsr, 0x01010101);
        code.mov(tmp, 0x80808080);
        code.sub(tmp, cpsr);
        code.xor_(tmp, 0x80808080);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_ge)], tmp);
    }
}

void A32EmitX64::EmitA32SetCpsrNZCV(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const Xbyak::Reg32 to_store = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
    code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], to_store);
}

void A32EmitX64::EmitA32SetCpsrNZCVRaw(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        const u32 imm = args[0].GetImmediateU32();

        code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], NZCV::ToX64(imm));
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
        const Xbyak::Reg32 b = ctx.reg_alloc.ScratchGpr().cvt32();

        code.shr(a, 28);
        code.mov(b, NZCV::x64_mask);
        code.pdep(a, a, b);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], a);
    } else {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

        code.shr(a, 28);
        code.imul(a, a, NZCV::to_x64_multiplier);
        code.and_(a, NZCV::x64_mask);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], a);
    }
}

void A32EmitX64::EmitA32SetCpsrNZCVQ(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        const u32 imm = args[0].GetImmediateU32();

        code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], NZCV::ToX64(imm));
        code.mov(code.byte[r15 + offsetof(A32JitState, cpsr_q)], u8((imm & 0x08000000) != 0 ? 1 : 0));
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
        const Xbyak::Reg32 b = ctx.reg_alloc.ScratchGpr().cvt32();

        code.shr(a, 28);
        code.setc(code.byte[r15 + offsetof(A32JitState, cpsr_q)]);
        code.mov(b, NZCV::x64_mask);
        code.pdep(a, a, b);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], a);
    } else {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

        code.shr(a, 28);
        code.setc(code.byte[r15 + offsetof(A32JitState, cpsr_q)]);
        code.imul(a, a, NZCV::to_x64_multiplier);
        code.and_(a, NZCV::x64_mask);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_nzcv)], a);
    }
}

void A32EmitX64::EmitA32SetCpsrNZ(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const Xbyak::Reg32 nz = ctx.reg_alloc.UseGpr(args[0]).cvt32();
    const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();

    code.movzx(tmp, code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1]);
    code.and_(tmp, 1);
    code.or_(tmp, nz);
    code.mov(code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1], tmp.cvt8());
}

void A32EmitX64::EmitA32SetCpsrNZC(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (args[0].IsImmediate()) {
        if (args[1].IsImmediate()) {
            const bool c = args[1].GetImmediateU1();

            code.mov(code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1], c);
        } else {
            const Xbyak::Reg8 c = ctx.reg_alloc.UseGpr(args[1]).cvt8();

            code.mov(code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1], c);
        }
    } else {
        const Xbyak::Reg32 nz = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

        if (args[1].IsImmediate()) {
            const bool c = args[1].GetImmediateU1();

            code.or_(nz, c);
            code.mov(code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1], nz.cvt8());
        } else {
            const Xbyak::Reg32 c = ctx.reg_alloc.UseGpr(args[1]).cvt32();

            code.or_(nz, c);
            code.mov(code.byte[r15 + offsetof(A32JitState, cpsr_nzcv) + 1], nz.cvt8());
        }
    }
}

static void EmitGetFlag(BlockOfCode& code, A32EmitContext& ctx, IR::Inst* inst, size_t flag_bit) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, dword[r15 + offsetof(A32JitState, cpsr_nzcv)]);
    if (flag_bit != 0) {
        code.shr(result, static_cast<int>(flag_bit));
    }
    code.and_(result, 1);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32GetCFlag(A32EmitContext& ctx, IR::Inst* inst) {
    EmitGetFlag(code, ctx, inst, NZCV::x64_c_flag_bit);
}

void A32EmitX64::EmitA32OrQFlag(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        if (args[0].GetImmediateU1()) {
            code.mov(dword[r15 + offsetof(A32JitState, cpsr_q)], 1);
        }
    } else {
        const Xbyak::Reg8 to_store = ctx.reg_alloc.UseGpr(args[0]).cvt8();

        code.or_(code.byte[r15 + offsetof(A32JitState, cpsr_q)], to_store);
    }
}

void A32EmitX64::EmitA32GetGEFlags(A32EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Xmm result = ctx.reg_alloc.ScratchXmm();
    code.movd(result, dword[r15 + offsetof(A32JitState, cpsr_ge)]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32SetGEFlags(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(!args[0].IsImmediate());

    if (args[0].IsInXmm()) {
        const Xbyak::Xmm to_store = ctx.reg_alloc.UseXmm(args[0]);
        code.movd(dword[r15 + offsetof(A32JitState, cpsr_ge)], to_store);
    } else {
        const Xbyak::Reg32 to_store = ctx.reg_alloc.UseGpr(args[0]).cvt32();
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_ge)], to_store);
    }
}

void A32EmitX64::EmitA32SetGEFlagsCompressed(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    if (args[0].IsImmediate()) {
        const u32 imm = args[0].GetImmediateU32();
        u32 ge = 0;
        ge |= mcl::bit::get_bit<19>(imm) ? 0xFF000000 : 0;
        ge |= mcl::bit::get_bit<18>(imm) ? 0x00FF0000 : 0;
        ge |= mcl::bit::get_bit<17>(imm) ? 0x0000FF00 : 0;
        ge |= mcl::bit::get_bit<16>(imm) ? 0x000000FF : 0;

        code.mov(dword[r15 + offsetof(A32JitState, cpsr_ge)], ge);
    } else if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();
        const Xbyak::Reg32 b = ctx.reg_alloc.ScratchGpr().cvt32();

        code.mov(b, 0x01010101);
        code.shr(a, 16);
        code.pdep(a, a, b);
        code.imul(a, a, 0xFF);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_ge)], a);
    } else {
        const Xbyak::Reg32 a = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

        code.shr(a, 16);
        code.and_(a, 0xF);
        code.imul(a, a, 0x00204081);
        code.and_(a, 0x01010101);
        code.imul(a, a, 0xFF);
        code.mov(dword[r15 + offsetof(A32JitState, cpsr_ge)], a);
    }
}

void A32EmitX64::EmitA32DataSynchronizationBarrier(A32EmitContext&, IR::Inst*) {
    code.mfence();
    code.lfence();
}

void A32EmitX64::EmitA32DataMemoryBarrier(A32EmitContext&, IR::Inst*) {
    code.mfence();
}

void A32EmitX64::EmitA32InstructionSynchronizationBarrier(A32EmitContext& ctx, IR::Inst*) {
    if (!conf.hook_isb) {
        return;
    }

    ctx.reg_alloc.HostCall(nullptr);
    Devirtualize<&A32::UserCallbacks::InstructionSynchronizationBarrierRaised>(conf.callbacks).EmitCall(code);
}

void A32EmitX64::EmitA32BXWritePC(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    auto& arg = args[0];

    const u32 upper_without_t = (ctx.EndLocation().SetSingleStepping(false).UniqueHash() >> 32) & 0xFFFFFFFE;

    // Pseudocode:
    // if (new_pc & 1) {
    //    new_pc &= 0xFFFFFFFE;
    //    cpsr.T = true;
    // } else {
    //    new_pc &= 0xFFFFFFFC;
    //    cpsr.T = false;
    // }
    // We rely on the fact we disallow EFlag from changing within a block.

    if (arg.IsImmediate()) {
        const u32 new_pc = arg.GetImmediateU32();
        const u32 mask = mcl::bit::get_bit<0>(new_pc) ? 0xFFFFFFFE : 0xFFFFFFFC;
        const u32 new_upper = upper_without_t | (mcl::bit::get_bit<0>(new_pc) ? 1 : 0);

        code.mov(MJitStateReg(A32::Reg::PC), new_pc & mask);
        code.mov(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], new_upper);
    } else {
        const Xbyak::Reg32 new_pc = ctx.reg_alloc.UseScratchGpr(arg).cvt32();
        const Xbyak::Reg32 mask = ctx.reg_alloc.ScratchGpr().cvt32();
        const Xbyak::Reg32 new_upper = ctx.reg_alloc.ScratchGpr().cvt32();

        code.mov(mask, new_pc);
        code.and_(mask, 1);
        code.lea(new_upper, ptr[mask.cvt64() + upper_without_t]);
        code.lea(mask, ptr[mask.cvt64() + mask.cvt64() * 1 - 4]);  // mask = pc & 1 ? 0xFFFFFFFE : 0xFFFFFFFC
        code.and_(new_pc, mask);
        code.mov(MJitStateReg(A32::Reg::PC), new_pc);
        code.mov(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], new_upper);
    }
}

void A32EmitX64::EmitA32UpdateUpperLocationDescriptor(A32EmitContext& ctx, IR::Inst*) {
    for (auto& inst : ctx.block) {
        if (inst.GetOpcode() == IR::Opcode::A32BXWritePC) {
            return;
        }
    }
    EmitSetUpperLocationDescriptor(ctx.EndLocation(), ctx.Location());
}

void A32EmitX64::EmitA32CallSupervisor(A32EmitContext& ctx, IR::Inst* inst) {
    code.SwitchMxcsrOnExit();

    if (conf.enable_cycle_counting) {
        ctx.reg_alloc.HostCall(nullptr);
        code.mov(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)]);
        code.sub(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)]);
        Devirtualize<&A32::UserCallbacks::AddTicks>(conf.callbacks).EmitCall(code);
        ctx.reg_alloc.EndOfAllocScope();
    }

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, {}, args[0]);
    Devirtualize<&A32::UserCallbacks::CallSVC>(conf.callbacks).EmitCall(code);

    if (conf.enable_cycle_counting) {
        Devirtualize<&A32::UserCallbacks::GetTicksRemaining>(conf.callbacks).EmitCall(code);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)], code.ABI_RETURN);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], code.ABI_RETURN);
        code.SwitchMxcsrOnEntry();
    }
}

// Frond: the run ends before this instruction when a callback in the one before set a deadline bit.
// The exit is out of line: the check is taken rarely.
void A32EmitX64::EmitA32FrondCheckDeadline(A32EmitContext& ctx, IR::Inst* inst) {
    if (!conf.frond_deadline_check || !conf.check_halt_on_memory_access) return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const auto exit = GenSharedLabel();
    code.test(dword[r15 + offsetof(A32JitState, halt_reason)], conf.frond_deadline_check);
    code.jnz(*exit, code.T_NEAR);
    const bool tails = conf.frond_compiled_tails && !ctx.frond_checked && conf.enable_cycle_counting;
    ctx.deferred_emits.emplace_back([this, &ctx, exit, current_location, tails] {
        code.L(*exit);
        EmitSetUpperLocationDescriptor(current_location, ctx.Location());
        code.mov(MJitStateReg(A32::Reg::PC), current_location.PC());
        // The block's instructions before this one ran; the interpreter charges this one.
        if (conf.enable_cycle_counting) {
            if (const size_t before = ctx.block.FrondCyclesBefore(current_location.PC())) {
                EmitAddCycles(before);
            }
        }
        if (tails) {
            // The deadline bit alone (a callback's charges passed the block's guard) comes off. With cycles left the
            // dispatcher goes on in the checked version from this instruction (its frond_resumes), else the run ends.
            Xbyak::Label out;
            code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], conf.frond_deadline_check);
            code.jne(out);
            code.lock();
            code.and_(dword[r15 + offsetof(A32JitState, halt_reason)], ~conf.frond_deadline_check);
            code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
            code.jle(out);
            code.or_(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], u32(8));
            code.ReturnFromRunCode();
            code.L(out);
        }
        code.ForceReturnFromRunCode();
    });
}

// Frond: in a checked block, the run ends before this instruction when the cycles left don't reach it, as an
// interpreter checking before each instruction would end it. The block's instructions before it are charged.
void A32EmitX64::EmitA32FrondCheckCycles(A32EmitContext& ctx, IR::Inst* inst) {
    if (!conf.enable_cycle_counting) return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const size_t before = ctx.block.FrondCyclesBefore(current_location.PC());
    ASSERT(before <= 0x7fffffff);
    const auto exit = GenSharedLabel();
    // A run can also start here, from an entry out of line (frond_resumes), when nothing the instructions before
    // left in host registers is used later (the get/set pass keeps no values across this check), and only where an
    // instruction of the block follows: an entry at its end location would send a block that doesn't fit back to
    // itself.
    const bool inside = current_location.PC() < A32::LocationDescriptor{ctx.block.EndLocation()}.PC();
    if (ctx.frond_checked && inside && ctx.block.GetCondition() == IR::Cond::AL && ctx.reg_alloc.NoMoreUses()) {
        const auto here = GenSharedLabel();
        code.L(*here);
        ctx.deferred_emits.emplace_back([this, &ctx, here, current_location, before] {
            ctx.frond_resumes.emplace_back(current_location.SetFrondChecked(true), code.getCurr<CodePtr>());
            // The dispatcher enters with the checked bit set; it comes off here, as at the block's start.
            code.and_(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], ~u32(8));
            // The page guard for the pages from here on, as at the block's start.
            const u32 pc = current_location.PC();
            EmitInstructionLineGuard(pc);
            const u32 last = A32::LocationDescriptor{ctx.block.EndLocation()}.PC() - 1;
            if (const auto* guard = conf.FrondPageGuard(A32::LocationDescriptor{ctx.block.Location()}.FPSCR().Value())) {
                for (u32 page = pc >> 12; page <= last >> 12 && page < (conf.frond_page_guard_end >> 12); page++) {
                    Xbyak::Label open;
                    code.mov(rax, mcl::bit_cast<u64>(guard + page));
                    code.cmp(byte[rax], 0);
                    code.je(open);
                    code.mov(MJitStateReg(A32::Reg::PC), pc);
                    code.mov(code.ABI_PARAM2.cvt32(), page << 12);
                    code.SwitchMxcsrOnExit();
                    Devirtualize<&A32::UserCallbacks::FrondPageGuardExit>(conf.callbacks).EmitCall(code);
                    code.ReturnFromRunCode(true);
                    code.L(open);
                }
            }
            // The block's code counts the cycles left from its start.
            if (before) code.add(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], static_cast<u32>(before));
            code.jmp(*here, code.T_NEAR);
        });
    }
    code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], static_cast<u32>(before));
    code.jle(*exit, code.T_NEAR);
    ctx.deferred_emits.emplace_back([this, &ctx, exit, current_location, before] {
        code.L(*exit);
        EmitSetUpperLocationDescriptor(current_location, ctx.Location());
        code.mov(MJitStateReg(A32::Reg::PC), current_location.PC());
        if (before) EmitAddCycles(before);
        code.ForceReturnFromRunCode();
    });
}

// Frond: the late charge log record of the code line the instruction is fetched from (A32::UserConfig::
// frond_late_fetch_lines), as the arm64 backend writes it.
void A32EmitX64::EmitA32FrondFetchLine(A32EmitContext& ctx, IR::Inst* inst) {
    if (!conf.frond_late_log || !conf.frond_late_fetch_lines || !conf.frond_cost_hint || !conf.frond_cost_hint_on ||
        !*conf.frond_cost_hint_on || !conf.enable_cycle_counting)
        return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const u32 pc = current_location.PC();
    u64 before = ctx.block.FrondCyclesBefore(pc);
    if (conf.frond_late_high_ticks) before >>= 32;
    const Xbyak::Reg64 t = ctx.reg_alloc.ScratchGpr(), p = ctx.reg_alloc.ScratchGpr();
    code.mov(t.cvt32(), dword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining) + (conf.frond_late_high_ticks ? 4 : 0)]);
    code.add(t.cvt32(), (7u << 21) - static_cast<u32>(before));
    code.shl(t, 32);
    code.mov(p.cvt32(), pc);
    code.or_(t, p);
    code.mov(p, qword[r15 + offsetof(A32JitState, frond_late_log)]);
    code.mov(qword[p], t);
    code.add(qword[r15 + offsetof(A32JitState, frond_late_log)], 8);
}

// Frond: before a Thumb BL or BLX pair, when the cycles left end within its first half, the interpreter runs
// from the pair, as for a block's tail (frond_deadline_halt). The block's instructions before it are charged.
void A32EmitX64::EmitA32FrondCheckPair(A32EmitContext& ctx, IR::Inst* inst) {
    if (!conf.enable_cycle_counting || !conf.frond_deadline_halt) return;
    const A32::LocationDescriptor current_location{IR::LocationDescriptor{inst->GetArg(0).GetU64()}};
    const size_t before = ctx.block.FrondCyclesBefore(current_location.PC());
    const u64 need = before + inst->GetArg(1).GetU64();
    const auto exit = GenSharedLabel();
    const auto remaining = qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)];
    if (need <= 0x7fffffff) {
        code.cmp(remaining, static_cast<u32>(need));
    } else {
        code.mov(rax, need);
        code.cmp(remaining, rax);
    }
    code.jle(*exit, code.T_NEAR);
    ctx.deferred_emits.emplace_back([this, &ctx, exit, current_location, before] {
        code.L(*exit);
        EmitSetUpperLocationDescriptor(current_location, ctx.Location());
        code.mov(MJitStateReg(A32::Reg::PC), current_location.PC());
        if (before) EmitAddCycles(before);
        code.lock();
        code.or_(dword[r15 + offsetof(A32JitState, halt_reason)], conf.frond_deadline_halt);
        code.ForceReturnFromRunCode();
    });
}

void A32EmitX64::EmitA32ExceptionRaised(A32EmitContext& ctx, IR::Inst* inst) {
    code.SwitchMxcsrOnExit();

    ctx.reg_alloc.HostCall(nullptr);
    if (conf.enable_cycle_counting) {
        code.mov(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)]);
        code.sub(code.ABI_PARAM2, qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)]);
        Devirtualize<&A32::UserCallbacks::AddTicks>(conf.callbacks).EmitCall(code);
    }
    ctx.reg_alloc.EndOfAllocScope();

    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ASSERT(args[0].IsImmediate() && args[1].IsImmediate());
    const u32 pc = args[0].GetImmediateU32();
    const u64 exception = args[1].GetImmediateU64();
    Devirtualize<&A32::UserCallbacks::ExceptionRaised>(conf.callbacks).EmitCall(code, [&](RegList param) {
        code.mov(param[0], pc);
        code.mov(param[1], exception);
    });

    if (conf.enable_cycle_counting) {
        Devirtualize<&A32::UserCallbacks::GetTicksRemaining>(conf.callbacks).EmitCall(code);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_to_run)], code.ABI_RETURN);
        code.mov(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], code.ABI_RETURN);
        code.SwitchMxcsrOnEntry();
    }
}

static u32 GetFpscrImpl(A32JitState* jit_state) {
    return jit_state->Fpscr();
}

void A32EmitX64::EmitA32GetFpscr(A32EmitContext& ctx, IR::Inst* inst) {
    ctx.reg_alloc.HostCall(inst);
    code.mov(code.ABI_PARAM1, code.r15);

    code.stmxcsr(code.dword[code.r15 + offsetof(A32JitState, guest_MXCSR)]);
    code.CallFunction(&GetFpscrImpl);
}

static void SetFpscrImpl(u32 value, A32JitState* jit_state) {
    jit_state->SetFpscr(value);
}

void A32EmitX64::EmitA32SetFpscr(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    ctx.reg_alloc.HostCall(nullptr, args[0]);
    code.mov(code.ABI_PARAM2, code.r15);

    code.CallFunction(&SetFpscrImpl);
    code.ldmxcsr(code.dword[code.r15 + offsetof(A32JitState, guest_MXCSR)]);
}

void A32EmitX64::EmitA32GetFpscrNZCV(A32EmitContext& ctx, IR::Inst* inst) {
    const Xbyak::Reg32 result = ctx.reg_alloc.ScratchGpr().cvt32();
    code.mov(result, dword[r15 + offsetof(A32JitState, fpsr_nzcv)]);
    ctx.reg_alloc.DefineValue(inst, result);
}

void A32EmitX64::EmitA32SetFpscrNZCV(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    if (code.HasHostFeature(HostFeature::FastBMI2)) {
        const Xbyak::Reg32 value = ctx.reg_alloc.UseGpr(args[0]).cvt32();
        const Xbyak::Reg32 tmp = ctx.reg_alloc.ScratchGpr().cvt32();

        code.mov(tmp, NZCV::x64_mask);
        code.pext(tmp, value, tmp);
        code.shl(tmp, 28);
        code.mov(dword[r15 + offsetof(A32JitState, fpsr_nzcv)], tmp);

        return;
    }

    const Xbyak::Reg32 value = ctx.reg_alloc.UseScratchGpr(args[0]).cvt32();

    code.and_(value, NZCV::x64_mask);
    code.imul(value, value, NZCV::from_x64_multiplier);
    code.and_(value, NZCV::arm_mask);
    code.mov(dword[r15 + offsetof(A32JitState, fpsr_nzcv)], value);
}

static void EmitCoprocessorException() {
    ASSERT_FALSE("Should raise coproc exception here");
}

// Frond: with the cost hint, a coprocessor callback sees the block's cycles through its instruction, as a
// memory callback does (frond_cycles_in_block); 0 when there's nothing to store.
static u32 FrondCoprocThrough(A32EmitContext& ctx, const A32::UserConfig& conf, IR::Inst* op) {
    if (!conf.enable_cycle_counting || !conf.frond_cost_hint) return 0;
    return static_cast<u32>(ctx.block.FrondCyclesThrough(op->frond_pc));
}

static void CallCoprocCallback(BlockOfCode& code, RegAlloc& reg_alloc, u32 through, u32 guard, bool store_guard, A32::Coprocessor::Callback callback, IR::Inst* inst = nullptr, std::optional<Argument::copyable_reference> arg0 = {}, std::optional<Argument::copyable_reference> arg1 = {}) {
    reg_alloc.HostCall(inst, {}, arg0, arg1);

    if (callback.user_arg) {
        code.mov(code.ABI_PARAM1, reinterpret_cast<u64>(*callback.user_arg));
    }

    if (through) code.mov(dword[r15 + offsetof(A32JitState, frond_cycles_in_block)], through);
    if (through && store_guard) code.mov(dword[r15 + offsetof(A32JitState, frond_block_guard)], guard);
    code.CallFunction(callback.function);
    if (through) code.mov(dword[r15 + offsetof(A32JitState, frond_cycles_in_block)], 0);
}

void A32EmitX64::EmitA32CoprocInternalOperation(A32EmitContext& ctx, IR::Inst* inst) {
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc1 = static_cast<unsigned>(coproc_info[2]);
    const auto CRd = static_cast<A32::CoprocReg>(coproc_info[3]);
    const auto CRn = static_cast<A32::CoprocReg>(coproc_info[4]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[5]);
    const auto opc2 = static_cast<unsigned>(coproc_info[6]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileInternalOperation(two, opc1, CRd, CRn, CRm, opc2);
    if (!action) {
        EmitCoprocessorException();
        return;
    }

    CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *action);
}

void A32EmitX64::EmitA32CoprocSendOneWord(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc1 = static_cast<unsigned>(coproc_info[2]);
    const auto CRn = static_cast<A32::CoprocReg>(coproc_info[3]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[4]);
    const auto opc2 = static_cast<unsigned>(coproc_info[5]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileSendOneWord(two, opc1, CRn, CRm, opc2);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *cb, nullptr, args[1]);
        return;
    }

    if (const auto destination_ptr = std::get_if<u32*>(&action)) {
        const Xbyak::Reg32 reg_word = ctx.reg_alloc.UseGpr(args[1]).cvt32();
        const Xbyak::Reg64 reg_destination_addr = ctx.reg_alloc.ScratchGpr();

        code.mov(reg_destination_addr, reinterpret_cast<u64>(*destination_ptr));
        code.mov(code.dword[reg_destination_addr], reg_word);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocSendTwoWords(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc = static_cast<unsigned>(coproc_info[2]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[3]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileSendTwoWords(two, opc, CRm);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *cb, nullptr, args[1], args[2]);
        return;
    }

    if (const auto destination_ptrs = std::get_if<std::array<u32*, 2>>(&action)) {
        const Xbyak::Reg32 reg_word1 = ctx.reg_alloc.UseGpr(args[1]).cvt32();
        const Xbyak::Reg32 reg_word2 = ctx.reg_alloc.UseGpr(args[2]).cvt32();
        const Xbyak::Reg64 reg_destination_addr = ctx.reg_alloc.ScratchGpr();

        code.mov(reg_destination_addr, reinterpret_cast<u64>((*destination_ptrs)[0]));
        code.mov(code.dword[reg_destination_addr], reg_word1);
        code.mov(reg_destination_addr, reinterpret_cast<u64>((*destination_ptrs)[1]));
        code.mov(code.dword[reg_destination_addr], reg_word2);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocGetOneWord(A32EmitContext& ctx, IR::Inst* inst) {
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();

    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const auto opc1 = static_cast<unsigned>(coproc_info[2]);
    const auto CRn = static_cast<A32::CoprocReg>(coproc_info[3]);
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[4]);
    const auto opc2 = static_cast<unsigned>(coproc_info[5]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileGetOneWord(two, opc1, CRn, CRm, opc2);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *cb, inst);
        return;
    }

    if (const auto source_ptr = std::get_if<u32*>(&action)) {
        const Xbyak::Reg32 reg_word = ctx.reg_alloc.ScratchGpr().cvt32();
        const Xbyak::Reg64 reg_source_addr = ctx.reg_alloc.ScratchGpr();

        code.mov(reg_source_addr, reinterpret_cast<u64>(*source_ptr));
        code.mov(reg_word, code.dword[reg_source_addr]);

        ctx.reg_alloc.DefineValue(inst, reg_word);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocGetTwoWords(A32EmitContext& ctx, IR::Inst* inst) {
    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const unsigned opc = coproc_info[2];
    const auto CRm = static_cast<A32::CoprocReg>(coproc_info[3]);

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    auto action = coproc->CompileGetTwoWords(two, opc, CRm);

    if (std::holds_alternative<std::monostate>(action)) {
        EmitCoprocessorException();
        return;
    }

    if (const auto cb = std::get_if<A32::Coprocessor::Callback>(&action)) {
        CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *cb, inst);
        return;
    }

    if (const auto source_ptrs = std::get_if<std::array<u32*, 2>>(&action)) {
        const Xbyak::Reg64 reg_result = ctx.reg_alloc.ScratchGpr();
        const Xbyak::Reg64 reg_destination_addr = ctx.reg_alloc.ScratchGpr();
        const Xbyak::Reg64 reg_tmp = ctx.reg_alloc.ScratchGpr();

        code.mov(reg_destination_addr, reinterpret_cast<u64>((*source_ptrs)[1]));
        code.mov(reg_result.cvt32(), code.dword[reg_destination_addr]);
        code.shl(reg_result, 32);
        code.mov(reg_destination_addr, reinterpret_cast<u64>((*source_ptrs)[0]));
        code.mov(reg_tmp.cvt32(), code.dword[reg_destination_addr]);
        code.or_(reg_result, reg_tmp);

        ctx.reg_alloc.DefineValue(inst, reg_result);

        return;
    }

    UNREACHABLE();
}

void A32EmitX64::EmitA32CoprocLoadWords(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const bool long_transfer = coproc_info[2] != 0;
    const auto CRd = static_cast<A32::CoprocReg>(coproc_info[3]);
    const bool has_option = coproc_info[4] != 0;

    std::optional<u8> option = std::nullopt;
    if (has_option) {
        option = coproc_info[5];
    }

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileLoadWords(two, long_transfer, CRd, option);
    if (!action) {
        EmitCoprocessorException();
        return;
    }

    CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *action, nullptr, args[1]);
    EmitCheckCoprocessorAbort(ctx, inst);
}

void A32EmitX64::EmitA32CoprocStoreWords(A32EmitContext& ctx, IR::Inst* inst) {
    auto args = ctx.reg_alloc.GetArgumentInfo(inst);

    const auto coproc_info = inst->GetArg(0).GetCoprocInfo();
    const size_t coproc_num = coproc_info[0];
    const bool two = coproc_info[1] != 0;
    const bool long_transfer = coproc_info[2] != 0;
    const auto CRd = static_cast<A32::CoprocReg>(coproc_info[3]);
    const bool has_option = coproc_info[4] != 0;

    std::optional<u8> option = std::nullopt;
    if (has_option) {
        option = coproc_info[5];
    }

    std::shared_ptr<A32::Coprocessor> coproc = conf.coprocessors[coproc_num];
    if (!coproc) {
        EmitCoprocessorException();
        return;
    }

    const auto action = coproc->CompileStoreWords(two, long_transfer, CRd, option);
    if (!action) {
        EmitCoprocessorException();
        return;
    }

    CallCoprocCallback(code, ctx.reg_alloc, FrondCoprocThrough(ctx, conf, inst), ctx.frond_guard, conf.FrondDeadlineChecks(), *action, nullptr, args[1]);
    EmitCheckCoprocessorAbort(ctx, inst);
}

std::string A32EmitX64::LocationDescriptorToFriendlyName(const IR::LocationDescriptor& ir_descriptor) const {
    const A32::LocationDescriptor descriptor{ir_descriptor};
    return fmt::format("a32_{}{:08X}_{}_fpcr{:08X}",
                       descriptor.TFlag() ? "t" : "a",
                       descriptor.PC(),
                       descriptor.EFlag() ? "be" : "le",
                       descriptor.FPSCR().Value());
}

void A32EmitX64::EmitTerminalImpl(IR::Term::Interpret terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    ASSERT_MSG(A32::LocationDescriptor{terminal.next}.TFlag() == A32::LocationDescriptor{initial_location}.TFlag(), "Unimplemented");
    ASSERT_MSG(A32::LocationDescriptor{terminal.next}.EFlag() == A32::LocationDescriptor{initial_location}.EFlag(), "Unimplemented");
    ASSERT_MSG(terminal.num_instructions == 1, "Unimplemented");

    code.mov(code.ABI_PARAM2.cvt32(), A32::LocationDescriptor{terminal.next}.PC());
    code.mov(code.ABI_PARAM3.cvt32(), 1);
    code.mov(MJitStateReg(A32::Reg::PC), code.ABI_PARAM2.cvt32());
    code.SwitchMxcsrOnExit();
    Devirtualize<&A32::UserCallbacks::InterpreterFallback>(conf.callbacks).EmitCall(code);
    if (line_miss && !is_single_step && !A32::LocationDescriptor{terminal.next}.TFlag() &&
        conf.enable_cycle_counting && conf.FrondDeadlineChecks()) {
        const auto next = A32::LocationDescriptor{terminal.next}.AdvancePC(4);
        Xbyak::Label dispatch;
        code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
        code.jne(dispatch, code.T_NEAR);
        code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
        code.jle(dispatch, code.T_NEAR);
        code.cmp(MJitStateReg(A32::Reg::PC), next.PC());
        code.jne(dispatch, code.T_NEAR);
        code.cmp(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], u32(next.UniqueHash() >> 32));
        code.jne(dispatch, code.T_NEAR);
        code.SwitchMxcsrOnEntry();
        EmitTerminalImpl(IR::Term::LinkBlock{next}, initial_location, false);
        code.L(dispatch);
    }
    code.ReturnFromRunCode(true);
}

void A32EmitX64::EmitTerminalImpl(IR::Term::ReturnToDispatch, IR::LocationDescriptor, bool) {
    if (conf.frond_translate) {
        code.ForceReturnFromRunCode();
    } else {
        code.ReturnFromRunCode();
    }
}

void A32EmitX64::EmitSetUpperLocationDescriptor(IR::LocationDescriptor new_location, IR::LocationDescriptor old_location) {
    auto get_upper = [](const IR::LocationDescriptor& desc) -> u32 {
        return static_cast<u32>(A32::LocationDescriptor{desc}.SetSingleStepping(false).UniqueHash() >> 32);
    };

    const u32 old_upper = get_upper(old_location);
    const u32 new_upper = [&] {
        const u32 mask = ~u32(conf.always_little_endian ? 0x2 : 0);
        return get_upper(new_location) & mask;
    }();

    if (old_upper != new_upper) {
        code.mov(dword[r15 + offsetof(A32JitState, upper_location_descriptor)], new_upper);
    }
}

// Frond: a link target as its block is kept (UserConfig::frond_shared_from): at or above frond_shared_from under
// the shared tag. Whether a shared block (at initial) links to a lower PC, which goes through the dispatcher.
IR::LocationDescriptor A32EmitX64::FrondLinkKey(IR::LocationDescriptor next) const {
    const A32::LocationDescriptor a{next};
    if (!conf.FrondShared(a.PC())) {
        return next;
    }
    const u64 mask = u64(conf.frond_tag_mask) << 32;
    return IR::LocationDescriptor{(next.Value() & ~mask) | (u64(conf.frond_shared_tag) << 32)};
}

bool A32EmitX64::FrondLinkDown(IR::LocationDescriptor next, IR::LocationDescriptor initial) const {
    return conf.FrondShared(A32::LocationDescriptor{initial}.PC()) && !conf.FrondShared(A32::LocationDescriptor{next}.PC());
}

void A32EmitX64::EmitTerminalImpl(IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    const bool down = FrondLinkDown(terminal.next, initial_location);
    terminal.next = FrondLinkKey(terminal.next);
    EmitSetUpperLocationDescriptor(terminal.next, initial_location);

    if (!conf.HasOptimization(OptimizationFlag::BlockLinking) || is_single_step || down) {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
        code.ReturnFromRunCode();
        return;
    }

    Xbyak::Label no_link;
    if (conf.enable_cycle_counting && conf.FrondDeadlineChecks()) {
        // Frond: the next block checks the cycles left at its start.
        if (conf.check_halt_on_link) {
            code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
            code.jne(no_link, code.T_NEAR);
        }
        patch_information[terminal.next].jmp.push_back(code.getCurr());
        if (const auto next_bb = GetBasicBlock(terminal.next)) {
            EmitPatchJmp(terminal.next, next_bb->entrypoint);
        } else {
            EmitPatchJmp(terminal.next);
        }
    } else if (conf.enable_cycle_counting) {
        // Frond: a halt requested by a callback ends the run at the next linked branch.
        if (conf.check_halt_on_link) {
            code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
            code.jne(no_link, code.T_NEAR);
        }
        code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);

        patch_information[terminal.next].jg.push_back(code.getCurr());
        if (const auto next_bb = GetBasicBlock(terminal.next)) {
            EmitPatchJg(terminal.next, next_bb->entrypoint);
        } else {
            EmitPatchJg(terminal.next);
        }
    } else {
        code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);

        patch_information[terminal.next].jz.push_back(code.getCurr());
        if (const auto next_bb = GetBasicBlock(terminal.next)) {
            EmitPatchJz(terminal.next, next_bb->entrypoint);
        } else {
            EmitPatchJz(terminal.next);
        }
    }

    if (line_miss && !conf.check_halt_on_link && conf.enable_cycle_counting && conf.FrondDeadlineChecks()) return;
    code.L(no_link);
    code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
    PushRSBHelper(rax, rbx, terminal.next);
    code.ForceReturnFromRunCode();
}

void A32EmitX64::EmitTerminalImpl(IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    const bool down = FrondLinkDown(terminal.next, initial_location);
    terminal.next = FrondLinkKey(terminal.next);
    EmitSetUpperLocationDescriptor(terminal.next, initial_location);

    if (!conf.HasOptimization(OptimizationFlag::BlockLinking) || is_single_step || down) {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
        code.ReturnFromRunCode();
        return;
    }

    // Frond: with max_unchecked_instructions this link checks the cycles left too (not the
    // halt flag, as before), and leaves through the dispatcher once they run out.
    if (conf.max_unchecked_instructions && conf.enable_cycle_counting && !conf.FrondDeadlineChecks()) {
        code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
        patch_information[terminal.next].jg.push_back(code.getCurr());
        if (const auto next_bb = GetBasicBlock(terminal.next)) {
            EmitPatchJg(terminal.next, next_bb->entrypoint);
        } else {
            EmitPatchJg(terminal.next);
        }
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{terminal.next}.PC());
        code.ReturnFromRunCode();
        return;
    }

    patch_information[terminal.next].jmp.push_back(code.getCurr());
    if (const auto next_bb = GetBasicBlock(terminal.next)) {
        EmitPatchJmp(terminal.next, next_bb->entrypoint);
    } else {
        EmitPatchJmp(terminal.next);
    }
}

// Frond: indirect branches go back to the dispatcher (which returns) once the cycles
// run out or a halt is requested, so loops through them can't run forever.
void A32EmitX64::EmitFrondIndirectCheck() {
    if (!conf.check_halt_on_link || !conf.enable_cycle_counting) {
        return;
    }
    code.cmp(qword[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, cycles_remaining)], 0);
    code.jle(code.GetReturnFromRunCodeAddress());
    code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
    code.jne(code.GetReturnFromRunCodeAddress());
}

void A32EmitX64::EmitTerminalImpl(IR::Term::PopRSBHint, IR::LocationDescriptor, bool is_single_step) {
    if (!conf.HasOptimization(OptimizationFlag::ReturnStackBuffer) || is_single_step) {
        code.ReturnFromRunCode();
        return;
    }

    EmitFrondIndirectCheck();
    code.jmp(terminal_handler_pop_rsb_hint);
}

void A32EmitX64::EmitTerminalImpl(IR::Term::FastDispatchHint, IR::LocationDescriptor, bool is_single_step) {
    if (!conf.HasOptimization(OptimizationFlag::FastDispatch) || is_single_step) {
        code.ReturnFromRunCode();
        return;
    }

    EmitFrondIndirectCheck();
    code.jmp(terminal_handler_fast_dispatch_hint);
}

void A32EmitX64::EmitTerminalImpl(IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    Xbyak::Label pass = EmitCond(terminal.if_);
    EmitTerminal(terminal.else_, initial_location, is_single_step);
    code.L(pass);
    EmitTerminal(terminal.then_, initial_location, is_single_step);
}

void A32EmitX64::EmitTerminalImpl(IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    Xbyak::Label fail;
    code.cmp(code.byte[rsp + ABI_SHADOW_SPACE + offsetof(StackLayout, check_bit)], u8(0));
    code.jz(fail);
    EmitTerminal(terminal.then_, initial_location, is_single_step);
    code.L(fail);
    EmitTerminal(terminal.else_, initial_location, is_single_step);
}

void A32EmitX64::EmitTerminalImpl(IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) {
    code.cmp(dword[r15 + offsetof(A32JitState, halt_reason)], 0);
    code.jne(code.GetForceReturnFromRunCodeAddress());
    EmitTerminal(terminal.else_, initial_location, is_single_step);
}

void A32EmitX64::EmitPatchJg(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (target_code_ptr) {
        code.jg(target_code_ptr);
    } else {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jg(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 14);
}

void A32EmitX64::EmitPatchJz(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (target_code_ptr) {
        code.jz(target_code_ptr);
    } else {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jz(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 14);
}

void A32EmitX64::EmitPatchJmp(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr) {
    const CodePtr patch_location = code.getCurr();
    if (target_code_ptr) {
        code.jmp(target_code_ptr);
    } else {
        code.mov(MJitStateReg(A32::Reg::PC), A32::LocationDescriptor{target_desc}.PC());
        code.jmp(code.GetReturnFromRunCodeAddress());
    }
    code.EnsurePatchLocationSize(patch_location, 13);
}

void A32EmitX64::EmitPatchMovRcx(CodePtr target_code_ptr) {
    if (!target_code_ptr) {
        target_code_ptr = code.GetReturnFromRunCodeAddress();
    }
    const CodePtr patch_location = code.getCurr();
    code.mov(code.rcx, reinterpret_cast<u64>(target_code_ptr));
    code.EnsurePatchLocationSize(patch_location, 10);
}

void A32EmitX64::Unpatch(const IR::LocationDescriptor& location) {
    EmitX64::Unpatch(location);
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        code.DisableWriting();
        (*fast_dispatch_table_lookup)(location.Value()) = {};
        code.EnableWriting();
    }
}

}  // namespace Dynarmic::Backend::X64
