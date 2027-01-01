/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>

#include "dynarmic/frontend/A32/translate/translate_callbacks.h"
#include "dynarmic/interface/A32/arch_version.h"
#include "dynarmic/interface/A32/frond_cache.h"
#include "dynarmic/interface/optimization_flags.h"

namespace Dynarmic {
class ExclusiveMonitor;
namespace IR {
class Block;
class LocationDescriptor;
}  // namespace IR
}  // namespace Dynarmic

namespace Dynarmic {
namespace A32 {

using VAddr = std::uint32_t;

class Coprocessor;

enum class Exception {
    /// An UndefinedFault occured due to executing instruction with an unallocated encoding
    UndefinedInstruction,
    /// An unpredictable instruction is to be executed. Implementation-defined behaviour should now happen.
    /// This behaviour is up to the user of this library to define.
    UnpredictableInstruction,
    /// A decode error occurred when decoding this instruction. This should never happen.
    DecodeError,
    /// A SEV instruction was executed. The event register of all PEs should be set. (Hint instruction.)
    SendEvent,
    /// A SEVL instruction was executed. The event register of the current PE should be set. (Hint instruction.)
    SendEventLocal,
    /// A WFI instruction was executed. You may now enter a low-power state. (Hint instruction.)
    WaitForInterrupt,
    /// A WFE instruction was executed. You may now enter a low-power state if the event register is clear. (Hint instruction.)
    WaitForEvent,
    /// A YIELD instruction was executed. (Hint instruction.)
    Yield,
    /// A BKPT instruction was executed.
    Breakpoint,
    /// A PLD instruction was executed. (Hint instruction.)
    PreloadData,
    /// A PLDW instruction was executed. (Hint instruction.)
    PreloadDataWithIntentToWrite,
    /// A PLI instruction was executed. (Hint instruction.)
    PreloadInstruction,
    /// Attempted to execute a code block at an address for which MemoryReadCode returned std::nullopt.
    /// (Intended to be used to emulate memory protection faults.)
    NoExecuteFault,
};

/// Frond: the code one block may read, taken on the guest thread for the compile thread.
/// Translation reads it instead of the callbacks. The callbacks' own data must not be
/// touched from it, as it is used on the compile thread.
struct CodeSnapshot : public TranslateCallbacks {
    virtual ~CodeSnapshot() = default;


    void PreCodeTranslationHook(bool /*is_thumb*/, VAddr /*pc*/, A32::IREmitter& /*ir*/) override {}
    std::uint64_t GetTicksForCode(bool /*is_thumb*/, VAddr /*vaddr*/, std::uint32_t /*instruction*/) override { return 1; }

    /// Set by the snapshot when translation reads past what was taken; the block is
    /// thrown away and the next request takes a whole snapshot.
    bool overflow = false;

    /// Frond: false if the first instruction can't go to the JIT, so a block compiled ahead
    /// from it would be no use.
    bool runnable = true;
};

/// These function pointers may be inserted into compiled code.
struct UserCallbacks : public TranslateCallbacks {
    virtual ~UserCallbacks() = default;

    // All reads through this callback are 4-byte aligned.
    // Memory must be interpreted as little endian.
    std::optional<std::uint32_t> MemoryReadCode(VAddr vaddr) override { return MemoryRead32(vaddr); }

    // This function is called before the instruction at pc is read.
    // IR code can be emitted by the callee prior to instruction handling.
    // By returning true the callee precludes the translation of the instruction;
    // in such case the callee is responsible for setting the terminal.
    bool PreCodeReadHook(bool /*is_thumb*/, VAddr /*pc*/, A32::IREmitter& /*ir*/) override { return true; }

    // Thus function is called before the instruction at pc is interpreted.
    // IR code can be emitted by the callee prior to translation of the instruction.
    void PreCodeTranslationHook(bool /*is_thumb*/, VAddr /*pc*/, A32::IREmitter& /*ir*/) override {}

    // Reads through these callbacks may not be aligned.
    // Memory must be interpreted as if ENDIANSTATE == 0, endianness will be corrected by the JIT.
    virtual std::uint8_t MemoryRead8(VAddr vaddr) = 0;
    virtual std::uint16_t MemoryRead16(VAddr vaddr) = 0;
    virtual std::uint32_t MemoryRead32(VAddr vaddr) = 0;
    virtual std::uint64_t MemoryRead64(VAddr vaddr) = 0;

