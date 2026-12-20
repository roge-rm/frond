#pragma once

#include <cstdint>

namespace Mc68349 {

struct Interrupt {
    uint8_t level{};
    uint8_t arbitration{};
    uint8_t vector{};
    bool automatic{};

    explicit operator bool() const { return level && arbitration; }
};

inline uint32_t mergeRegister(uint32_t oldValue, uint32_t value, uint32_t mask) {
    return (oldValue & ~mask) | (value & mask);
}

}  // namespace Mc68349
