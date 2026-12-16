#pragma once

#include <cstdint>

namespace Dynarmic::A32 {

struct FrondArm1136InstructionCache {
    static constexpr unsigned lineBits = 5;
    static constexpr unsigned count = 1u << 17;

    static constexpr unsigned Index(std::uint32_t pc) {
        return (pc >> lineBits) & (count - 1);
    }
};

}  // namespace Dynarmic::A32
