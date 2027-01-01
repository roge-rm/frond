/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include "dynarmic/backend/arm64/a32_address_space.h"

#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/backend/arm64/abi.h"
#include "dynarmic/backend/arm64/devirtualize.h"
#include "dynarmic/backend/arm64/emit_arm64.h"
#include "dynarmic/backend/arm64/stack_layout.h"
#if defined(__linux__)
#include "dynarmic/backend/frond_learn.h"
#endif
#include "dynarmic/backend/frond_loop.h"
#include "dynarmic/common/cast_util.h"
#include "dynarmic/common/fp/fpcr.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/ir/opt/passes.h"

namespace Dynarmic::Backend::Arm64 {

template<auto mfp, typename T>
static void* EmitCallTrampoline(oaknut::CodeGenerator& code, T* this_) {
    using namespace oaknut::util;

    const auto info = Devirtualize<mfp>(this_);

    oaknut::Label l_addr, l_this;

    void* target = code.xptr<void*>();
    code.LDR(X0, l_this);
    code.LDR(Xscratch0, l_addr);
    code.BR(Xscratch0);

    code.align(8);
    code.l(l_this);
    code.dx(info.this_ptr);
    code.l(l_addr);
    code.dx(info.fn_ptr);

    return target;
}

// Frond: a memory read or write callback, which first stores the cycles left (Xticks) in *ticks
// for Jit::TicksRemainingNow and takes them back after, less the charges Jit::FrondChargeTicks took.
template<auto mfp, typename T>
static void* EmitReadCallTrampoline(oaknut::CodeGenerator& code, T* this_, s64* ticks) {
    using namespace oaknut::util;

    const auto info = Devirtualize<mfp>(this_);

    oaknut::Label l_addr, l_this, l_ticks;

    void* target = code.xptr<void*>();
    code.STR(X30, SP, PRE_INDEXED, -16);
    code.LDR(Xscratch0, l_ticks);
    code.STR(Xticks, Xscratch0);
    code.LDR(X0, l_this);
    code.LDR(Xscratch0, l_addr);
    code.BLR(Xscratch0);
    code.LDR(Xscratch0, l_ticks);
    code.LDR(Xticks, Xscratch0);
    code.LDR(X30, SP, POST_INDEXED, 16);
    code.RET();

    code.align(8);
    code.l(l_this);
    code.dx(info.this_ptr);
    code.l(l_addr);
    code.dx(info.fn_ptr);
    code.l(l_ticks);
    code.dx(mcl::bit_cast<u64>(ticks));

    return target;
}

template<typename R, typename C, typename... Args>
static R CallbackResult(R (C::*)(Args...));

template<auto mfp, typename T>
static void* EmitWrappedReadCallTrampoline(oaknut::CodeGenerator& code, T* this_, s64* ticks, u64 save_regs = ABI_CALLER_SAVE) {
    using namespace oaknut::util;

    const auto info = Devirtualize<mfp>(this_);

    oaknut::Label l_addr, l_this, l_ticks;

    save_regs &= ~ToRegList(Xscratch0);

    void* target = code.xptr<void*>();
    ABI_PushRegisters(code, save_regs, 0);
    // Frond: X2 is saved above and not an argument here.
    code.LDR(X2, l_ticks);
    code.STR(Xticks, X2);
    code.LDR(X0, l_this);
    code.MOV(X1, Xscratch0);
    code.LDR(Xscratch0, l_addr);
    code.BLR(Xscratch0);
    // Frond: the callback can leave anything above its return type, and the block takes the value as zero-extended.
    constexpr size_t result_size = sizeof(decltype(CallbackResult(mfp)));
    if constexpr (result_size == 1) {
        code.UXTB(Wscratch0, W0);
    } else if constexpr (result_size == 2) {
        code.UXTH(Wscratch0, W0);
    } else if constexpr (result_size == 4) {
        code.MOV(Wscratch0, W0);
    } else {
        code.MOV(Xscratch0, X0);
    }
    code.LDR(X2, l_ticks);
    code.LDR(Xticks, X2);
    ABI_PopRegisters(code, save_regs, 0);
    code.RET();

    code.align(8);
    code.l(l_this);
    code.dx(info.this_ptr);
    code.l(l_addr);
    code.dx(info.fn_ptr);
    code.l(l_ticks);
    code.dx(mcl::bit_cast<u64>(ticks));

    return target;
}

template<auto callback, typename T>
static void* EmitExclusiveReadCallTrampoline(oaknut::CodeGenerator& code, const A32::UserConfig& conf) {
    using namespace oaknut::util;

    oaknut::Label l_addr, l_this;

    auto fn = [](const A32::UserConfig& conf, A32::VAddr vaddr) -> T {
        return conf.global_monitor->ReadAndMark<T>(conf.processor_id, vaddr, [&]() -> T {
            return (conf.callbacks->*callback)(vaddr);
        });
    };

    void* target = code.xptr<void*>();
    code.LDR(X0, l_this);
    code.LDR(Xscratch0, l_addr);
    code.BR(Xscratch0);

    code.align(8);
    code.l(l_this);
    code.dx(mcl::bit_cast<u64>(&conf));
    code.l(l_addr);
    code.dx(mcl::bit_cast<u64>(Common::FptrCast(fn)));

    return target;
}

// Frond: with A32::UserConfig::frond_write_words (split page tables, no fastmem), an aligned store of bitsize
// bits at most 32 to a page whose word mask is set and has the store's word clear is made to the read table's
// host page and returns; anything else goes on to the callback with every register as it was. Returns its size,
// padded to 16 bytes with BRK before the slow path's LDP so the rest of the prelude lies as it would without it.
static size_t EmitFrondWriteWords(oaknut::CodeGenerator& code, const A32::UserConfig* conf, size_t bitsize) {
    using namespace oaknut::util;
    if (!conf || !conf->frond_write_words || !conf->frond_read_page_table || !conf->frond_write_page_table ||
        conf->fastmem_pointer || bitsize > 32) {
        return 0;
    }
    const std::ptrdiff_t begin = code.offset();
    oaknut::Label slow, slow_popped, l_words, start;
    code.B(start);
    code.align(8);
    code.l(l_words);
    code.dx(mcl::bit_cast<u64>(conf->frond_write_words));
    code.l(start);
    if (bitsize > 8) {
        code.TST(Wscratch0, static_cast<u32>(bitsize / 8 - 1));
        code.B(NE, slow_popped);
    }
    code.STP(X0, X1, SP, PRE_INDEXED, -16);
    // X0: the address the tables are kept by, the MVA below 32 MiB with frond_fcse_mva.
    const auto table_address = [&] {
        if (conf->frond_fcse_mva) {
            code.LDR(W0, Xstate, offsetof(A32JitState, frond_fcse_pid));
            code.TST(Wscratch0, 0xfe000000);
            code.CSEL(W0, W0, WZR, EQ);
            code.ORR(W0, W0, Wscratch0);
        } else {
            code.MOV(W0, Wscratch0);
        }
    };
    table_address();
    code.UBFX(X0, X0, 12, 20);
    code.LDR(X1, l_words);
    code.LDR(X1, X1, X0, LSL, 3);
    code.CBZ(X1, slow);
    code.UBFX(X0, Xscratch0, 8, 4);
    code.LDR(X1, X1, X0, LSL, 3);
    code.LSR(X0, Xscratch0, 2);
    code.LSR(X1, X1, X0);
    code.TBNZ(X1, 0, slow);
    table_address();
    code.UBFX(X1, X0, 12, 20);
    code.LDR(X1, Xpagetable, X1, LSL, 3);
    code.CBZ(X1, slow);
    switch (bitsize) {
    case 8:
        code.STRB(Wscratch1, X1, X0);
        break;
    case 16:
        code.STRH(Wscratch1, X1, X0);
        break;
    default:
        code.STR(Wscratch1, X1, X0);
        break;
    }
    code.LDP(X0, X1, SP, POST_INDEXED, 16);
    code.RET();
    // The slow path's LDP is one 4-byte instruction.
    while ((code.offset() - begin + 4) % 16)
        code.BRK(0);
    code.l(slow);
    code.LDP(X0, X1, SP, POST_INDEXED, 16);
    code.l(slow_popped);
    const size_t bytes = static_cast<size_t>(code.offset() - begin);
    ASSERT(bytes % 16 == 0);
    return bytes;
}

template<auto mfp, typename T>
static void* EmitWrappedWriteCallTrampoline(oaknut::CodeGenerator& code, T* this_, s64* ticks,
                                            const A32::UserConfig* frond = nullptr, size_t bitsize = 0,
                                            size_t* frond_bytes = nullptr, u64 save_regs = ABI_CALLER_SAVE) {
    using namespace oaknut::util;

    const auto info = Devirtualize<mfp>(this_);

    oaknut::Label l_addr, l_this, l_ticks;

    void* target = code.xptr<void*>();
    const size_t words_bytes = EmitFrondWriteWords(code, frond, bitsize);
    if (frond_bytes)
        *frond_bytes += words_bytes;
    ABI_PushRegisters(code, save_regs, 0);
    // Frond: Xticks for Jit::TicksRemainingNow, through X0 before it takes this.
    code.LDR(X0, l_ticks);
    code.STR(Xticks, X0);
    code.LDR(X0, l_this);
    code.MOV(X1, Xscratch0);
    code.MOV(X2, Xscratch1);
    code.LDR(Xscratch0, l_addr);
    code.BLR(Xscratch0);
    code.LDR(X0, l_ticks);
    code.LDR(Xticks, X0);
    ABI_PopRegisters(code, save_regs, 0);
    code.RET();

    code.align(8);
    code.l(l_this);
    code.dx(info.this_ptr);
    code.l(l_addr);
    code.dx(info.fn_ptr);
    code.l(l_ticks);
    code.dx(mcl::bit_cast<u64>(ticks));

    return target;
}

template<auto callback, typename T>
static void* EmitExclusiveWriteCallTrampoline(oaknut::CodeGenerator& code, const A32::UserConfig& conf) {
    using namespace oaknut::util;

    oaknut::Label l_addr, l_this;

    auto fn = [](const A32::UserConfig& conf, A32::VAddr vaddr, T value) -> u32 {
        return conf.global_monitor->DoExclusiveOperation<T>(conf.processor_id, vaddr,
                                                            [&](T expected) -> bool {
                                                                return (conf.callbacks->*callback)(vaddr, value, expected);
                                                            })
                 ? 0
                 : 1;
    };

    void* target = code.xptr<void*>();
    code.LDR(X0, l_this);
    code.LDR(Xscratch0, l_addr);
    code.BR(Xscratch0);

    code.align(8);
    code.l(l_this);
    code.dx(mcl::bit_cast<u64>(&conf));
    code.l(l_addr);
    code.dx(mcl::bit_cast<u64>(Common::FptrCast(fn)));

    return target;
}

A32AddressSpace::A32AddressSpace(const A32::UserConfig& conf)
        : AddressSpace(conf.code_cache_size, conf.fastmem_pointer.has_value(), conf.frond_cost_hint || conf.frond_write_words ? conf.code_cache_size / 2 : 0)
        , conf(conf) {
    block_entries = decltype(block_entries)(0, IR::BlockKeyHash{conf.frond_mixed_block_keys});
    EmitPrelude();
    code_space_remaining.store(GetRemainingSize(), std::memory_order_relaxed);
}

A32AddressSpace::~A32AddressSpace() {
    CompileThread::Reset(compile_thread);  // stops the worker before the code space goes
}

IR::Block A32AddressSpace::GenerateIR(IR::LocationDescriptor descriptor) const {
    return GenerateIR(descriptor, conf.callbacks);
}

IR::Block A32AddressSpace::GenerateIR(IR::LocationDescriptor descriptor, A32::TranslateCallbacks* tcb) const {
    A32::TranslationOptions options{conf.arch_version, conf.define_unpredictable_behaviour, conf.hook_hint_instructions, conf.psr_coprocessor, conf.max_unchecked_instructions, conf.coprocessor_unscaled_offsets, conf.psr_inline_interrupt_mask, conf.no_q_flag, conf.iwmmxt_multiply_accumulate};
    options.frond_deadline_checks = conf.FrondDeadlineChecks();
    options.psr_immediate_callback = conf.psr_immediate_callback;
    options.be32_word_invariant = conf.be32_word_invariant;
    options.frond_memory_runs = conf.frond_memory_runs;
    options.frond_subcc = conf.frond_subcc;
    options.frond_fetch_lines = conf.frond_late_log && conf.frond_late_fetch_lines;
    u32 head = 0;
    A32::LoopTrace trace;
    if (A32::TraceLoop(conf, options, A32::LocationDescriptor{descriptor})) options.loop_trace = &trace;
    if (conf.frond_learn_calls) options.frond_plain_head = &head;
    IR::Block ir_block = conf.frond_translate
            ? conf.frond_translate(descriptor, conf.callbacks)
            : A32::Translate(A32::LocationDescriptor{descriptor}, tcb, options);
    if (trace.size) ir_block.frond_loop = A32::MatchLoop(trace, ir_block, tcb, conf);
    ir_block.frond_learn_call = head == 0xe1a0c00d;  // MOV ip, sp

    Optimization::PolyfillPass(ir_block, {});
    Optimization::NamingPass(ir_block);
    if (conf.HasOptimization(OptimizationFlag::GetSetElimination)) {
        Optimization::A32GetSetElimination(ir_block, {.convert_nzc_to_nz = true, .memory_barriers = conf.check_halt_on_memory_access});
        Optimization::DeadCodeElimination(ir_block);
    }
    if (conf.HasOptimization(OptimizationFlag::ConstProp)) {
        Optimization::A32ConstantMemoryReads(ir_block, conf.callbacks);
        Optimization::ConstantPropagation(ir_block);
        Optimization::DeadCodeElimination(ir_block);
    }
    Optimization::IdentityRemovalPass(ir_block);
#ifndef NDEBUG
    Optimization::VerificationPass(ir_block);
#endif

    return ir_block;
}

#if defined(__linux__)
void* A32AddressSpace::NewLearnedSite(u32 pc, u32 fpscr) {
    if (learned_sites.size() >= 4096 || !conf.frond_read_page_table || !conf.frond_write_page_table ||
        !FrondCall::Site::Supported(conf)) return nullptr;
    auto& site = learned_sites.emplace_back(std::make_unique<FrondCall::Site>(
        conf, learned_count, [this](u32 addr) { return HasCodeIn(addr, addr); }, pc, fpscr));
    return site.get();
}

u64 A32AddressSpace::VisitLearnedCall(A32JitState* state, u64 ticks, void* site, const volatile u32* halt) {
    auto& entry = *static_cast<FrondCall::Site*>(site);
    FrondCall::Memory mem{state->regs, state->cpsr_nzcv, state->frond_fcse_pid, state->frond_late_log, halt, ticks, entry.conf};
    const u64 cost = entry.Visit(mem);
    if (cost) state->cpsr_nzcv = mem.flags;
    return cost;
}
#endif

void A32AddressSpace::InvalidateCacheRanges(const boost::icl::interval_set<u32>& ranges) {
    std::lock_guard lock{code_mutex};  // waits for a block the compile thread is emitting
#if defined(__linux__)
    if (learned_count) FrondCall::Invalidate(learned_sites, ranges);
#endif
    const auto descriptors = block_ranges.InvalidateRanges(ranges);
    for (const auto descriptor : descriptors) fastmem_recompiles.erase(descriptor);
    InvalidateBasicBlocks(descriptors);
    if (compile_thread) {
        compile_thread->Invalidated(ranges);
    }
}

void A32AddressSpace::InvalidateFastmemBlocks(const tsl::robin_set<IR::LocationDescriptor>& descriptors) {
    std::lock_guard lock{code_mutex};
    boost::icl::interval_set<u32> ranges;
    for (const auto descriptor : descriptors) {
        if (!Get(descriptor)) continue;  // The guest invalidated it during the run.
        fastmem_recompiles.insert(descriptor);
        const u32 pc = A32::LocationDescriptor{descriptor}.PC();
        ranges.add(boost::icl::discrete_interval<u32>::closed(pc, pc));
    }
    // Keep the tracked guest code ranges until re-emission or guest invalidation.
    InvalidateBasicBlocks(descriptors);
    if (compile_thread && !ranges.empty()) compile_thread->Invalidated(ranges);
}

bool A32AddressSpace::HasCodeIn(u32 first, u32 last) {
    std::lock_guard lock{code_mutex};
    return block_ranges.Overlaps(boost::icl::discrete_interval<u32>::closed(first, last));
}

void A32AddressSpace::CodeWords(u32 page_base, u64* words) {
    std::lock_guard lock{code_mutex};
    block_ranges.Words(page_base, words);
}

void A32AddressSpace::ClearCacheLocked() {
    std::lock_guard lock{code_mutex};
    ClearCacheHeld();
}

void A32AddressSpace::ClearCacheHeld() {
    ClearCache();
    code_space_remaining.store(GetRemainingSize(), std::memory_order_release);
    block_ranges.ClearCache();
#if defined(__linux__)
    loop_warmups.clear();
    learned_sites.clear();
    learned_count = 0;
#endif
    fastmem_recompiles.clear();
    if (compile_thread) {
        compile_thread->Cleared();
    }
}

void A32AddressSpace::FrondFixTag(A32JitState& context) const {
    if (!conf.frond_shared_from) {
        return;
    }
    const u32 tag = conf.FrondShared(context.regs[15]) ? conf.frond_shared_tag : context.frond_low_tag;
    context.upper_location_descriptor = (context.upper_location_descriptor & ~conf.frond_tag_mask) | tag;
}

// The run entry's lookup: the fast dispatch table, then GetOrEmitIfWanted.
CodePtr A32AddressSpace::GetForRun(IR::LocationDescriptor descriptor) {
    if (fast_dispatch_table) {
        const FastDispatchEntry& slot = FastDispatchSlot(descriptor);
        if (slot.location_descriptor == descriptor.Value()) {
            return slot.code_ptr;
        }
    }
    // A run starting inside a checked block (after it or a deadline tail ended the last run) goes on in it from
    // there when that location has no block of its own. Not kept in the table: a block for it may come later.
    if (conf.frond_compiled_tails && !Get(descriptor)) {
        if (CodePtr resume = Get(A32::LocationDescriptor{descriptor}.SetFrondChecked(true))) {
            return resume;
        }
    }
    const CodePtr entry = GetOrEmitIfWanted(descriptor);
    FillFastDispatch(descriptor, entry);
    return entry;
}

CodePtr A32AddressSpace::GetOrEmitIfWanted(IR::LocationDescriptor descriptor) {
    if (CodePtr block_entry = Get(descriptor)) {
        return block_entry;
    }
    const A32::LocationDescriptor a32_location{descriptor};
    const bool fastmem_recompile = fastmem_recompiles.erase(descriptor) != 0;
    if (!fastmem_recompile && !conf.callbacks->ShouldCompile(a32_location.PC(), a32_location.TFlag())) {
        if (compile_thread && compile_thread->AheadOn()) {
            compile_thread->QueueCold(descriptor, CompiledFn(), SnapshotFn());
        }
        return reinterpret_cast<CodePtr>(prelude_info.return_to_dispatcher);
    }
    if (compile_thread && (!fastmem_recompile || compile_sync)) {
        if (CodePtr entry = CompileOffThread(descriptor)) {
            return entry;
        }
    }
    return GetOrEmitInPlace(descriptor);
}

CodePtr A32AddressSpace::GetOrEmitInPlace(IR::LocationDescriptor descriptor) {
    // Repeated synthetic steps use the guest thread's dispatch table when no worker emits code.
    const bool cachedStep = fast_dispatch_table && !compile_thread && A32::LocationDescriptor{descriptor}.SingleStepping();
    if (cachedStep) {
        const auto& slot = FastDispatchSlot(descriptor);
        if (slot.location_descriptor == descriptor.Value()) return slot.code_ptr;
    }
    std::lock_guard lock{code_mutex};
    // Drop the sites and code ranges before AddressSpace::Emit resets a full cache.
    if ((compile_thread || conf.frond_learn_calls || conf.frond_learn_loops) && GetRemainingSize() < 1024 * 1024) {
        ClearCacheHeld();
    }
    const CodePtr entry = GetOrEmit(descriptor);
    if (cachedStep) FillFastDispatch(descriptor, entry);
    code_space_remaining.store(GetRemainingSize(), std::memory_order_release);
    return entry;
}

void A32AddressSpace::SetCompileThread(A32::Jit::CompileThread mode) {
    CompileThread::Reset(compile_thread);
    compile_sync = mode == A32::Jit::CompileThread::Sync;
    if (mode != A32::Jit::CompileThread::Off) {
        compile_thread = std::make_unique<CompileThread>([this](CompileThread::Job& job) { CompileJob(job); });
    }
}

void A32AddressSpace::SetCompileAhead(unsigned depth) {
    if (compile_thread) {
        compile_thread->SetAhead(depth);
    }
}

// On the guest thread. Queues the blocks job's block goes to, depth from one asked for.
void A32AddressSpace::QueueAhead(const CompileThread::Job& job, unsigned depth) {
    if (!compile_thread->AheadOn()) {
        return;
    }
    compile_thread->QueueAhead(job.targets, depth, CompiledFn(), SnapshotFn());
}

std::function<bool(IR::LocationDescriptor)> A32AddressSpace::CompiledFn() {
    return [this](IR::LocationDescriptor location) { return Get(location) != nullptr; };
}

std::function<std::unique_ptr<A32::CodeSnapshot>(IR::LocationDescriptor)> A32AddressSpace::SnapshotFn() {
    return [this](IR::LocationDescriptor location) {
        const A32::LocationDescriptor a32_location{location};
        return conf.callbacks->SnapshotCodeAhead(a32_location.PC(), a32_location.TFlag(),
                                                   compile_thread->Overflowed(location), a32_location.FPSCR().Value());
    };
}

// On the guest thread, with code_mutex held: installs a block that was emitted already.
void A32AddressSpace::InstallJob(CompileThread::Job& job) {
    Install(job.location, std::move(job.result.info));
    block_ranges.AddRange(block_ranges.CodeRange(job.first_pc, job.last_pc), job.location);
    compile_thread->NoteInstalled();
    if (job.ahead) {
        compile_thread->NoteAheadUsed();
    }
    QueueAhead(job, 1);
}

A32::Jit::CompileStats A32AddressSpace::GetCompileStats() const {
    A32::Jit::CompileStats stats = compile_thread ? compile_thread->GetStats() : A32::Jit::CompileStats{};
    stats.cache_clears = cache_clears;
    return stats;
}

// On the guest thread. Queues the block and returns the dispatcher (the callbacks halt the
// run), or in sync mode compiles it (or waits for it) and returns it. Null leaves it to be
// compiled in place.
CodePtr A32AddressSpace::CompileOffThread(IR::LocationDescriptor descriptor) {
    const A32::LocationDescriptor a32_location{descriptor};
    const u32 pc = a32_location.PC();
    const bool thumb = a32_location.TFlag();
    if (auto job = compile_thread->TakeReady(descriptor)) {
        std::lock_guard lock{code_mutex};
        if (conf.callbacks->CodeUnchanged(*job->snapshot)) {
            const CodePtr entry = job->result.info.entry_point;
            InstallJob(*job);
            return entry;
        }
        compile_thread->NoteStale();
    }
    if (compile_thread->IsPending(descriptor)) {
        compile_thread->Want(descriptor);
        if (!compile_sync) {
            conf.callbacks->CompileQueued(pc, thumb);
            return reinterpret_cast<CodePtr>(prelude_info.return_to_dispatcher);
        }
        // Sync, with an ahead job for it in flight.
        compile_thread->WaitIdle();
        InstallCompiled(true);
        if (CodePtr entry = Get(descriptor)) {
            return entry;
        }
    }
    if (code_space_remaining.load(std::memory_order_acquire) < 1024 * 1024) {
        std::lock_guard lock{code_mutex};
        if (GetRemainingSize() < 1024 * 1024) {
            ClearCacheHeld();
        }
    }
    for (bool whole = compile_thread->Overflowed(descriptor);; whole = true) {
        auto snapshot = conf.callbacks->SnapshotCode(pc, thumb, whole);
        if (!snapshot) {
            return nullptr;
        }
        if (compile_sync && !compile_thread->AheadOn()) {
            compile_thread->CompileHere(descriptor, std::move(snapshot));
        } else {
            compile_thread->Push(descriptor, std::move(snapshot));
            if (!compile_sync) {
                conf.callbacks->CompileQueued(pc, thumb);
                return reinterpret_cast<CodePtr>(prelude_info.return_to_dispatcher);
            }
            compile_thread->WaitIdle();
        }
        InstallCompiled(true);
        if (CodePtr entry = Get(descriptor)) {
            return entry;
        }
        if (whole || !compile_thread->Overflowed(descriptor)) {
            return nullptr;
        }
    }
}

// On the worker, or on the guest thread in sync mode (CompileHere).
void A32AddressSpace::CompileJob(CompileThread::Job& job) {
#ifdef __ANDROID__
    if (conf.fastmem_pointer) ExceptionHandler::PrepareThreadSignalStack();
#endif
    IR::Block ir_block = GenerateIR(job.location, job.snapshot.get());
    if (job.snapshot->overflow) {
        job.status = CompileThread::Status::Overflow;
        return;
    }
    const A32::LocationDescriptor descriptor{ir_block.Location()};
    const A32::LocationDescriptor end_location{ir_block.EndLocation()};
    Common::FrondBlockTargets(ir_block, job.targets);
    // The guest thread holds code_mutex for short installs. Trying a few times before sleeping on it saves
    // the guest thread a futex wake when it unlocks.
    std::unique_lock lock{code_mutex, std::defer_lock};
    for (int i = 0; i < 64 && !lock.try_lock(); i++) {
        std::this_thread::yield();
    }
    if (!lock.owns_lock()) {
        lock.lock();
    }
    if (job.epoch != compile_thread->Epoch()) {
        job.status = CompileThread::Status::Cancelled;
        return;
    }
    if (job.ahead && GetRemainingSize() < conf.code_cache_size / 4) {
        job.status = CompileThread::Status::Skipped;
        compile_thread->NoteHighWater();
        return;
    }
    if (GetRemainingSize() < 256 * 1024) {
        job.status = CompileThread::Status::NoSpace;
        return;
    }
    // The loop depends on the following branch, even when it starts a separate block.
    const u32 branch_bytes = ir_block.frond_loop.kind != IR::Block::FrondLoop::None ? 4 : 0;
    job.result.info = EmitUnregistered(std::move(ir_block));
    code_space_remaining.store(GetRemainingSize(), std::memory_order_release);
    job.first_pc = descriptor.PC();
    job.last_pc = end_location.PC() + branch_bytes - 1;
    job.status = CompileThread::Status::Done;
}

void A32AddressSpace::InstallCompiled(bool wait) {
    if (!compile_thread || !compile_thread->HasDone()) {
        return;
    }
    std::unique_lock lock{code_mutex, std::defer_lock};
    if (wait) {
        lock.lock();
    } else if (!lock.try_lock()) {
        return;
    }
#ifdef __ANDROID__
    auto& jobs = install_jobs;
    compile_thread->TakeDone(jobs);
#else
    auto jobs = compile_thread->TakeDone();
#endif
    for (auto& job : jobs) {
        if (job->status == CompileThread::Status::NoSpace) {
            ClearCacheHeld();
            continue;
        }
        if (job->status != CompileThread::Status::Done) {
            continue;
        }
        if (job->ahead && !job->wanted) {
            if (!Get(job->location)) {
                if (compile_thread->StillValid(*job)) {
                    QueueAhead(*job, job->depth + 1);
                }
                compile_thread->KeepReady(std::move(job));
            }
            continue;
        }
        if (conf.callbacks->FrondInstallLater(*job->snapshot) && !Get(job->location)) {
            compile_thread->KeepReady(std::move(job));
            continue;
        }
        if (!compile_thread->StillValid(*job) || Get(job->location) || !conf.callbacks->CodeUnchanged(*job->snapshot)) {
            compile_thread->NoteStale();
            continue;
        }
        InstallJob(*job);
    }
#ifdef __ANDROID__
    jobs.clear();
#endif
}

// Frond: the lite cost model's parts of the thunks (A32::UserConfig::frond_cost_lite), as the x64 ones. Both run
// with the hint in X8, the address (MVA with frond_fcse_mva) in W16 and the block's guard in the top half of X17.

// The page's entry in W3, from the table at offset; to fail unless it holds the page. Uses X0 and X1.
static void FrondLitePage(oaknut::CodeGenerator& code, u32 offset, oaknut::Label& fail) {
    using namespace oaknut::util;
    code.UBFX(W0, W16, 12, 10);
    code.MOV(X1, offset);
    code.ADD(X1, X8, X1);
    code.LDR(W3, X1, X0, LSL, 2);
    code.EOR(W1, W3, W16);
    code.LSR(W1, W1, 12);
    code.CBNZ(W1, fail);
}

// In a charged run (runBase real), the charge in the entry's bits 2-11 comes off Xticks when it stays above the
// block's guard, as the callback's charge would leave the run going; to fail otherwise. To free when the entry has
// no charge, to done when it took one. Uses X1, X4, X5 and X6.
static void FrondLiteCharge(oaknut::CodeGenerator& code, oaknut::Label& fail, oaknut::Label& free, oaknut::Label& done) {
    using namespace oaknut::util;
    code.LDR(X4, X8, 12304);
    code.MOV(X1, u64(INT64_MAX / 4));
    code.CMP(X4, X1);
    code.B(GE, fail);
    code.UBFX(W1, W3, 2, 10);
    code.CBZ(W1, free);
    code.SUB(X5, Xticks, X1);
    code.LSR(X6, X17, 32);
    code.CMP(X5, X6);
    code.B(LE, fail);
    code.MOV(Xticks, X5);
    code.B(done);
}

// Looks the address's line up through the way index (set_bits of set, 1024 lines): to found with the line's address in
// X5 + X0 * 4, to missing when it isn't cached, to fail without a state or index. Uses X0-X2, X5-X7 and X9.
static void FrondLiteFind(oaknut::CodeGenerator& code, int set_bits, oaknut::Label& found, oaknut::Label& missing, oaknut::Label& fail) {
    using namespace oaknut::util;
    oaknut::Label scan;
    code.MOV(X1, 40992);
    code.LDR(X5, X8, X1);
    code.CBZ(X5, fail);
    code.MOV(X1, 41000);
    code.LDR(X6, X8, X1);
    code.CBZ(X6, fail);
    code.LSR(W0, W16, 5 + set_bits);
    code.EOR(W0, W0, W16, LSR, 10 + set_bits);
    code.EOR(W0, W0, W16, LSR, 16 + set_bits);
    code.UBFX(W1, W16, 5, set_bits);
    code.UBFIZ(W0, W0, set_bits, 10 - set_bits);
    code.ORR(W0, W0, W1);
    code.LDR(X6, X6, X0, LSL, 3);
    code.LSR(W7, W16, 5);
    code.ORR(W7, W7, 0x80000000);
    code.LSL(W1, W1, 10 - set_bits);
    code.MOV(W9, 0x87ffffff);
    code.l(scan);
    code.CBZ(X6, missing);
    code.RBIT(X0, X6);
    code.CLZ(X0, X0);
    code.ADD(W0, W0, W1);
    code.LDR(W2, X5, X0, LSL, 2);
    code.AND(W2, W2, W9);
    code.CMP(W2, W7);
    code.B(EQ, found);
    code.SUB(X2, X6, 1);
    code.AND(X6, X6, X2);
    code.B(scan);
}

// The store thunk's check that the store's page takes it: mapped writable (frond_write_page_table), or read-only
// with a store word mask (frond_hint_write_words) that has the store's word clear and mapped for loads. To fail
// otherwise. Uses X0, X1 and X6.
static void FrondThunkStoreAllowed(oaknut::CodeGenerator& code, const A32::UserConfig& conf, oaknut::Label& fail) {
    using namespace oaknut::util;
    const bool masks = conf.frond_hint_write_words && conf.frond_read_page_table && !conf.fastmem_pointer;
    oaknut::Label writable;
    code.LSR(W0, W16, 12);
    code.MOV(X1, mcl::bit_cast<u64>(conf.frond_write_page_table));
    code.LDR(X1, X1, X0, LSL, 3);
    if (!masks) {
        code.CBZ(X1, fail);
        return;
    }
    code.CBNZ(X1, writable);
    code.MOV(X1, mcl::bit_cast<u64>(conf.frond_hint_write_words));
    code.LDR(X1, X1, X0, LSL, 3);
    code.CBZ(X1, fail);
    code.UBFX(W6, W16, 8, 4);
    code.LDR(X1, X1, X6, LSL, 3);
    code.LSR(W6, W16, 2);
    code.LSR(X1, X1, X6);
    code.TBNZ(X1, 0, fail);
    code.LDR(X1, Xpagetable, X0, LSL, 3);
    code.CBZ(X1, fail);
    code.l(writable);
}

// Frond: the write buffer store thunk (A32::UserConfig::frond_cost_hint's page, state and index). Called with
// BL from a store whose hint entries missed, with the address in W16 and the block's cycles through the
// store in W17 (its guard in the top half), it runs the XScale write buffer model's store (Frond's cpuPrvBufferedStore) when the store's
// page is noted there, is mapped writable (frond_write_page_table), the run joins (runBase is real, Xticks at
// most budget), the line isn't in the data cache and the store doesn't stall: the store joins an entry or
// takes one, and the join entries follow, as the callback would leave them. Returns W16 0 when it did, 1
// (nothing changed) for the callback to do it. With the lite model it charges the page's charge from Xticks
// instead and marks a cached write-back line's half dirty (as GenFrondStoreThunk on x64). Keeps every register
// but X16, X17 and Xticks.
static void* EmitFrondStoreThunk(oaknut::CodeGenerator& code, const A32::UserConfig& conf) {
    using namespace oaknut::util;
    // With frond_fcse_mva blocks pass it the MVA, by which its page entries and the store table are kept.
    if (!conf.frond_cost_hint || !conf.enable_cycle_counting || !conf.frond_write_page_table) return nullptr;

    void* target = code.xptr<void*>();
    oaknut::Label fail, done, out, buffered, scan, new_entry, no_old, lite, uncached;
    code.STP(X0, X1, SP, PRE_INDEXED, -80);
    code.STP(X2, X3, SP, 16);
    code.STP(X4, X5, SP, 32);
    code.STP(X6, X7, SP, 48);
    code.STP(X8, X9, SP, 64);

    code.MOV(X8, mcl::bit_cast<u64>(conf.frond_cost_hint));
    code.MOV(X1, 41016);
    code.LDR(W1, X8, X1);
    code.CBNZ(W1, lite);
    // The page entry: the page, then policy (bits 0-1) and drain (bits 2-11), in W3.
    code.UBFX(W0, W16, 12, 10);
    code.MOV(X1, 36896);
    code.ADD(X1, X8, X1);
    code.LDR(W3, X1, X0, LSL, 2);
    code.EOR(W1, W3, W16);
    code.LSR(W1, W1, 12);
    code.CBNZ(W1, fail);
    code.AND(W2, W3, 3);
    // Mapped writable, or allowed by a store word mask.
    FrondThunkStoreAllowed(code, conf, fail);
    // now = runBase - cycles left + pending + through, in X4.
    code.LDR(X1, X8, 12312);
    code.CMP(Xticks, X1);
    code.B(GT, fail);
    code.LDR(X4, X8, 12304);
    code.MOV(X1, u64(INT64_MAX / 4));
    code.CMP(X4, X1);
    code.B(GE, fail);
    code.SUB(X4, X4, Xticks);
    code.LDR(X1, X8, 12288);
    code.ADD(X4, X4, X1);
    code.ADD(X4, X4, W17, UXTW);
    // The data cache state in X5.
    code.MOV(X1, 40992);
    code.ADD(X1, X8, X1);
    code.LDR(X5, X1);
    code.CBZ(X5, fail);
    code.CBZ(W2, uncached);
    code.CMP(W2, 1);
    code.B(EQ, buffered);
    // Write-through or write-back: the line mustn't be in the cache (the way index's candidates).
    const int set_bits = conf.frond_cost_set_bits;
    code.MOV(X1, 41000);
    code.ADD(X1, X8, X1);
    code.LDR(X6, X1);
    code.CBZ(X6, fail);
    code.LSR(W0, W16, 5 + set_bits);
    code.EOR(W0, W0, W16, LSR, 10 + set_bits);
    code.EOR(W0, W0, W16, LSR, 16 + set_bits);
    code.UBFX(W1, W16, 5, set_bits);
    code.UBFIZ(W0, W0, set_bits, 10 - set_bits);
    code.ORR(W0, W0, W1);
    code.LDR(X6, X6, X0, LSL, 3);
    code.LSR(W7, W16, 5);
    code.ORR(W7, W7, 0x80000000);
    code.LSL(W1, W1, 10 - set_bits);
    code.MOV(W9, 0x87ffffff);
    code.l(scan);
    code.CBZ(X6, buffered);
    code.RBIT(X0, X6);
    code.CLZ(X0, X0);
    code.ADD(W0, W0, W1);
    code.LDR(W0, X5, X0, LSL, 2);
    code.AND(W0, W0, W9);
    code.CMP(W0, W7);
    code.B(EQ, fail);
    code.SUB(X0, X6, 1);
    code.AND(X6, X6, X0);
    code.B(scan);

    // The write buffer: slot blocks in X0, starts in X1, the latest drain start of the slots holding the
    // block in X6, W9 set if any.
    code.l(buffered);
    code.LSR(W7, W16, 4);
    code.ORR(W7, W7, 0x80000000);
    code.MOV(X0, 4144);
    code.ADD(X0, X5, X0);
    code.MOV(X1, 4176);
    code.ADD(X1, X5, X1);
    // A matching join hint records the latest drain start for this block.
    // Once it has passed, none of the eight slots can still take this store.
    oaknut::Label scan_slots;
    code.UBFX(W2, W16, 4, 11);
    code.MOV(X9, 12320);
    code.ADD(X9, X8, X9);
    code.LDR(W6, X9, X2, LSL, 2);
    code.EOR(W6, W6, W16);
    code.CMP(W6, 15);
    code.B(HI, scan_slots);
    code.MOV(X9, 20512);
    code.ADD(X9, X8, X9);
    code.LDR(X6, X9, X2, LSL, 3);
    code.CMP(X6, X4);
    code.B(LO, new_entry);
    code.l(scan_slots);
    code.MOV(X6, XZR);
    code.MOV(W9, WZR);
    for (int i = 0; i < 8; i++) {
        oaknut::Label next;
        code.LDR(W2, X0, i * 4);
        code.CMP(W2, W7);
        code.B(NE, next);
        code.MOV(W9, 1);
        code.LDR(X2, X1, i * 8);
        code.CMP(X2, X6);
        code.CSEL(X6, X2, X6, HI);
        code.l(next);
    }
    code.CBZ(W9, new_entry);
    code.CMP(X6, X4);
    code.B(LO, new_entry);
    // Joins a slot that hasn't started draining: only the join entry, when it isn't the block's yet.
    code.UBFX(W0, W16, 4, 11);
    code.AND(W2, W16, 0xfffffff0);
    code.MOV(X1, 12320);
    code.ADD(X1, X8, X1);
    code.LDR(W9, X1, X0, LSL, 2);
    code.CMP(W9, W2);
    code.B(EQ, done);
    code.STR(W2, X1, X0, LSL, 2);
    code.MOV(X1, 20512);
    code.ADD(X1, X8, X1);
    code.STR(X6, X1, X0, LSL, 3);
    code.B(done);

    // Takes the next slot, starting when the bus is free; a stall goes to the callback.
    code.l(new_entry);
    code.UBFX(W3, W3, 2, 10);
    code.LDR(W2, X5, 4132);
    code.AND(W2, W2, 7);
    code.LDR(X6, X5, 4136);
    code.CMP(X6, X4);
    code.CSEL(X6, X6, X4, HI);
    code.ADD(X9, X6, X3);
    code.SUB(X17, X9, X4);
    code.CMP(X17, X3, LSL, 3);
    code.B(HI, fail);
    code.LDR(W17, X0, X2, LSL, 2);
    code.LDR(X3, X1, X2, LSL, 3);
    code.STR(X9, X5, 4136);
    code.STR(W7, X0, X2, LSL, 2);
    code.STR(X6, X1, X2, LSL, 3);
    code.ADD(W2, W2, 1);
    code.AND(W2, W2, 7);
    code.STR(W2, X5, 4132);
    code.MOV(X0, 12320);
    code.ADD(X0, X8, X0);
    code.MOV(X1, 20512);
    code.ADD(X1, X8, X1);
    // The slot's old block loses its join entry when that slot was its latest.
    code.CBZ(W17, no_old);
    code.LSL(W17, W17, 4);
    code.UBFX(W2, W17, 4, 11);
    code.LDR(W9, X0, X2, LSL, 2);
    code.CMP(W9, W17);
    code.B(NE, no_old);
    code.LDR(X9, X1, X2, LSL, 3);
    code.CMP(X9, X3);
    code.B(NE, no_old);
    code.ADD(W9, W2, 1);
    code.AND(W9, W9, 2047);
    code.LSL(W9, W9, 4);
    code.STR(W9, X0, X2, LSL, 2);
    code.l(no_old);
    code.UBFX(W2, W16, 4, 11);
    code.AND(W9, W16, 0xfffffff0);
    code.STR(W9, X0, X2, LSL, 2);
    code.STR(X6, X1, X2, LSL, 3);
    code.B(done);

    // An uncached page (policy 0, the store's bus time in W3's bits 2-11): fillStall's charge, start when the bus
    // is free, comes off Xticks when the run goes on past the block's guard, as the callback's Charged would.
    code.l(uncached);
    code.UBFX(W3, W3, 2, 10);
    code.LDR(X6, X5, 4136);
    code.CMP(X6, X4);
    code.CSEL(X6, X6, X4, HI);
    code.ADD(X9, X6, X3);
    code.SUB(X1, X9, X4);
    code.SUB(X2, Xticks, X1);
    code.LSR(X6, X17, 32);
    code.CMP(X2, X6);
    code.B(LE, fail);
    code.STR(X9, X5, 4136);
    code.MOV(Xticks, X2);
    code.B(done);

    // The lite model: the page's charge on an uncached or buffered page; on a write-back page the store's half
    // goes dirty when its line is cached, and nothing else changes either way.
    {
        oaknut::Label free, found;
        code.l(lite);
        FrondLitePage(code, 36896, fail);
        FrondThunkStoreAllowed(code, conf, fail);
        FrondLiteCharge(code, fail, free, done);
        code.l(free);
        code.AND(W2, W3, 3);
        code.CMP(W2, 3);
        code.B(NE, done);
        FrondLiteFind(code, conf.frond_cost_set_bits, found, done, fail);
        code.l(found);
        code.UBFX(W1, W16, 4, 1);
        code.MOV(W6, 1u << 29);
        code.LSL(W6, W6, W1);
        code.LDR(W7, X5, X0, LSL, 2);
        code.ORR(W7, W7, W6);
        code.STR(W7, X5, X0, LSL, 2);
        code.UBFX(W1, W16, 4, 11);
        code.AND(W2, W16, 0xfffffff0);
        code.MOV(X6, 4096);
        code.ADD(X6, X8, X6);
        code.STR(W2, X6, X1, LSL, 2);
    }

    code.l(done);
    // thunkHits
    code.MOV(X1, 41008);
    code.ADD(X1, X8, X1);
    code.LDR(X0, X1);
    code.ADD(X0, X0, 1);
    code.STR(X0, X1);
    code.MOV(W16, WZR);
    code.B(out);
    code.l(fail);
    code.MOV(W16, 1);
    code.l(out);
    code.LDP(X8, X9, SP, 64);
    code.LDP(X6, X7, SP, 48);
    code.LDP(X4, X5, SP, 32);
    code.LDP(X2, X3, SP, 16);
    code.LDP(X0, X1, SP, POST_INDEXED, 80);
    code.RET();
    return target;
}

// Frond: the lite cost model's load thunk (A32::UserConfig::frond_cost_lite), as GenFrondLoadThunk on x64. Called
// with BL from a load whose hint entry missed, with the address in W16 and the block's guard in the top half of
// X17: on a page noted in the load pages and mapped, in a charged run, an uncached or buffered page's charge
// comes off Xticks (FrondLiteCharge), and a cached page's line found through the way index goes into the load
// entries, a hit at no charge. Returns W16 0 when it did, 1 (nothing changed) for the callback to do it: a miss
// fills there. Keeps every register but X16, X17 and Xticks.
static void* EmitFrondLoadThunk(oaknut::CodeGenerator& code, const A32::UserConfig& conf) {
    using namespace oaknut::util;
    if (!conf.frond_cost_hint || !conf.frond_cost_lite || !conf.enable_cycle_counting || !conf.frond_read_page_table || !conf.frond_write_page_table) return nullptr;

    void* target = code.xptr<void*>();
    oaknut::Label fail, done, out, free, cached, found;
    code.STP(X0, X1, SP, PRE_INDEXED, -80);
    code.STP(X2, X3, SP, 16);
    code.STP(X4, X5, SP, 32);
    code.STP(X6, X7, SP, 48);
    code.STP(X8, X9, SP, 64);

    code.MOV(X8, mcl::bit_cast<u64>(conf.frond_cost_hint));
    code.MOV(X1, 41016);
    code.LDR(W1, X8, X1);
    code.CBZ(W1, fail);
    FrondLitePage(code, 41024, fail);
    // Mapped (frond_read_page_table, in Xpagetable).
    code.LSR(W0, W16, 12);
    code.LDR(X1, Xpagetable, X0, LSL, 3);
    code.CBZ(X1, fail);
    code.AND(W2, W3, 3);
    code.CMP(W2, 2);
    code.B(HS, cached);
    FrondLiteCharge(code, fail, free, done);
    code.l(free);
    code.B(done);
    code.l(cached);
    code.LDR(X4, X8, 12304);
    code.MOV(X1, u64(INT64_MAX / 4));
    code.CMP(X4, X1);
    code.B(GE, fail);
    FrondLiteFind(code, conf.frond_cost_set_bits, found, fail, fail);
    code.l(found);
    code.UBFX(W1, W16, 5, 10);
    code.AND(W2, W16, 0xffffffe0);
    code.STR(W2, X8, X1, LSL, 2);

    code.l(done);
    // load thunk hits
    code.MOV(X1, 45120);
    code.ADD(X1, X8, X1);
    code.LDR(X0, X1);
    code.ADD(X0, X0, 1);
    code.STR(X0, X1);
    code.MOV(W16, WZR);
    code.B(out);
    code.l(fail);
    code.MOV(W16, 1);
    code.l(out);
    code.LDP(X8, X9, SP, 64);
    code.LDP(X6, X7, SP, 48);
    code.LDP(X4, X5, SP, 32);
    code.LDP(X2, X3, SP, 16);
    code.LDP(X0, X1, SP, POST_INDEXED, 80);
    code.RET();
    return target;
}

void A32AddressSpace::EmitPrelude() {
    using namespace oaknut::util;

    UnprotectCodeMemory();

    prelude_info.read_memory_8 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryRead8>(code, conf.callbacks, &ticks_now);
    prelude_info.read_memory_16 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryRead16>(code, conf.callbacks, &ticks_now);
    prelude_info.read_memory_32 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryRead32>(code, conf.callbacks, &ticks_now);
    prelude_info.read_memory_64 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryRead64>(code, conf.callbacks, &ticks_now);
    prelude_info.wrapped_read_memory_8 = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead8>(code, conf.callbacks, &ticks_now);
    prelude_info.wrapped_read_memory_16 = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead16>(code, conf.callbacks, &ticks_now);
    prelude_info.wrapped_read_memory_32 = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead32>(code, conf.callbacks, &ticks_now);
    prelude_info.wrapped_read_memory_64 = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead64>(code, conf.callbacks, &ticks_now);
    prelude_info.exclusive_read_memory_8 = EmitExclusiveReadCallTrampoline<&A32::UserCallbacks::MemoryRead8, u8>(code, conf);
    prelude_info.exclusive_read_memory_16 = EmitExclusiveReadCallTrampoline<&A32::UserCallbacks::MemoryRead16, u16>(code, conf);
    prelude_info.exclusive_read_memory_32 = EmitExclusiveReadCallTrampoline<&A32::UserCallbacks::MemoryRead32, u32>(code, conf);
    prelude_info.exclusive_read_memory_64 = EmitExclusiveReadCallTrampoline<&A32::UserCallbacks::MemoryRead64, u64>(code, conf);
    prelude_info.write_memory_8 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryWrite8>(code, conf.callbacks, &ticks_now);
    prelude_info.write_memory_16 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryWrite16>(code, conf.callbacks, &ticks_now);
    prelude_info.write_memory_32 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryWrite32>(code, conf.callbacks, &ticks_now);
    prelude_info.write_memory_64 = EmitReadCallTrampoline<&A32::UserCallbacks::MemoryWrite64>(code, conf.callbacks, &ticks_now);
    prelude_info.wrapped_write_memory_8 = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite8>(code, conf.callbacks, &ticks_now, &conf, 8, &frond_prelude_extra);
    prelude_info.wrapped_write_memory_16 = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite16>(code, conf.callbacks, &ticks_now, &conf, 16, &frond_prelude_extra);
    prelude_info.wrapped_write_memory_32 = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite32>(code, conf.callbacks, &ticks_now, &conf, 32, &frond_prelude_extra);
    prelude_info.wrapped_write_memory_64 = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite64>(code, conf.callbacks, &ticks_now);
    prelude_info.exclusive_write_memory_8 = EmitExclusiveWriteCallTrampoline<&A32::UserCallbacks::MemoryWriteExclusive8, u8>(code, conf);
    prelude_info.exclusive_write_memory_16 = EmitExclusiveWriteCallTrampoline<&A32::UserCallbacks::MemoryWriteExclusive16, u16>(code, conf);
    prelude_info.exclusive_write_memory_32 = EmitExclusiveWriteCallTrampoline<&A32::UserCallbacks::MemoryWriteExclusive32, u32>(code, conf);
    prelude_info.exclusive_write_memory_64 = EmitExclusiveWriteCallTrampoline<&A32::UserCallbacks::MemoryWriteExclusive64, u64>(code, conf);
    prelude_info.call_svc = EmitCallTrampoline<&A32::UserCallbacks::CallSVC>(code, conf.callbacks);
    // Frond: the fallback may charge ticks in the run (the WinCE slot HLE), so Xticks goes through ticks_now.
    prelude_info.interpreter_fallback = EmitReadCallTrampoline<&A32::UserCallbacks::InterpreterFallback>(code, conf.callbacks, &ticks_now);
    prelude_info.frond_page_guard_exit = EmitCallTrampoline<&A32::UserCallbacks::FrondPageGuardExit>(code, conf.callbacks);
    if (conf.frond_instruction_line_guard)
        prelude_info.frond_instruction_line_miss =
            EmitReadCallTrampoline<&A32::UserCallbacks::FrondInstructionLineMiss>(code, conf.callbacks, &ticks_now);
    prelude_info.exception_raised = EmitCallTrampoline<&A32::UserCallbacks::ExceptionRaised>(code, conf.callbacks);
    prelude_info.isb_raised = EmitCallTrampoline<&A32::UserCallbacks::InstructionSynchronizationBarrierRaised>(code, conf.callbacks);
    prelude_info.add_ticks = EmitCallTrampoline<&A32::UserCallbacks::AddTicks>(code, conf.callbacks);
    prelude_info.get_ticks_remaining = EmitCallTrampoline<&A32::UserCallbacks::GetTicksRemaining>(code, conf.callbacks);
    {
        // Padded to 16 bytes so the prelude's later alignments fall as they would without it.
        const std::ptrdiff_t before = code.offset();
        prelude_info.frond_store_thunk = EmitFrondStoreThunk(code, conf);
        prelude_info.frond_load_thunk = EmitFrondLoadThunk(code, conf);
        // The word masks' code in these is counted with the rest below.
        constexpr u64 gprs = ABI_CALLER_SAVE & 0xffffffff;
        prelude_info.frond_wrapped_read_memory_8_gpr = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead8>(code, conf.callbacks, &ticks_now, gprs);
        prelude_info.frond_wrapped_read_memory_16_gpr = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead16>(code, conf.callbacks, &ticks_now, gprs);
        prelude_info.frond_wrapped_read_memory_32_gpr = EmitWrappedReadCallTrampoline<&A32::UserCallbacks::MemoryRead32>(code, conf.callbacks, &ticks_now, gprs);
        prelude_info.frond_wrapped_write_memory_8_gpr = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite8>(code, conf.callbacks, &ticks_now, &conf, 8, nullptr, gprs);
        prelude_info.frond_wrapped_write_memory_16_gpr = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite16>(code, conf.callbacks, &ticks_now, &conf, 16, nullptr, gprs);
        prelude_info.frond_wrapped_write_memory_32_gpr = EmitWrappedWriteCallTrampoline<&A32::UserCallbacks::MemoryWrite32>(code, conf.callbacks, &ticks_now, &conf, 32, nullptr, gprs);
        if (code.offset() != before) {
            while ((code.offset() - before) % 16)
                code.BRK(0);
            frond_prelude_extra += static_cast<size_t>(code.offset() - before);
        }
        frond_extra = frond_prelude_extra;
    }

    oaknut::Label return_from_run_code, l_return_to_dispatcher, l_fast_dispatch_table;

    prelude_info.run_code = code.xptr<PreludeInfo::RunCodeFuncType>();
    {
        ABI_PushRegisters(code, ABI_CALLEE_SAVE | (1 << 30), sizeof(StackLayout));

        code.MOV(X19, X0);
        code.MOV(Xstate, X1);
        code.MOV(Xhalt, X2);
        if (conf.frond_cost_hint && conf.frond_cost_hint_entries)
            code.LDR(X23, Xstate, offsetof(A32JitState, frond_cost_hint));
        if (conf.frond_read_page_table && conf.frond_write_page_table) {
            code.MOV(Xpagetable, mcl::bit_cast<u64>(conf.frond_read_page_table));
            if (!conf.fastmem_pointer)
                code.MOV(Xfastmem, mcl::bit_cast<u64>(conf.frond_write_page_table));
        } else if (conf.page_table) {
            code.MOV(Xpagetable, mcl::bit_cast<u64>(conf.page_table));
        }
        if (conf.fastmem_pointer) {
            code.MOV(Xfastmem, *conf.fastmem_pointer);
        }

        if (conf.HasOptimization(OptimizationFlag::ReturnStackBuffer)) {
            code.LDR(Xscratch0, l_return_to_dispatcher);
            for (size_t i = 0; i < RSBCount; i++) {
                code.STR(Xscratch0, SP, offsetof(StackLayout, rsb) + offsetof(RSBEntry, code_ptr) + i * sizeof(RSBEntry));
            }
        }
        if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
            code.LDR(Xscratch0, l_fast_dispatch_table);
            code.STR(Xscratch0, SP, offsetof(StackLayout, fast_dispatch_table));
        }

        if (conf.enable_cycle_counting) {
            code.BL(prelude_info.get_ticks_remaining);
            code.MOV(Xticks, X0);
            code.STR(Xticks, SP, offsetof(StackLayout, cycles_to_run));
        }

        code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
        // Frond: FPSCR Len and Stride (bits 16-21) have no meaning in the host FPCR and read back as 0 on cores
        // without AArch32, so they stay out of it and the compare below can match.
        code.AND(Wscratch0, Wscratch0, 0xffc00000);
        code.MRS(Xscratch1, oaknut::SystemReg::FPCR);
        code.STR(Wscratch1, SP, offsetof(StackLayout, save_host_fpcr));
        {
            // Frond: writing FPCR stalls the pipeline; skip it when it already holds the value.
            oaknut::Label fpcr_set;
            code.CMP(Xscratch1, Xscratch0);
            code.B(EQ, fpcr_set);
            code.MSR(oaknut::SystemReg::FPCR, Xscratch0);
            code.l(fpcr_set);
        }

        code.LDAR(Wscratch0, Xhalt);
        code.CBNZ(Wscratch0, return_from_run_code);

        code.BR(X19);
    }

