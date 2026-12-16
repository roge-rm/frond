#pragma once

#include <cstdint>

namespace Dynarmic::A32 {

struct FrondArm926ReadLine {
    static constexpr unsigned count = 1024;
    static constexpr unsigned dirtyOffset = 32;  // From the start of the cached words.
    static unsigned index(std::uint32_t va) { return (va >> 5) & (count - 1); }

    // This points at the real cache words until the owning line is displaced.
    std::uint64_t key = ~std::uint64_t{0};
    const std::uint8_t* bytes = nullptr;
};

}  // namespace Dynarmic::A32
