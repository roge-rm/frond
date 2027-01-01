/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

#include <mcl/stdint.hpp>
#include <tsl/robin_map.h>

#include "dynarmic/backend/arm64/fastmem.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/optimization_flags.h"
#include "dynarmic/ir/location_descriptor.h"

namespace oaknut {
struct CodeGenerator;
struct Label;
}  // namespace oaknut

namespace Dynarmic::FP {
class FPCR;
}  // namespace Dynarmic::FP

namespace Dynarmic::IR {
class Block;
class Inst;
enum class Cond;
enum class Opcode;
}  // namespace Dynarmic::IR

namespace Dynarmic::A32 {
struct UserConfig;
}

namespace Dynarmic::Backend::Arm64 {

class A32AddressSpace;
struct EmitContext;

using CodePtr = std::byte*;

enum class LinkTarget {
    ReturnToDispatcher,
    ReturnFromRunCode,
    ReadMemory8,
    ReadMemory16,
    ReadMemory32,
    ReadMemory64,
    ReadMemory128,
    WrappedReadMemory8,
    WrappedReadMemory16,
    WrappedReadMemory32,
    WrappedReadMemory64,
    WrappedReadMemory128,
    FrondWrappedReadMemory8Gpr,
    FrondWrappedReadMemory16Gpr,
    FrondWrappedReadMemory32Gpr,
    ExclusiveReadMemory8,
    ExclusiveReadMemory16,
    ExclusiveReadMemory32,
    ExclusiveReadMemory64,
    ExclusiveReadMemory128,
    WriteMemory8,
    WriteMemory16,
    WriteMemory32,
    WriteMemory64,
    WriteMemory128,
    WrappedWriteMemory8,
    WrappedWriteMemory16,
    WrappedWriteMemory32,
    WrappedWriteMemory64,
    WrappedWriteMemory128,
    FrondWrappedWriteMemory8Gpr,
    FrondWrappedWriteMemory16Gpr,
    FrondWrappedWriteMemory32Gpr,
    ExclusiveWriteMemory8,
    ExclusiveWriteMemory16,
    ExclusiveWriteMemory32,
    ExclusiveWriteMemory64,
    ExclusiveWriteMemory128,
    CallSVC,
    InterpreterFallback,
    FrondPageGuardExit,
    FrondInstructionLineMiss,
    FrondStoreThunk,
    FrondLoadThunk,
    ExceptionRaised,
    InstructionSynchronizationBarrierRaised,
    InstructionCacheOperationRaised,
    DataCacheOperationRaised,
    GetCNTPCT,
    AddTicks,
    GetTicksRemaining,
};

struct Relocation {
    std::ptrdiff_t code_offset;
    LinkTarget target;
};

enum class BlockRelocationType {
    Branch,
    MoveToScratch1,
};

struct BlockRelocation {
    std::ptrdiff_t code_offset;
    BlockRelocationType type;
};

struct EmittedBlockInfo {
    CodePtr entry_point;
    size_t size;
    std::vector<Relocation> relocations;
    tsl::robin_map<IR::LocationDescriptor, std::vector<BlockRelocation>> block_relocations;
    tsl::robin_map<std::ptrdiff_t, FastmemPatchInfo> fastmem_patch_info;
    // Frond: a checked block's entries before its later instructions, by each one's location with the checked
    // bit (A32::LocationDescriptor::FrondChecked), as offsets from entry_point (EmitIR<A32FrondCheckCycles>).
    std::vector<std::pair<IR::LocationDescriptor, std::ptrdiff_t>> frond_resumes;
    // Frond: bytes of the block's store thunk calls (AddressSpace::frond_extra).
    size_t frond_stub_bytes = 0;
};

struct EmitConfig {
    OptimizationFlag optimizations;
    bool HasOptimization(OptimizationFlag f) const { return (f & optimizations) != no_optimizations; }

    bool hook_isb;

    // System registers
    u64 cntfreq_el0;
    u32 ctr_el0;
    u32 dczid_el0;
    const u64* tpidrro_el0;
    u64* tpidr_el0;

    // Memory
    bool check_halt_on_memory_access;
    // Frond: LinkBlock and PopRSBHint also check for a halt (A32 only).
    bool check_halt_on_link = false;
    // Frond: LinkBlockFast checks the cycles left like LinkBlock (A32 only).
    std::size_t max_unchecked_instructions = 0;
    const A32::UserConfig* frond_page_guard_config = nullptr;
    A32AddressSpace* frond_call_owner = nullptr;