    prelude_info.step_code = code.xptr<PreludeInfo::RunCodeFuncType>();
    {
        ABI_PushRegisters(code, ABI_CALLEE_SAVE | (1 << 30), sizeof(StackLayout));

        code.MOV(X19, X0);
        code.MOV(Xstate, X1);
        code.MOV(Xhalt, X2);
        if (conf.frond_cost_hint && conf.frond_cost_hint_entries)
            code.LDR(X23, Xstate, offsetof(A32JitState, frond_cost_hint));
        if (conf.frond_read_page_table && conf.frond_write_page_table) {
            code.MOV(Xpagetable, mcl::bit_cast<u64>(conf.frond_read_page_table));
            if (!conf.fastmem_pointer)
                code.MOV(Xfastmem, mcl::bit_cast<u64>(conf.frond_write_page_table));
        } else if (conf.page_table) {
            code.MOV(Xpagetable, mcl::bit_cast<u64>(conf.page_table));
        }
        if (conf.fastmem_pointer) {
            code.MOV(Xfastmem, *conf.fastmem_pointer);
        }

        if (conf.HasOptimization(OptimizationFlag::ReturnStackBuffer)) {
            code.LDR(Xscratch0, l_return_to_dispatcher);
            for (size_t i = 0; i < RSBCount; i++) {
                code.STR(Xscratch0, SP, offsetof(StackLayout, rsb) + offsetof(RSBEntry, code_ptr) + i * sizeof(RSBEntry));
            }
        }
        if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
            code.LDR(Xscratch0, l_fast_dispatch_table);
            code.STR(Xscratch0, SP, offsetof(StackLayout, fast_dispatch_table));
        }

