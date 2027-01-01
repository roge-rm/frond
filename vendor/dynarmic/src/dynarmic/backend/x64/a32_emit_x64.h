/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <set>
#include <tuple>

#include <tsl/robin_map.h>

#include "dynarmic/backend/block_range_information.h"
#include "dynarmic/backend/x64/a32_jitstate.h"
#include "dynarmic/backend/x64/emit_x64.h"
#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/ir/terminal.h"

namespace Dynarmic::Backend::X64 {

class RegAlloc;

struct A32EmitContext final : public EmitContext {
    A32EmitContext(const A32::UserConfig& conf, RegAlloc& reg_alloc, IR::Block& block);

    A32::LocationDescriptor Location() const;
    A32::LocationDescriptor EndLocation() const;
    bool IsSingleStep() const;
    FP::FPCR FPCR(bool fpcr_controlled = true) const override;

    bool HasOptimization(OptimizationFlag flag) const override {
        return conf.HasOptimization(flag);
    }

    const A32::UserConfig& conf;
    // Frond: the block's cycles through the memory access being emitted (FrondCyclesThrough), 0 for none.
    u32 frond_through = 0;
    // Frond: the block's cycles before its last instruction with deadline checks, else 0 (FrondLastStart).
    u32 frond_guard = 0;
    // Frond: a checked block (A32::LocationDescriptor::FrondChecked): callbacks see guard 0.
    bool frond_checked = false;
    // Frond: the write buffer store thunk (A32EmitX64::GenFrondStoreThunk), null for none.
    const void* frond_store_thunk = nullptr;
    // Frond: the lite cost model's load thunk (A32EmitX64::GenFrondLoadThunk), null for none.
    const void* frond_load_thunk = nullptr;
    // Frond: bytes of this block's store thunk calls (BlockOfCode::FrondExtra).
    size_t frond_stub_bytes = 0;
    // Frond: the checked block's entries before its later instructions (EmitA32FrondCheckCycles).
    std::vector<std::pair<IR::LocationDescriptor, CodePtr>> frond_resumes;
};

class A32EmitX64 final : public EmitX64 {
public:
    A32EmitX64(BlockOfCode& code, A32::UserConfig conf, A32::Jit* jit_interface);
    ~A32EmitX64() override;

    struct Arithmetic {
        enum Kind { None, Divide, Multiply, MultiplyCall, DivideCall, ReciprocalCall, Countdown, Checksum } kind = None;
        u32 remainder = 0, divisor = 0, quotient = 0, count = 0;
        u32 fraction = 0;
        bool learn_call = false;
        u32 index = 0, value = 0;
        u32 Bytes() const {
            switch (kind) {
            case MultiplyCall: return 16 * 4;
            case Countdown: return 8;
            case Checksum: return 28;
            case DivideCall: return 115 * 4;
            case ReciprocalCall: return 70 * 4;
            case Divide: return 8 * 4;
            case Multiply: return 10 * 4;
            default: return 0;
            }
        }
    };

    struct CallSite {
        Arithmetic::Kind kind;
        u32 fraction;
        std::array<u16, 32> visits{};
        // Allow the original blocks on each branch to compile, including after a cache clear.
        bool Cold(unsigned path) {
            if (visits[path] >= 1024) return false;
            ++visits[path];
            return true;
        }
    };

    /**
     * Emit host machine code for a basic block with intermediate representation `block`.
     * @note block is modified.
     */
    BlockDescriptor Emit(IR::Block& block, Arithmetic arithmetic);

    // Frond: Emit in two steps, for the compile thread. EmitUnregistered writes the code
    // (links to blocks there now included) but leaves it unreachable; Install registers it
    // and links the blocks that jump to it. Both under the Jit's code lock.
    struct EmittedBlock {
        IR::LocationDescriptor descriptor{0};
        CodePtr entrypoint = nullptr;
        size_t size = 0;
        u32 first_pc = 0, last_pc = 0;
        std::vector<std::pair<IR::LocationDescriptor, CodePtr>> frond_resumes;
    };
    EmittedBlock EmitUnregistered(IR::Block& block, Arithmetic arithmetic);
    BlockDescriptor Install(const EmittedBlock& emitted);

    void ClearCache() override;

    void InvalidateCacheRanges(const boost::icl::interval_set<u32>& ranges);
    // Frond: live block code, for A32::Jit::HasCodeIn and CodeWords.
    bool HasCodeIn(u32 first, u32 last) const { return block_ranges.Overlaps(boost::icl::discrete_interval<u32>::closed(first, last)); }
    void CodeWords(u32 page_base, u64* words) const { block_ranges.Words(page_base, words); }

protected:
    const A32::UserConfig conf;
    A32::Jit* jit_interface;
    BlockRangeInformation<u32> block_ranges;
    // Generated blocks keep a stable address until the whole code cache is cleared.
    std::deque<u8> arithmetic_warmups;
    std::deque<CallSite> arithmetic_calls;
#if defined(__linux__) && !defined(__ANDROID__)
    struct LearnedSite;
    std::vector<std::unique_ptr<LearnedSite>> learned_sites;
    unsigned learned_count = 0;
    void EmitLearnedCall(A32EmitContext& ctx);
    void InvalidateLearnedCalls(const boost::icl::interval_set<u32>& ranges);
#endif