    // Writes through these callbacks may not be aligned.
    virtual void MemoryWrite8(VAddr vaddr, std::uint8_t value) = 0;
    virtual void MemoryWrite16(VAddr vaddr, std::uint16_t value) = 0;
    virtual void MemoryWrite32(VAddr vaddr, std::uint32_t value) = 0;
    virtual void MemoryWrite64(VAddr vaddr, std::uint64_t value) = 0;

    // Writes through these callbacks may not be aligned.
    virtual bool MemoryWriteExclusive8(VAddr /*vaddr*/, std::uint8_t /*value*/, std::uint8_t /*expected*/) { return false; }
    virtual bool MemoryWriteExclusive16(VAddr /*vaddr*/, std::uint16_t /*value*/, std::uint16_t /*expected*/) { return false; }
    virtual bool MemoryWriteExclusive32(VAddr /*vaddr*/, std::uint32_t /*value*/, std::uint32_t /*expected*/) { return false; }
    virtual bool MemoryWriteExclusive64(VAddr /*vaddr*/, std::uint64_t /*value*/, std::uint64_t /*expected*/) { return false; }

    // If this callback returns true, the JIT will assume MemoryRead* callbacks will always
    // return the same value at any point in time for this vaddr. The JIT may use this information
    // in optimizations.
    // A conservative implementation that always returns false is safe.
    virtual bool IsReadOnlyMemory(VAddr /*vaddr*/) { return false; }

    /// The interpreter must execute exactly num_instructions starting from PC.
    virtual void InterpreterFallback(VAddr pc, size_t num_instructions) = 0;

    // The block stopped before running any instructions on a guarded code page.
    virtual void FrondPageGuardExit(VAddr /*page_address*/) {}
    // A validated instruction-line entry may resume after its guard misses.
    virtual bool FrondInstructionLineMiss(VAddr address) {
        FrondPageGuardExit(address);
        return false;
    }

    // This callback is called whenever a SVC instruction is executed.
    virtual void CallSVC(std::uint32_t swi) = 0;

    virtual void ExceptionRaised(VAddr pc, Exception exception) = 0;

    virtual void InstructionSynchronizationBarrierRaised() {}

    // Frond: asked before the block at pc is compiled. Returning false compiles nothing and
    // the run goes back to the dispatcher, so the callback must halt execution then.
    virtual bool ShouldCompile(VAddr /*pc*/, bool /*thumb*/) { return true; }

    // Frond: with the compile thread on (Jit::SetCompileThread), a block ShouldCompile
    // wants is translated from a snapshot of its code taken here, on the guest thread.
    // whole asks for as much as one block can read (an earlier snapshot was too short).
    // Null compiles the block in place as before.
    virtual std::unique_ptr<CodeSnapshot> SnapshotCode(VAddr /*pc*/, bool /*thumb*/, bool /*whole*/) { return nullptr; }
    // The same for a block compiled ahead (Jit::SetCompileAhead), which the guest may never
    // run, so the callback should read no memory with side effects. The FPSCR comes from
    // the block's location descriptor. Null skips the block.
    virtual std::unique_ptr<CodeSnapshot> SnapshotCodeAhead(VAddr pc, bool thumb, bool whole, std::uint32_t /*fpscr*/) {
        return SnapshotCode(pc, thumb, whole);
    }
    // Before a block compiled off-thread is installed, on the guest thread: false drops it
    // (the code it was translated from has changed since the snapshot).
    virtual bool CodeUnchanged(CodeSnapshot& /*snapshot*/) { return true; }
    // Before that: true keeps the finished block, not installed, until its location is asked for again (its address
    // space isn't the one running).
    virtual bool FrondInstallLater(const CodeSnapshot& /*snapshot*/) { return false; }
    // The block at pc is queued for the compile thread and the run goes back to the
    // dispatcher, so the callback must halt execution, as for ShouldCompile's false.
    virtual void CompileQueued(VAddr /*pc*/, bool /*thumb*/) {}

    // Timing-related callbacks
    // ticks ticks have passed
    virtual void AddTicks(std::uint64_t ticks) = 0;
    // How many more ticks am I allowed to execute?
    virtual std::uint64_t GetTicksRemaining() = 0;
    // How many ticks should this instruction take to execute?
    std::uint64_t GetTicksForCode(bool /*is_thumb*/, VAddr /*vaddr*/, std::uint32_t /*instruction*/) override { return 1; }
};

struct UserConfig {
    UserCallbacks* callbacks;