        if (conf.enable_cycle_counting) {
            code.MOV(Xticks, 1);
            code.STR(Xticks, SP, offsetof(StackLayout, cycles_to_run));
        }

        code.LDR(Wscratch0, Xstate, offsetof(A32JitState, upper_location_descriptor));
        // Frond: FPSCR Len and Stride (bits 16-21) have no meaning in the host FPCR and read back as 0 on cores
        // without AArch32, so they stay out of it and the compare below can match.
        code.AND(Wscratch0, Wscratch0, 0xffc00000);
        code.MRS(Xscratch1, oaknut::SystemReg::FPCR);
        code.STR(Wscratch1, SP, offsetof(StackLayout, save_host_fpcr));
        {
            // Frond: writing FPCR stalls the pipeline; skip it when it already holds the value.
            oaknut::Label fpcr_set;
            code.CMP(Xscratch1, Xscratch0);
            code.B(EQ, fpcr_set);
            code.MSR(oaknut::SystemReg::FPCR, Xscratch0);
            code.l(fpcr_set);
        }

        oaknut::Label step_hr_loop;
        code.l(step_hr_loop);
        code.LDAXR(Wscratch0, Xhalt);
        code.CBNZ(Wscratch0, return_from_run_code);
        code.ORR(Wscratch0, Wscratch0, static_cast<u32>(HaltReason::Step));
        code.STLXR(Wscratch1, Wscratch0, Xhalt);
        code.CBNZ(Wscratch1, step_hr_loop);

