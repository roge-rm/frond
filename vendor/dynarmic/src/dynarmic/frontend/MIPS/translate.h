// SPDX-License-Identifier: 0BSD

#pragma once

#include <cstddef>

#include <mcl/stdint.hpp>

namespace Dynarmic::IR {
class Block;
}

namespace Dynarmic::MIPS {

// Translate a VR4131 block ending before a branch or after its delay slot.
// The caller guarantees aligned, mapped RAM accesses for every iteration.
// Discard the block on failure. A direct loop uses one tick per iteration.
// D1-D31 hold the GPRs, R0 reports taken, R1 the next PC and R2 counts iterations.
bool Translate(IR::Block& block, u32 pc, const u32* words, std::size_t count);

}  // namespace Dynarmic::MIPS