    // Page table
    u64 page_table_pointer;
    size_t page_table_address_space_bits;
    int page_table_pointer_mask_bits;
    bool page_table_write_protect_bit;
    // Frond: the data cache hint (A32::UserConfig::frond_cost_hint, A32 only).
    const u32* frond_cost_hint = nullptr;
    bool frond_cost_hint_entries = true;
    const bool* frond_cost_hint_on = nullptr;
    // Frond: A32::UserConfig::frond_late_log, the offset of the log pointer in the JIT state.
    std::optional<size_t> frond_late_log_offset = std::nullopt;
    // Frond: the write buffer store thunk is in the prelude (A32AddressSpace::EmitFrondStoreThunk).
    bool frond_store_thunk = false;
    // Frond: the lite cost model (A32::UserConfig::frond_cost_lite) and its load thunk in the prelude
    // (A32AddressSpace::EmitFrondLoadThunk).
    const bool* frond_cost_lite = nullptr;
    bool frond_load_thunk = false;
    // Frond: A32::UserConfig::frond_hint_write_words, with split page tables; a store it lets through goes to the
    // load table's page.
    const std::uint64_t* const* frond_hint_write_words = nullptr;
    // Frond: where Xticks is stored for Jit::TicksRemainingNow before a callback that reads it.
    s64* frond_ticks_now = nullptr;
    // Frond: separate absolute-offset tables for loads and stores, A32 only.
    bool frond_split_page_tables = false;
    // With an arena in Xfastmem, load the store table address where needed.
    u64 frond_split_write_table = 0;
    // Frond: A32::UserConfig::frond_fcse_mva, the JIT state's FCSE PID; split page tables only.
    std::optional<size_t> frond_fcse_pid_offset = std::nullopt;
    // Frond: A32::UserConfig::frond_memory_runs.
    bool frond_memory_runs = false;
    bool silently_mirror_page_table;
    bool absolute_offset_page_table;
    u8 detect_misaligned_access_via_page_table;
    bool only_detect_misalignment_via_page_table_on_page_boundary;

    // Fastmem
    std::optional<u64> fastmem_pointer;
    bool recompile_on_fastmem_failure;
    std::optional<size_t> frond_fastmem_enabled_offset = std::nullopt;
    size_t fastmem_address_space_bits;
    bool silently_mirror_fastmem;

    // Timing
    bool wall_clock_cntpct;
    bool enable_cycle_counting;

    // Endianness
    bool always_little_endian;

    // Frontend specific callbacks
    FP::FPCR (*descriptor_to_fpcr)(const IR::LocationDescriptor& descriptor);
    oaknut::Label (*emit_cond)(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Cond cond);
    void (*emit_condition_failed_terminal)(oaknut::CodeGenerator& code, EmitContext& ctx);
    void (*emit_terminal)(oaknut::CodeGenerator& code, EmitContext& ctx);
    void (*emit_check_memory_abort)(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst, oaknut::Label& end);

    // State offsets
    size_t state_nzcv_offset;
    size_t state_fpsr_offset;
    size_t state_exclusive_state_offset;

    // A32 specific
    std::array<std::shared_ptr<A32::Coprocessor>, 16> coprocessors{};

    // Debugging
    bool very_verbose_debugging_output;
};

EmittedBlockInfo EmitArm64(oaknut::CodeGenerator& code, IR::Block block, const EmitConfig& emit_conf, FastmemManager& fastmem_manager);

template<IR::Opcode op>
void EmitIR(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
void EmitRelocation(oaknut::CodeGenerator& code, EmitContext& ctx, LinkTarget link_target);
void EmitInstructionLineGuard(oaknut::CodeGenerator& code, EmitContext& ctx, u32 pc);
void EmitBlockLinkRelocation(oaknut::CodeGenerator& code, EmitContext& ctx, const IR::LocationDescriptor& descriptor, BlockRelocationType type);
oaknut::Label EmitA32Cond(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Cond cond);
// Frond: looks up the current location in the fast dispatch table at Xscratch1 and jumps to
// its block, or goes to miss. Uses X0, X1 and both scratch registers.
void EmitA32FastDispatch(oaknut::CodeGenerator& code, oaknut::Label& miss, const A32::UserConfig* shared);
oaknut::Label EmitA64Cond(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Cond cond);
void EmitA32Terminal(oaknut::CodeGenerator& code, EmitContext& ctx);
void EmitA64Terminal(oaknut::CodeGenerator& code, EmitContext& ctx);
void EmitA32ConditionFailedTerminal(oaknut::CodeGenerator& code, EmitContext& ctx);
void EmitA64ConditionFailedTerminal(oaknut::CodeGenerator& code, EmitContext& ctx);
void EmitA32CheckMemoryAbort(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst, oaknut::Label& end);
void EmitA32CheckCoprocessorAbort(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst);
void EmitA64CheckMemoryAbort(oaknut::CodeGenerator& code, EmitContext& ctx, IR::Inst* inst, oaknut::Label& end);

}  // namespace Dynarmic::Backend::Arm64