    size_t processor_id = 0;
    ExclusiveMonitor* global_monitor = nullptr;

    /// Select the architecture version to use.
    /// There are minor behavioural differences between versions.
    ArchVersion arch_version = ArchVersion::v8;

    /// This selects other optimizations than can't otherwise be disabled by setting other
    /// configuration options. This includes:
    /// - IR optimizations
    /// - Block linking optimizations
    /// - RSB optimizations
    /// This is intended to be used for debugging.
    OptimizationFlag optimizations = all_safe_optimizations;

    bool HasOptimization(OptimizationFlag f) const {
        if (!unsafe_optimizations) {
            f &= all_safe_optimizations;
        }
        return (f & optimizations) != no_optimizations;
    }

    /// This enables unsafe optimizations that reduce emulation accuracy in favour of speed.
    /// For safety, in order to enable unsafe optimizations you have to set BOTH this flag
    /// AND the appropriate flag bits above.
    /// The prefered and tested mode for this library is with unsafe optimizations disabled.
    bool unsafe_optimizations = false;

    // Page Table
    // The page table is used for faster memory access. If an entry in the table is nullptr,
    // the JIT will fallback to calling the MemoryRead*/MemoryWrite* callbacks.
    static constexpr std::size_t PAGE_BITS = 12;
    static constexpr std::size_t NUM_PAGE_TABLE_ENTRIES = 1 << (32 - PAGE_BITS);
    std::array<std::uint8_t*, NUM_PAGE_TABLE_ENTRIES>* page_table = nullptr;
    /// Determines if the pointer in the page_table shall be offseted locally or globally.
    /// 'false' will access page_table[addr >> bits][addr & mask]
    /// 'true'  will access page_table[addr >> bits][addr]
    /// Note: page_table[addr >> bits] will still be checked to verify active pages.
    ///       So there might be wrongly faulted pages which maps to nullptr.
    ///       This can be avoided by carefully allocating the memory region.
    bool absolute_offset_page_table = false;

    /// Frond: writes always go through the MemoryWrite callbacks, the page table is only
    /// used for reads.
    bool page_table_writes_via_callbacks = false;

    /// Frond: linked blocks also check for a halt, so HaltExecution from a callback ends
    /// the run at the next branch instead of when the cycles run out.
    bool check_halt_on_link = false;

    /// Frond: the block lookup hashes a mixed key (IR::BlockKeyHash). The raw key's low bits are a word-aligned
    /// PC, the same for one PC under each FPSCR tag and mode, so a guest with many tags bunches its blocks up.
    bool frond_mixed_block_keys = false;

    /// Frond: one byte per 4 KiB page below frond_page_guard_end, per FPSCR tag.
    /// Blocks touching a guarded page exit before running and report that page.
    const std::uint8_t* frond_page_guard = nullptr;
    std::uint32_t frond_page_guard_end = 0;
    std::uint32_t frond_page_guard_fpscr = 0;

    const std::uint8_t* FrondPageGuard(std::uint32_t fpscr) const {
        const auto tag = fpscr & frond_page_guard_fpscr;
        if (!frond_page_guard || !tag)
            return nullptr;
        return frond_page_guard + (tag >> std::countr_zero(frond_page_guard_fpscr)) * (frond_page_guard_end >> 12);
    }

    /// Frond: ARM926 translations run only while their I-cache line is resident and validated.
    /// The line tag includes a valid bit. Each block and checked entry stays within one line.
    static constexpr size_t frond_instruction_lines = 1 << 16;
    const std::uint32_t* frond_instruction_line_guard = nullptr;
    // ARM926 Fast reads use only previously validated model data or primary RAM.
    const FrondArm926ReadLine* frond_arm926_read_lines = nullptr;
    const FrondArm926ReadLine* frond_arm926_write_lines = nullptr;

    static constexpr size_t FrondInstructionLineIndex(std::uint32_t pc) {
        return ((pc >> 5) * 0x9e3779b1u) >> 16;
    }
    static constexpr std::uint32_t FrondInstructionLineTag(std::uint32_t pc) {
        return (pc & ~31u) | 1;
    }
    const std::uint32_t* FrondInstructionLineGuard(std::uint32_t pc) const {
        return frond_instruction_line_guard
                 ? frond_instruction_line_guard + FrondInstructionLineIndex(pc)
                 : nullptr;
    }