    const void* line_miss = nullptr;
    const void* short_tail = nullptr;
    void EmitInstructionLineGuard(u32 pc);
    void EmitArithmetic(A32EmitContext& ctx, Arithmetic arithmetic);
    void EmitCondPrelude(A32EmitContext& ctx);

    struct FastDispatchEntry {
        u64 location_descriptor = 0xFFFF'FFFF'FFFF'FFFFull;
        const void* code_ptr = nullptr;
    };
    static_assert(sizeof(FastDispatchEntry) == 0x10);
    static constexpr u64 fast_dispatch_table_mask = 0xFFFF0;
    static constexpr size_t fast_dispatch_table_size = 0x10000;
    std::array<FastDispatchEntry, fast_dispatch_table_size> fast_dispatch_table;
    void ClearFastDispatchTable();

    void (*memory_read_128)() = nullptr;   // Dummy
    void (*memory_write_128)() = nullptr;  // Dummy

    std::map<std::tuple<bool, size_t, int, int>, void (*)()> read_fallbacks;
    std::map<std::tuple<bool, size_t, int, int>, void (*)()> write_fallbacks;
    std::map<std::tuple<bool, size_t, int, int>, void (*)()> exclusive_write_fallbacks;
    void GenFastmemFallbacks();
    // Frond: the start of a write fallback with frond_write_words, which stores to an unwatched word itself.
    size_t EmitFrondWriteWords(size_t bitsize, int vaddr_idx, int value_idx);
    // Frond: stores the data cache hint sends here run the write buffer model's common case.
    const void* frond_store_thunk = nullptr;
    void GenFrondStoreThunk();
    // Frond: loads the lite cost model's hint misses go to first.
    const void* frond_load_thunk = nullptr;
    void GenFrondLoadThunk();

    const void* terminal_handler_pop_rsb_hint;
    const void* terminal_handler_fast_dispatch_hint = nullptr;
    FastDispatchEntry& (*fast_dispatch_table_lookup)(u64) = nullptr;
    void GenTerminalHandlers();

    // Microinstruction emitters
#define OPCODE(...)
#define A32OPC(name, type, ...) void EmitA32##name(A32EmitContext& ctx, IR::Inst* inst);
#define A64OPC(...)
#include "dynarmic/ir/opcodes.inc"
#undef OPCODE
#undef A32OPC
#undef A64OPC

    // Helpers
    std::string LocationDescriptorToFriendlyName(const IR::LocationDescriptor&) const override;

    // Fastmem information
    using DoNotFastmemMarker = std::tuple<IR::LocationDescriptor, unsigned>;
    struct FastmemPatchInfo {
        u64 resume_rip;
        u64 callback;
        DoNotFastmemMarker marker;
        bool recompile;
    };
    tsl::robin_map<u64, FastmemPatchInfo> fastmem_patch_info;
    std::set<DoNotFastmemMarker> do_not_fastmem;
    std::optional<DoNotFastmemMarker> ShouldFastmem(A32EmitContext& ctx, IR::Inst* inst) const;
    FakeCall FastmemCallback(u64 rip);

    // Memory access helpers
    void EmitCheckMemoryAbort(A32EmitContext& ctx, IR::Inst* inst, Xbyak::Label* end = nullptr);
    void EmitCheckCoprocessorAbort(A32EmitContext& ctx, IR::Inst* inst);
    void EmitCheckMemoryAbortAt(A32EmitContext& ctx, const A32::LocationDescriptor& current_location, Xbyak::Label* end, u32 halt_mask = static_cast<u32>(HaltReason::MemoryAbort));
    template<std::size_t bitsize, auto callback>
    void EmitMemoryRead(A32EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitMemoryWrite(A32EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveReadMemory(A32EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveWriteMemory(A32EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveReadMemoryInline(A32EmitContext& ctx, IR::Inst* inst);
    template<std::size_t bitsize, auto callback>
    void EmitExclusiveWriteMemoryInline(A32EmitContext& ctx, IR::Inst* inst);

    // Terminal instruction emitters
    void EmitSetUpperLocationDescriptor(IR::LocationDescriptor new_location, IR::LocationDescriptor old_location);
    IR::LocationDescriptor FrondLinkKey(IR::LocationDescriptor next) const;
    bool FrondLinkDown(IR::LocationDescriptor next, IR::LocationDescriptor initial) const;
    void EmitTerminalImpl(IR::Term::Interpret terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::ReturnToDispatch terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::LinkBlock terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::LinkBlockFast terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitFrondIndirectCheck();
    void EmitTerminalImpl(IR::Term::PopRSBHint terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::FastDispatchHint terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::If terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::CheckBit terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;
    void EmitTerminalImpl(IR::Term::CheckHalt terminal, IR::LocationDescriptor initial_location, bool is_single_step) override;

    // Patching
    void Unpatch(const IR::LocationDescriptor& target_desc) override;
    void EmitPatchJg(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr = nullptr) override;
    void EmitPatchJz(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr = nullptr) override;
    void EmitPatchJmp(const IR::LocationDescriptor& target_desc, CodePtr target_code_ptr = nullptr) override;
    void EmitPatchMovRcx(CodePtr target_code_ptr = nullptr) override;
};

}  // namespace Dynarmic::Backend::X64
