/* This file is part of the dynarmic project.
 * Copyright (c) 2021 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#include <memory>
#include <mutex>
#include <unordered_map>

#include <boost/icl/interval_set.hpp>
#include <mcl/assert.hpp>
#include <mcl/scope_exit.hpp>
#include <mcl/stdint.hpp>

#include "dynarmic/backend/arm64/a32_address_space.h"
#include "dynarmic/backend/arm64/a32_core.h"
#include "dynarmic/backend/arm64/a32_jitstate.h"
#include "dynarmic/common/atomic.h"
#include "dynarmic/frontend/A32/translate/a32_translate.h"
#include "dynarmic/interface/A32/a32.h"

namespace Dynarmic::A32 {

using namespace Backend::Arm64;

struct Jit::Impl final {
    Impl(Jit* jit_interface, A32::UserConfig conf)
            : jit_interface(jit_interface)
            , conf(conf)
            , current_address_space(conf)
            , core(conf) {}

    HaltReason Run() {
        ASSERT(!jit_interface->is_executing);
        PerformRequestedCacheInvalidation(static_cast<HaltReason>(Atomic::Load(&halt_reason)));

        jit_interface->is_executing = true;
        SCOPE_EXIT {
            jit_interface->is_executing = false;
        };

        current_address_space.InstallCompiled(false);
        current_state.frond_cost_hint = conf.frond_cost_hint;
        HaltReason hr = core.Run(current_address_space, current_state, &halt_reason);

        PerformRequestedCacheInvalidation(hr);
        if (!fastmem_blocks.empty()) {
            current_address_space.InvalidateFastmemBlocks(fastmem_blocks);
            fastmem_blocks.clear();
        }

        return hr;
    }

    HaltReason Step() {
        ASSERT(!jit_interface->is_executing);
        PerformRequestedCacheInvalidation(static_cast<HaltReason>(Atomic::Load(&halt_reason)));

        jit_interface->is_executing = true;
        SCOPE_EXIT {
            jit_interface->is_executing = false;
        };

        current_state.frond_cost_hint = conf.frond_cost_hint;
        HaltReason hr = core.Step(current_address_space, current_state, &halt_reason);

        PerformRequestedCacheInvalidation(hr);
        if (!fastmem_blocks.empty()) {
            current_address_space.InvalidateFastmemBlocks(fastmem_blocks);
            fastmem_blocks.clear();
        }

        return hr;
    }

    void ClearCache() {
        std::unique_lock lock{invalidation_mutex};
        invalidate_entire_cache = true;
        HaltExecution(HaltReason::CacheInvalidation);
    }

    bool HasCodeIn(std::uint32_t start_address, std::size_t length) {
        return current_address_space.HasCodeIn(start_address, static_cast<u32>(start_address + length - 1));
    }

    void CodeWords(std::uint32_t page_base, std::uint64_t* words) {
        ASSERT(!jit_interface->is_executing);
        PerformRequestedCacheInvalidation(static_cast<HaltReason>(Atomic::Load(&halt_reason)));
        current_address_space.CodeWords(page_base, words);
    }

    void InvalidateCacheRange(std::uint32_t start_address, std::size_t length) {
        std::unique_lock lock{invalidation_mutex};
        invalid_cache_ranges.add(boost::icl::discrete_interval<u32>::closed(start_address, static_cast<u32>(start_address + length - 1)));
        HaltExecution(HaltReason::CacheInvalidation);
    }

    void Reset() {
        const bool fastmem_enabled = current_state.frond_fastmem_enabled;
        current_state = {};
        current_state.frond_fastmem_enabled = fastmem_enabled;
    }

    bool FrondFastmemFaultPending() const {
        return current_address_space.HasFrondFastmemFault();
    }

    FastmemFault FrondFastmemFaultSlow(bool unmapped) {
        const auto marker = current_address_space.TakeFrondFastmemFault();
        if (!marker) return FastmemFault::None;
        if (!current_address_space.ShouldFastmem(*marker)) return FastmemFault::AlreadySlow;

        // RAM pages can be refilled after translation or write-protection changes.
        constexpr unsigned fault_cap = 32;
        if (!unmapped && ++fastmem_retries[*marker] < fault_cap) return FastmemFault::Retry;

        fastmem_retries.erase(*marker);
        current_address_space.MarkDoNotFastmem(*marker);
        // Apply after the current run's normal exit, so a host fault does not cut the guest slice short.
        fastmem_blocks.insert(std::get<0>(*marker));
        return unmapped ? FastmemFault::Unmapped : FastmemFault::Capped;
    }

    void FrondDisableFastmem() {
        if (!current_state.frond_fastmem_enabled) return;
        current_state.frond_fastmem_enabled = false;
        current_address_space.DisableFrondFastmem();
        ClearCache();
    }

    void HaltExecution(HaltReason hr) {
        Atomic::Or(&halt_reason, static_cast<u32>(hr));
        Atomic::Barrier();
    }

    void ClearHalt(HaltReason hr) {
        // Frond: the run's exit already cleared every reason, so this nearly always finds
        // nothing to clear; skip the atomic and the barrier then.
        if ((Atomic::Load(&halt_reason) & static_cast<u32>(hr)) == 0) {
            return;
        }
        Atomic::And(&halt_reason, ~static_cast<u32>(hr));
        Atomic::Barrier();
    }

    std::array<std::uint32_t, 16>& Regs() {
        return current_state.regs;
    }

    const std::array<std::uint32_t, 16>& Regs() const {
        return current_state.regs;
    }

    std::array<std::uint32_t, 64>& ExtRegs() {
        return current_state.ext_regs;
    }

    const std::array<std::uint32_t, 64>& ExtRegs() const {
        return current_state.ext_regs;
    }

    std::uint32_t Cpsr() const {
        return current_state.Cpsr();
    }

    void SetCpsr(std::uint32_t value) {
        current_state.SetCpsr(value);
    }

    std::uint32_t Fpscr() const {
        return current_state.Fpscr();
    }

    void SetFpscr(std::uint32_t value) {
        current_state.SetFpscr(value);
    }

    void ClearExclusiveState() {
        current_state.exclusive_state = false;
    }

    void SetCompileThread(Jit::CompileThread mode) {
        ASSERT(!jit_interface->is_executing);
        current_address_space.SetCompileThread(mode);
    }

    void SetCompileAhead(unsigned depth) {
        current_address_space.SetCompileAhead(depth);
    }

    Jit::CompileStats GetCompileStats() const {
        return current_address_space.GetCompileStats();
    }

    u32 FrondBlockGuardNow() const {
        return current_state.frond_block_guard;
    }
    const u32* FrondAccessPcSlot() const { return &current_state.frond_access_pc; }

    // Frond: the generated code keeps it in the cost hint's word at 12300 (FrondCyclesNow).
    u32 FrondCyclesInBlockNow() const {
        return conf.frond_cost_hint ? conf.frond_cost_hint[12300 / 4] : 0;
    }

    s64 TicksRemainingNow() const {
        return current_address_space.TicksRemainingNow();
    }

    void FrondChargeTicks(s64 ticks) {
        current_address_space.FrondChargeTicks(ticks);
    }

    Jit::FrondLiveState FrondLiveStateNow() {
        return {current_address_space.FrondTicksPtr(), conf.frond_cost_hint ? &conf.frond_cost_hint[12300 / 4] : nullptr,
                &current_state.frond_block_guard};
    }
    u32* FrondFcsePidSlot() { return &current_state.frond_fcse_pid; }
    u8** FrondLateLogSlot() { return &current_state.frond_late_log; }
    u32* FrondLowTagSlot() { return &current_state.frond_low_tag; }

    void DumpDisassembly() const {
        ASSERT_FALSE("Unimplemented");
    }

private:
    void PerformRequestedCacheInvalidation(HaltReason hr) {
        if (Has(hr, HaltReason::CacheInvalidation)) {
            std::unique_lock lock{invalidation_mutex};
            ClearHalt(HaltReason::CacheInvalidation);

            if (invalidate_entire_cache) {
                current_address_space.ClearCacheLocked();

                invalidate_entire_cache = false;
                invalid_cache_ranges.clear();
                return;
            }

            if (!invalid_cache_ranges.empty()) {
                current_address_space.InvalidateCacheRanges(invalid_cache_ranges);

                invalid_cache_ranges.clear();
                return;
            }
        }
    }

    Jit* jit_interface;
    A32::UserConfig conf;
    A32JitState current_state{};
    A32AddressSpace current_address_space;
    A32Core core;

    volatile u32 halt_reason = 0;

    std::mutex invalidation_mutex;
    boost::icl::interval_set<u32> invalid_cache_ranges;
    bool invalidate_entire_cache = false;
    tsl::robin_set<IR::LocationDescriptor> fastmem_blocks;
    std::unordered_map<DoNotFastmemMarker, unsigned, DoNotFastmemMarkerHash> fastmem_retries;
};

Jit::Jit(UserConfig conf)
        : impl(std::make_unique<Impl>(this, conf)) {
    // Frond: the decoder tables are built here, so the first compile doesn't stall.
    PrepareDecoders();
}

Jit::~Jit() = default;

bool Jit::FrondFastmemFaultPending() const {
    return impl->FrondFastmemFaultPending();
}

Jit::FastmemFault Jit::FrondFastmemFaultSlow(bool unmapped) {
    return impl->FrondFastmemFaultSlow(unmapped);
}

void Jit::FrondDisableFastmem() {
    impl->FrondDisableFastmem();
}

HaltReason Jit::Run() {
    return impl->Run();
}

HaltReason Jit::Step() {
    return impl->Step();
}

void Jit::ClearCache() {
    impl->ClearCache();
}

void Jit::InvalidateCacheRange(std::uint32_t start_address, std::size_t length) {
    impl->InvalidateCacheRange(start_address, length);
}

bool Jit::HasCodeIn(std::uint32_t start_address, std::size_t length) {
    return impl->HasCodeIn(start_address, length);
}

void Jit::CodeWords(std::uint32_t page_base, std::uint64_t* words) {
    impl->CodeWords(page_base, words);
}

void Jit::Reset() {
    impl->Reset();
}

void Jit::HaltExecution(HaltReason hr) {
    impl->HaltExecution(hr);
}

void Jit::ClearHalt(HaltReason hr) {
    impl->ClearHalt(hr);
}

std::array<std::uint32_t, 16>& Jit::Regs() {
    return impl->Regs();
}

const std::array<std::uint32_t, 16>& Jit::Regs() const {
    return impl->Regs();
}

std::array<std::uint32_t, 64>& Jit::ExtRegs() {
    return impl->ExtRegs();
}

const std::array<std::uint32_t, 64>& Jit::ExtRegs() const {
    return impl->ExtRegs();
}

std::uint32_t Jit::Cpsr() const {
    return impl->Cpsr();
}

void Jit::SetCpsr(std::uint32_t value) {
    impl->SetCpsr(value);
}

std::uint32_t Jit::Fpscr() const {
    return impl->Fpscr();
}

void Jit::SetFpscr(std::uint32_t value) {
    impl->SetFpscr(value);
}

void Jit::ClearExclusiveState() {
    impl->ClearExclusiveState();
}

void Jit::DumpDisassembly() const {
    impl->DumpDisassembly();
}

void Jit::SetCompileThread(CompileThread mode) {
    impl->SetCompileThread(mode);
}

void Jit::SetCompileAhead(unsigned depth) {
    impl->SetCompileAhead(depth);
}

Jit::CompileStats Jit::GetCompileStats() const {
    return impl->GetCompileStats();
}

std::int64_t Jit::TicksRemainingNow() const {
    return impl->TicksRemainingNow();
}

void Jit::FrondChargeTicks(std::int64_t ticks) {
    impl->FrondChargeTicks(ticks);
}

Jit::FrondLiveState Jit::FrondLiveStateNow() {
    return impl->FrondLiveStateNow();
}

std::uint32_t* Jit::FrondFcsePidSlot() {
    return impl->FrondFcsePidSlot();
}

std::uint8_t** Jit::FrondLateLogSlot() {
    return impl->FrondLateLogSlot();
}

std::uint32_t* Jit::FrondLowTagSlot() {
    return impl->FrondLowTagSlot();
}

const std::uint32_t* Jit::FrondAccessPcSlot() {
    return impl->FrondAccessPcSlot();
}

std::uint32_t Jit::FrondBlockGuardNow() const {
    return impl->FrondBlockGuardNow();
}

std::uint32_t Jit::FrondCyclesInBlockNow() const {
    return impl->FrondCyclesInBlockNow();
}

}  // namespace Dynarmic::A32