    /// Frond: shared high code. Blocks at or above frond_shared_from (a power of two, 0 for off) are kept under
    /// one FPSCR tag, frond_shared_tag (bits within frond_tag_mask), whatever tag runs, so code there is compiled
    /// once for every tag. Blocks below it are kept under the tag at Jit::FrondLowTagSlot, which the owner keeps
    /// right before each Run and whenever it changes in one. Lookups (the dispatcher, the fast dispatch table and
    /// the RSB) take the tag bits by PC whatever the upper location descriptor holds, links to a PC at or above it
    /// go to the shared block, and a shared block's links to lower PCs go through the dispatcher. x64 and arm64.
    std::uint32_t frond_shared_from = 0;
    std::uint32_t frond_tag_mask = 0;
    std::uint32_t frond_shared_tag = 0;
    bool FrondShared(std::uint32_t pc) const { return frond_shared_from && pc >= frond_shared_from; }

    /// Frond: when non-zero, a block holds at most this many instructions and every block
    /// link checks the cycles left (LinkBlockFast as well as LinkBlock), so a run goes at
    /// most this many cycles, less one, past its budget. Needs enable_cycle_counting.
    /// x64 and arm64.
    std::size_t max_unchecked_instructions = 0;

    /// Frond: bit 0 of a page table entry marks the page read-only. Reads mask it off
    /// (set page_table_pointer_mask_bits to at least 1), stores to such a page go to the
    /// MemoryWrite callbacks. x64 and arm64.
    bool page_table_write_protect_bit = false;

    /// Frond: with page_table_write_protect_bit, a store that would go to its MemoryWrite callback
    /// first looks at frond_write_words[addr >> 12]. When that isn't null it points at a mask of the
    /// page's 4-byte words (16 u64, bit (addr >> 2) & 63 of entry (addr >> 8) & 15), and an aligned
    /// store of at most 32 bits to a word whose bit is clear goes to the page table's host page
    /// (frond_read_page_table on arm64) instead, as if the page were writable. The owner keeps the
    /// pointers and masks right for every store. Not with fastmem. x64 and arm64.
    const std::uint64_t* const* frond_write_words = nullptr;

    /// Frond: with page_table_write_protect_bit and the cost hint (frond_cost_hint), an aligned store of at most
    /// 32 bits whose hint entry hit or that the store thunk took, to a read-only page, looks at
    /// frond_hint_write_words[page] (by the page table's index): when that isn't null it points at a mask of
    /// the page's words as in frond_write_words, and a store to a word whose bit is clear goes to the page's
    /// host page. A store the hint leaves to its callback never stores through these, so the callback still
    /// charges it. The store thunk takes such stores as it takes stores to writable pages. Not with fastmem.
    /// x64 and arm64.
    const std::uint64_t* const* frond_hint_write_words = nullptr;

    /// Frond: the FCSE. Loads and stores to an address below 32 MiB look up the page table (and frond_write_words)
    /// at address | PID instead, PID being the FCSE PID (bits 31:25) the owner keeps at Jit::FrondFcsePidSlot, so
    /// the tables are kept by modified virtual address. The memory callbacks still get the address. Not with
    /// fastmem. The cost hint's line entries are compared and its store thunk called with the MVA too, as the
    /// owner's data cache model notes MVAs. x64, and arm64 with the split page tables.
    bool frond_fcse_mva = false;

    /// Frond: ARM LDM and STM of two words or more look up the page table once for all their words, when
    /// they are aligned and in one page. With XScale late charges, retry a refused transfer one word
    /// at a time through the page tables. Other refused transfers use callbacks. No fastmem or cost hint.
    bool frond_memory_runs = false;
    /// Frond: allow whole fixed-point calls on x64 with XScale late charges.
    bool frond_fixed_point = false;
    /// Include the short multiply routine in whole calls. Otherwise keep its inline arithmetic.
    bool frond_fixed_multiply = true;
    /// Frond: learn repeated ARM calls on Linux x64 and ARM64, including Android ARM64. The XScale late log must accept
    /// call records and release each one after applying or skipping its charges.
    bool frond_learn_calls = false;
    /// Frond: specialise repeated ARM loops on x64 with immediate XScale charges.
    bool frond_learn_loops = false;
    std::uint64_t* frond_loop_passes = nullptr;  // Optional per-JIT counter on the guest thread.

    /// Frond: keep equal-cost register SUBCC in unconditional XScale blocks.
    bool frond_subcc = false;

