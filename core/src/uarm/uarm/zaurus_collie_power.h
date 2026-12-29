#ifndef FROND_ZAURUS_COLLIE_POWER_H
#define FROND_ZAURUS_COLLIE_POWER_H

#include <algorithm>
#include <cstdint>

namespace zaurus {

// Stock converts AD1 to centivolts by multiplying by 660/1024.
constexpr uint16_t collieMainBatteryAdc(unsigned percent) {
    constexpr unsigned voltage[] = {356, 391, 403, 411, 417};
    const unsigned step = std::min(percent, 100u) / 25;
    const unsigned rest = percent % 25;
    const unsigned centivolts = step == 4 ? voltage[4] :
        voltage[step] + ((voltage[step + 1] - voltage[step]) * rest + 12) / 25;
    return (centivolts * 1024 + 659) / 660;
}

// The stock off setting keeps the clock enabled but sets the duty to zero.
constexpr unsigned collieFrontlight(uint16_t control, uint16_t duty) {
    return control & 0x8000 ? std::min<unsigned>(duty, 255) : 0;
}

}  // namespace zaurus

#endif
