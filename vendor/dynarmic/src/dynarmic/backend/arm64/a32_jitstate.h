/* This file is part of the dynarmic project.
 * Copyright (c) 2021 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include <array>

#include <mcl/stdint.hpp>

#include "dynarmic/frontend/A32/a32_location_descriptor.h"
#include "dynarmic/ir/location_descriptor.h"

namespace Dynarmic::Backend::Arm64 {

struct A32JitState {
    u32 cpsr_nzcv = 0;
    u32 cpsr_q = 0;
    u32 cpsr_jaifm = 0;
    u32 cpsr_ge = 0;

    u32 fpsr = 0;
    u32 fpsr_nzcv = 0;

    std::array<u32, 16> regs{};

    u32 upper_location_descriptor;

    alignas(16) std::array<u32, 64> ext_regs{};

    u32 exclusive_state = 0;
    bool frond_fastmem_enabled = true;
    u32 frond_block_guard = 0;  // Frond: see Jit::FrondBlockGuardNow
    u32 frond_fcse_pid = 0;  // Frond: see Jit::FrondFcsePidSlot
    u32 frond_low_tag = 0;  // Frond: see Jit::FrondLowTagSlot
    u32 frond_access_pc = 0;  // Frond: see Jit::FrondAccessPcSlot
    // Frond: A32::UserConfig::frond_cost_hint, set at each run, so blocks load it in one instruction.
    const u32* frond_cost_hint = nullptr;
    u8* frond_late_log = nullptr;  // Frond: see Jit::FrondLateLogSlot

    u32 Cpsr() const;
    void SetCpsr(u32 cpsr);

    u32 Fpscr() const;
    void SetFpscr(u32 fpscr);

    IR::LocationDescriptor GetLocationDescriptor() const {
        return IR::LocationDescriptor{regs[15] | (static_cast<u64>(upper_location_descriptor) << 32)};
    }
};

}  // namespace Dynarmic::Backend::Arm64