    /// Frond: every memory callback call from generated code stores the accessing instruction's PC first, for
    /// the callback to read (Jit::FrondAccessPcSlot). x64 and arm64.
    bool frond_access_pc = false;

    /// Frond: a data cache hint in front of every page table load and store, emitted while
    /// *frond_cost_hint_on is set when a block is compiled. frond_cost_hint points at, by
    /// byte offset: 0, 1024 load entries by VA[14:5] (the entry is va & ~31 when the line
    /// is known to hit); 4096, 2048 store entries by VA[14:4] (va & ~15 when a store there
    /// is known to hit a dirty half); 12288, the pending charge (u64); 12296, halted (u32);
    /// 12304, runBase (s64); 12312, budget (s64); 12320, 2048 join entries by VA[14:4]
    /// (va & ~15 when a store there joins a write buffer entry); 20512, their drain starts
    /// (u64). An access goes to its callback when the pending charge has reached the cycles
    /// left and halted is clear, or when its entry doesn't match. A store whose join entry
    /// matches stays in generated code when its drain start is at or after
    /// runBase - cycles left + pending and the cycles left are at most budget.
    /// A store that neither hits nor joins goes to a store thunk before its callback: 36896, 1024 page
    /// entries by VA[21:12] (va & ~0xfff, policy in bits 0-1: 1 buffered, 2 write-through, 3 write-back,
    /// drain clocks in bits 2-11); 40992, a pointer to the data cache state (lines from 0, the next write
    /// buffer slot (u32) at 4132, the bus free clock (u64) at 4136, 8 slot blocks (u32) at 4144, their drain
    /// starts (u64) at 4176); 41000, a pointer to its way index (1024 u64 candidate masks) or null. The thunk
    /// runs an XScale write buffer store there (1024 lines, 8 slots) when the page matches and is writable,
    /// the store's clock is as above with the cycles left at most budget, its line isn't cached and it
    /// doesn't stall, and updates the join entries as the callback would. Each store it takes adds one to the u64 at
    /// 41008.
    /// Needs enable_cycle_counting. x64 and arm64.
    const std::uint32_t* frond_cost_hint = nullptr;
    const bool* frond_cost_hint_on = nullptr;
    /// Frond: the data cache state's set index bits, for the thunks: 5 for 32 sets of 32 ways, 8 for 256 of 4. The
    /// way index's bucket is the set below the rest of its 10 bits, folded from the tag.
    unsigned frond_cost_set_bits = 5;
    /// Frond: false leaves out the hint's line entries: every access goes to its callback, and
    /// frond_cost_hint is still used for the pending charge and the block position.
    bool frond_cost_hint_entries = true;
    /// Frond: the lite cost model, read when a block is compiled. With it set the hint holds, by byte offset:
    /// 41016, a u32 that is nonzero while the lite model is on; 41024, 1024 load page entries by VA[21:12]
    /// (va & ~0xfff, policy in bits 0-1 as the store pages', the charge of an uncached or buffered load in
    /// bits 2-11); 45120, a u64 counting the loads the load thunk took. While the u32 is set the store thunk
    /// takes a store whose page entry matches (charge in bits 2-11) and whose page is mapped writable, in a
    /// run whose runBase is real: it takes the charge off the cycles left when they stay above the block's
    /// guard, and on a write-back page marks the store's half dirty in a line the way index finds, noting
    /// it in the store entries. Loads whose hint entry misses go to a load thunk, which takes an uncached
    /// or buffered page's charge the same way and notes a line the way index finds on a cached page. Either
    /// thunk leaves anything else to the callbacks. x64.
    const bool* frond_cost_lite = nullptr;
    /// Frond: late charges. With the cost hint on, loads and stores leave out the hint check and
    /// go straight to the page table; each one the table takes appends 8 bytes at the pointer in
    /// Jit::FrondLateLogSlot: the address (the MVA with frond_fcse_mva) and a word holding the cycles left less
    /// the block's cycles through the access plus 1 << 21, with bit 22 set for a store and bit 23 for a 64-bit
    /// access. Accesses the table refuses go to the callbacks unlogged. Read when a block is compiled.
    /// x64 and arm64 without fastmem.
    bool frond_late_log = false;
    /// Frond: with frond_late_log, the ticks are clocks << 32 | instructions (the ARM920T family's tick model), so a
    /// record's time field is taken from the cycles left's high word and the block's cycles' high word.
    bool frond_late_high_ticks = false;
    /// Frond: with frond_late_log, each block also logs the 32-byte code lines it runs from: a record at its start
    /// and at each instruction that starts a line, with the instruction's address and the cycles left less the
    /// block's cycles before it, plus 1 << 21, bits 22 and 23 both set (an instruction cache line). ARM code only.
    bool frond_late_fetch_lines = false;