        code.BR(X19);
    }

    prelude_info.return_to_dispatcher = code.xptr<void*>();
    {
        oaknut::Label l_this, l_addr;

        code.LDAR(Wscratch0, Xhalt);
        code.CBNZ(Wscratch0, return_from_run_code);

        if (conf.enable_cycle_counting) {
            code.CMP(Xticks, 0);
            code.B(LE, return_from_run_code);
        }

        // Frond: the fast dispatch table first; its empty slots point at the call below.
        if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
            oaknut::Label miss;
            code.LDR(Xscratch1, l_fast_dispatch_table);
            EmitA32FastDispatch(code, miss, conf.frond_shared_from ? &conf : nullptr);
            code.l(miss);
            fast_dispatch_miss = code.xptr<void*>();
        }

        code.LDR(X0, l_this);
        code.MOV(X1, Xstate);
        code.MOV(X2, SP);
        code.LDR(Xscratch0, l_addr);
        code.BLR(Xscratch0);
        code.BR(X0);

        const auto fn = [](A32AddressSpace& self, A32JitState& context, StackLayout* stack) -> CodePtr {
            self.FrondFixTag(context);
            const IR::LocationDescriptor descriptor = context.GetLocationDescriptor();
            const auto before = self.cache_clears;
            const CodePtr entry = self.GetOrEmitIfWanted(descriptor);
            // A cache clear during a call retires its return block and any embedded learner site.
            if (before != self.cache_clears && self.conf.HasOptimization(OptimizationFlag::ReturnStackBuffer)) {
                for (auto& slot : stack->rsb) slot.code_ptr = mcl::bit_cast<u64>(self.prelude_info.return_to_dispatcher);
            }
            self.FillFastDispatch(descriptor, entry);
            return entry;
        };

        code.align(8);
        code.l(l_this);
        code.dx(mcl::bit_cast<u64>(this));
        code.l(l_addr);
        code.dx(mcl::bit_cast<u64>(Common::FptrCast(fn)));
    }

    prelude_info.return_from_run_code = code.xptr<void*>();
    {
        code.l(return_from_run_code);

        if (conf.enable_cycle_counting) {
            code.LDR(X1, SP, offsetof(StackLayout, cycles_to_run));
            code.SUB(X1, X1, Xticks);
            code.BL(prelude_info.add_ticks);
        }

        code.LDR(Wscratch0, SP, offsetof(StackLayout, save_host_fpcr));
        {
            oaknut::Label fpcr_restored;
            code.MRS(Xscratch1, oaknut::SystemReg::FPCR);
            code.CMP(Xscratch1, Xscratch0);
            code.B(EQ, fpcr_restored);
            code.MSR(oaknut::SystemReg::FPCR, Xscratch0);
            code.l(fpcr_restored);
        }

        oaknut::Label exit_hr_loop;
        code.l(exit_hr_loop);
        code.LDAXR(W0, Xhalt);
        code.STLXR(Wscratch0, WZR, Xhalt);
        code.CBNZ(Wscratch0, exit_hr_loop);

        ABI_PopRegisters(code, ABI_CALLEE_SAVE | (1 << 30), sizeof(StackLayout));
        code.RET();
    }

    code.align(8);
    code.l(l_return_to_dispatcher);
    code.dx(mcl::bit_cast<u64>(prelude_info.return_to_dispatcher));
    if (conf.HasOptimization(OptimizationFlag::FastDispatch)) {
        fast_dispatch_table = std::make_unique<std::array<FastDispatchEntry, 1u << fast_dispatch_bits>>();
        ClearFastDispatchTable();
    }
    code.l(l_fast_dispatch_table);
    code.dx(mcl::bit_cast<u64>(fast_dispatch_table ? fast_dispatch_table->data() : nullptr));

    prelude_info.end_of_prelude = code.offset();

    // Frond: only the prelude is written yet, and each block is invalidated when it's
    // emitted. Invalidating the whole code cache here took about 7 ms per JIT on a phone.
    mem.invalidate(mem.ptr(), static_cast<std::size_t>(prelude_info.end_of_prelude));
    ProtectCodeMemory();
}

