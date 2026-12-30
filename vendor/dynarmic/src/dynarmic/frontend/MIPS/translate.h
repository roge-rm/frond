// SPDX-License-Identifier: 0BSD

#pragma once

#include <cstddef>

#include <mcl/stdint.hpp>

#include "dynarmic/interface/MIPS/mips.h"

namespace Dynarmic::IR {
class Block;
}

namespace Dynarmic::MIPS {

// Trace data pages start at index zero, one per step. The next two pages
// hold the actual addresses and the overwritten values, indexed by step.
inline constexpr u32 TRACE_PAGE_SIZE = 4096;
inline constexpr u32 TRACE_ADDRESSES = MAX_TRACE_STEPS * TRACE_PAGE_SIZE;
inline constexpr u32 TRACE_SAVED = TRACE_ADDRESSES + TRACE_PAGE_SIZE;

// R2 reports completion, R0 is zero when all guards pass.
bool TranslateTrace(IR::Block& block, const TraceStep* steps, std::size_t count);

// Translate a VR4131 block ending before a branch or after its delay slot.
// The caller guarantees aligned, mapped RAM accesses for every iteration.
// Discard the block on failure. A direct loop uses one tick per iteration.
// D1-D31 hold the GPRs, R0 reports taken, R1 the next PC and R2 counts iterations.
bool Translate(IR::Block& block, u32 pc, const u32* words, std::size_t count);

}  // namespace Dynarmic::MIPS