    /// Frond: with the cost hint on and these set, a run stops where an interpreter that checks
    /// the cycles left before each instruction would. A block whose cycles up to its last
    /// instruction (FrondLastStart) don't fit in the cycles left ends the run at its start with
    /// frond_deadline_halt set. Each instruction after one with a memory or coprocessor access
    /// ends the run there when halt_reason has a frond_deadline_check bit set (the callback that
    /// found its charges past the deadline sets one; Jit::FrondBlockGuardNow). x64 and arm64.
    std::uint32_t frond_deadline_halt = 0;
    std::uint32_t frond_deadline_check = 0;
    /// Frond: with deadline checks, a block that doesn't fit goes to its checked version instead (a compiled
    /// tail, A32::LocationDescriptor::FrondChecked), which ends the run before the first instruction that
    /// doesn't fit. Its condition failing where the failed instructions may not fit still halts with
    /// frond_deadline_halt. x64 and arm64.
    bool frond_compiled_tails = false;
    bool FrondDeadlineChecks() const {
        return frond_deadline_halt && frond_cost_hint && frond_cost_hint_on && *frond_cost_hint_on && enable_cycle_counting;
    }

    /// Frond, arm64 only: page tables for loads and for stores, each entry the host page's
    /// address less the guest page's (page_table[addr >> 12] + addr), null where the access
    /// goes to the callbacks. With both set, arm64 reads these instead of page_table (whose
    /// write protect bit and pointer mask then don't apply there); x64 still reads page_table.
    std::array<std::uint8_t*, NUM_PAGE_TABLE_ENTRIES>* frond_read_page_table = nullptr;
    std::array<std::uint8_t*, NUM_PAGE_TABLE_ENTRIES>* frond_write_page_table = nullptr;
    /// Masks out the first N bits in host pointers from the page table.
    /// The intention behind this is to allow users of Dynarmic to pack attributes in the
    /// same integer and update the pointer attribute pair atomically.
    /// If the configured value is 3, all pointers will be forcefully aligned to 8 bytes.
    int page_table_pointer_mask_bits = 0;
    /// Determines if we should detect memory accesses via page_table that straddle are
    /// misaligned. Accesses that straddle page boundaries will fallback to the relevant
    /// memory callback.
    /// This value should be the required access sizes this applies to ORed together.
    /// To detect any access, use: 8 | 16 | 32 | 64.
    std::uint8_t detect_misaligned_access_via_page_table = 0;
    /// Determines if the above option only triggers when the misalignment straddles a
    /// page boundary.
    bool only_detect_misalignment_via_page_table_on_page_boundary = false;

    // Fastmem Pointer
    // This should point to the beginning of a 4GB address space which is in arranged just like
    // what you wish for emulated memory to be. If the host page faults on an address, the JIT
    // will fallback to calling the MemoryRead*/MemoryWrite* callbacks.
    std::optional<uintptr_t> fastmem_pointer = std::nullopt;
    /// Determines if instructions that pagefault should cause recompilation of that block
    /// with fastmem disabled.
    /// Recompiled code will use the page_table if this is available, otherwise memory
    /// accesses will hit the memory callbacks.
    bool recompile_on_fastmem_failure = true;
    // Frond A32/arm64: apply the page table alignment and cost checks. The signal
    // handler records the fault for the memory callback to finish.
    bool frond_fastmem_defer_faults = false;

    /// Determines if we should use the above fastmem_pointer for exclusive reads and
    /// writes. On x64, dynarmic currently relies on x64 cmpxchg semantics which may not
    /// provide fully accurate emulation.
    bool fastmem_exclusive_access = false;
    /// Determines if exclusive access instructions that pagefault should cause
    /// recompilation of that block with fastmem disabled. Recompiled code will use memory
    /// callbacks.
    bool recompile_on_exclusive_fastmem_failure = true;

    // Coprocessors
    std::array<std::shared_ptr<Coprocessor>, 16> coprocessors{};

