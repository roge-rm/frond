/* This file is part of the dynarmic project.
 * Copyright (c) 2016 MerryMage
 * SPDX-License-Identifier: 0BSD
 */

#pragma once

namespace Dynarmic {
namespace A32 {

// SendTwoWords opcode range for iWMMXt MCR instructions with two ARM operands.
constexpr unsigned iwmmxt_accumulate_opcode_base = 16;

enum class CoprocReg {
    C0,
    C1,
    C2,
    C3,
    C4,
    C5,
    C6,
    C7,
    C8,
    C9,
    C10,
    C11,
    C12,
    C13,
    C14,
    C15
};

}  // namespace A32
}  // namespace Dynarmic