EmitConfig A32AddressSpace::GetEmitConfig() {
    return EmitConfig{
        .optimizations = conf.unsafe_optimizations ? conf.optimizations : conf.optimizations & all_safe_optimizations,

        .hook_isb = conf.hook_isb,

        .cntfreq_el0{},
        .ctr_el0{},
        .dczid_el0{},
        .tpidrro_el0{},
        .tpidr_el0{},

        .check_halt_on_memory_access = conf.check_halt_on_memory_access,
        .check_halt_on_link = conf.check_halt_on_link,
        .max_unchecked_instructions = conf.enable_cycle_counting ? conf.max_unchecked_instructions : 0,
        .frond_page_guard_config = &conf,
        .frond_call_owner = (conf.frond_learn_calls || conf.frond_learn_loops) ? this : nullptr,

        .page_table_pointer = mcl::bit_cast<u64>(conf.page_table),
        .page_table_address_space_bits = 32,
        .page_table_pointer_mask_bits = conf.page_table_pointer_mask_bits,
        .page_table_write_protect_bit = conf.page_table_write_protect_bit,
        .frond_cost_hint = conf.frond_cost_hint,
        .frond_cost_hint_entries = conf.frond_cost_hint_entries,
        .frond_cost_hint_on = conf.frond_cost_hint_on,
        .frond_late_log_offset = conf.frond_late_log && !conf.fastmem_pointer ? std::optional<size_t>{offsetof(A32JitState, frond_late_log)}
                                                                              : std::nullopt,
        .frond_store_thunk = prelude_info.frond_store_thunk != nullptr,
        .frond_cost_lite = conf.frond_cost_lite,
        .frond_load_thunk = prelude_info.frond_load_thunk != nullptr,
        .frond_hint_write_words = conf.frond_read_page_table && conf.frond_write_page_table && !conf.fastmem_pointer ? conf.frond_hint_write_words : nullptr,
        .frond_ticks_now = &ticks_now,
        .frond_split_page_tables = conf.frond_read_page_table && conf.frond_write_page_table,
        .frond_split_write_table = conf.fastmem_pointer ? mcl::bit_cast<u64>(conf.frond_write_page_table) : 0,
        .frond_fcse_pid_offset = conf.frond_fcse_mva ? std::optional<size_t>{offsetof(A32JitState, frond_fcse_pid)}
                                                     : std::nullopt,
        .frond_memory_runs = conf.frond_memory_runs,
        .silently_mirror_page_table = true,
        .absolute_offset_page_table = conf.absolute_offset_page_table,
        .detect_misaligned_access_via_page_table = conf.detect_misaligned_access_via_page_table,
        .only_detect_misalignment_via_page_table_on_page_boundary = conf.only_detect_misalignment_via_page_table_on_page_boundary,

        .fastmem_pointer = conf.fastmem_pointer,
        .recompile_on_fastmem_failure = conf.recompile_on_fastmem_failure,
        .frond_fastmem_enabled_offset = conf.frond_fastmem_defer_faults
                                            ? std::optional<size_t>{offsetof(A32JitState, frond_fastmem_enabled)}
                                            : std::nullopt,
        .fastmem_address_space_bits = 32,
        .silently_mirror_fastmem = true,

        .wall_clock_cntpct = conf.wall_clock_cntpct,
        .enable_cycle_counting = conf.enable_cycle_counting,

        .always_little_endian = conf.always_little_endian,

        .descriptor_to_fpcr = [](const IR::LocationDescriptor& location) { return FP::FPCR{A32::LocationDescriptor{location}.FPSCR().Value()}; },
        .emit_cond = EmitA32Cond,
        .emit_condition_failed_terminal = EmitA32ConditionFailedTerminal,
        .emit_terminal = EmitA32Terminal,
        .emit_check_memory_abort = EmitA32CheckMemoryAbort,

        .state_nzcv_offset = offsetof(A32JitState, cpsr_nzcv),
        .state_fpsr_offset = offsetof(A32JitState, fpsr),
        .state_exclusive_state_offset = offsetof(A32JitState, exclusive_state),

        .coprocessors = conf.coprocessors,

        .very_verbose_debugging_output = conf.very_verbose_debugging_output,
    };
}

void A32AddressSpace::RegisterNewBasicBlock(const IR::Block& block, const EmittedBlockInfo&) {
    const A32::LocationDescriptor descriptor{block.Location()};
    const A32::LocationDescriptor end_location{block.EndLocation()};
    const u32 branch_bytes = block.frond_loop.kind != IR::Block::FrondLoop::None ? 4 : 0;
    block_ranges.AddRange(block_ranges.CodeRange(descriptor.PC(), end_location.PC() + branch_bytes - 1), descriptor);
}

}  // namespace Dynarmic::Backend::Arm64