    /// Frond: a bit per coprocessor whose LDC and STC take imm8 as a byte offset instead of
    /// a word offset, in the address and the base writeback (iWMMXt's coprocessor 0).
    std::uint16_t coprocessor_unscaled_offsets = 0;

    /// Frond: iWMMXt TMIA forms send two core registers to the coprocessor.
    bool iwmmxt_multiply_accumulate = false;

    /// Frond: when set, MRS SPSR, MSR SPSR and MSR CPSR writes to anything but the flags
    /// are sent to this coprocessor slot, for a privileged guest. MRS Rd, SPSR is
    /// GetOneWord (opc1 0). MSR is SendTwoWords with the value and the field mask, opc 0
    /// for CPSR and 1 for SPSR. MOVS PC, Rm and SUBS PC, Rn, #imm are SendTwoWords opc 2
    /// with the target, and the callback sets PC and CPSR. A CPSR write ends the block after
    /// the call, so the callback may change the registers and CPSR in the JIT state.
    std::optional<std::size_t> psr_coprocessor;

    /// Frond: with psr_coprocessor, an MSR CPSR that writes the control field runs in place
    /// when it changes nothing in the control byte but I and F and the word at the slot's
    /// GetOneWord opc1 1 is 0 (no interrupt waiting). Otherwise the block ends with an
    /// Interpret terminal at the MSR, whose tick the block has already counted, and 1 goes
    /// to the word at SendOneWord opc1 5 (0 when it ran in place). The in-place
    /// path also writes I and F into bytes 2 and 3 of the word at GetOneWord and SendOneWord
    /// opc1 2 (the host's own copy of them). Either way the block ends at the MSR.
    bool psr_inline_interrupt_mask = false;

    /// Frond: with psr_inline_interrupt_mask, an MSR CPSR of an immediate takes the psr_coprocessor callback and links
    /// on to the next instruction, as without it, rather than the in-place path, which ends the block at an Interpret
    /// terminal for a mode change. For a guest whose immediate MSRs mostly switch modes.
    bool psr_immediate_callback = false;

    /// Frond: a core without the Q flag (the ARM710T's ARMv4T): MSR CPSR leaves bit 27 clear.
    bool no_q_flag = false;

    /// When set to true, UserCallbacks::InstructionSynchronizationBarrierRaised will be
    /// called when an ISB instruction is executed.
    /// When set to false, ISB will be treated as a NOP instruction.
    bool hook_isb = false;

    /// Hint instructions would cause ExceptionRaised to be called with the appropriate
    /// argument.
    bool hook_hint_instructions = false;

    /// This option relates to translation. Generally when we run into an unpredictable
    /// instruction the ExceptionRaised callback is called. If this is true, we define
    /// definite behaviour for some unpredictable instructions.
    bool define_unpredictable_behaviour = false;

    /// HACK:
    /// This tells the translator a wall clock will be used, thus allowing it
    /// to avoid writting certain unnecessary code only needed for cycle timers.
    bool wall_clock_cntpct = false;

    /// This allows accurately emulating protection fault handlers. If true, we check
    /// for exit after every data memory access by the emulated program.
    bool check_halt_on_memory_access = false;

    /// This option allows you to disable cycle counting. If this is set to false,
    /// AddTicks and GetTicksRemaining are never called, and no cycle counting is done.
    bool enable_cycle_counting = true;

    /// This option relates to the CPSR.E flag. Enabling this option disables modification
    /// of CPSR.E by the emulated program, forcing it to 0.
    /// NOTE: Calling Jit::SetCpsr with CPSR.E=1 while this option is enabled may result
    ///       in unusual behavior.
    bool always_little_endian = false;

    // Fixed BE-32 data bus for ARMv3/v4. Memory callbacks receive bus-lane addresses.
    bool be32_word_invariant = false;

    // Minimum size is about 8MiB. Maximum size is about 128MiB (arm64 host) or 2GiB (x64 host).
    // Maximum size is limited by the maximum length of a x86_64 / arm64 jump.
    size_t code_cache_size = 128 * 1024 * 1024;  // bytes

    /// Internal use only
    bool very_verbose_debugging_output = false;

    // Frond: alternate frontend for synchronous, self-linked blocks.
    // ReturnToDispatch exits Run even with ticks left.
    IR::Block (*frond_translate)(IR::LocationDescriptor, UserCallbacks*) = nullptr;
};

}  // namespace A32
}  // namespace Dynarmic
