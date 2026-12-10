/* This file is part of the dynarmic project.
 * Copyright (c) 2022 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

#include "dynarmic/backend/arm64/a32_address_space.h"
#include "dynarmic/backend/arm64/a32_jitstate.h"

namespace Dynarmic::Backend::Arm64 {

class A32Core final {
public:
    explicit A32Core(const A32::UserConfig&) {}

    HaltReason Run(A32AddressSpace& process, A32JitState& thread_ctx, volatile u32* halt_reason) {
        process.FrondFixTag(thread_ctx);
        const auto location_descriptor = thread_ctx.GetLocationDescriptor();
        const auto entry_point = process.GetForRun(location_descriptor);
#ifdef __ANDROID__
        ExceptionHandler::ScopedExecution signal_scope{process.exception_handler, process.conf.fastmem_pointer.has_value() && thread_ctx.frond_fastmem_enabled};
#endif
        return process.prelude_info.run_code(entry_point, &thread_ctx, halt_reason);
    }

    HaltReason Step(A32AddressSpace& process, A32JitState& thread_ctx, volatile u32* halt_reason) {
        process.FrondFixTag(thread_ctx);
        const auto location_descriptor = A32::LocationDescriptor{thread_ctx.GetLocationDescriptor()}.SetSingleStepping(true);
        const auto entry_point = process.GetOrEmitInPlace(location_descriptor);
#ifdef __ANDROID__
        ExceptionHandler::ScopedExecution signal_scope{process.exception_handler, process.conf.fastmem_pointer.has_value() && thread_ctx.frond_fastmem_enabled};
#endif
        return process.prelude_info.step_code(entry_point, &thread_ctx, halt_reason);
    }
};

}  // namespace Dynarmic::Backend::Arm64
