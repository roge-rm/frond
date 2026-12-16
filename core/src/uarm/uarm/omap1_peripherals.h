#ifndef FROND_OMAP1_PERIPHERALS_H
#define FROND_OMAP1_PERIPHERALS_H

#include <array>
#include <cstdint>
#include <new>

#include "memory_buffer.h"

namespace omap1 {

struct BoardMemory {
    explicit BoardMemory(uint32_t size) {
        if (!memoryBufferAllocate(&data, size)) throw std::bad_alloc();
    }
    ~BoardMemory() { memoryBufferRelease(&data); }
    MemoryBuffer data{};
};

struct Timer {
    unsigned control = 0;
    uint32_t load = 0;
    uint64_t deadline = 0;

    uint64_t period(unsigned rate) const { return (uint64_t(load) + 1) * rate; }

    void setControl(unsigned value, unsigned runMask, unsigned rate, uint64_t now) {
        if ((value & runMask) != runMask) {
            deadline = 0;
        } else if (!deadline || value != control) {
            deadline = now + period(rate);
        }
        control = value;
    }

    uint32_t read(uint64_t now, unsigned rate) const {
        return deadline > now ? (deadline - now - 1) / rate : 0;
    }

    bool expire(uint64_t now, unsigned reloadMask, unsigned rate) {
        if (!deadline || now < deadline) return false;
        if (control & reloadMask) {
            deadline += (1 + (now - deadline) / period(rate)) * period(rate);
        } else {
            control &= ~1u;
            deadline = 0;
        }
        return true;
    }
};

// Each level latches IRQ and FIQ selections independently until NEW*AGR.
struct Interrupts {
    uint32_t pending = 0, mask = UINT32_MAX;
    std::array<uint32_t, 32> level{};
    std::array<int, 2> active{-1, -1};

    void select() {
        const uint32_t eligible = pending & ~mask;
        if (!eligible) return;
        for (unsigned line = 0; line < active.size(); ++line) {
            if (active[line] >= 0) continue;
            unsigned best = 32;
            for (unsigned n = 0; n < level.size(); ++n) {
                if (!(eligible & (1u << n)) || (level[n] & 1) != line) continue;
                unsigned priority = (level[n] >> 2) & 31;
                if (priority >= best) continue;
                best = priority;
                active[line] = n;
            }
        }
    }

    bool access(unsigned offset, bool write, uint32_t& value) {
        if (offset >= 0x1c && offset < 0x9c) {
            auto& reg = level[(offset - 0x1c) / 4];
            if (write) reg = value & 0x7f;
            else value = reg;
            return true;
        }
        switch (offset) {
            case 0x00:
                if (write) pending &= value;
                else value = pending;
                return true;
            case 0x04:
                if (write) mask = value;
                else value = mask;
                return true;
            case 0x10:
            case 0x14: {
                if (write) return false;
                const int source = active[(offset - 0x10) / 4];
                value = source < 0 ? 0 : unsigned(source);
                if (source >= 0) pending &= ~(1u << source);
                return true;
            }
            case 0x18:
                if (write) {
                    for (unsigned line = 0; line < active.size(); ++line)
                        if (value & (1u << line)) active[line] = -1;
                } else value = 0;
                return true;
            case 0x9c:
                if (write) pending |= value;
                else value = 0;
                return true;
            default:
                return false;
        }
    }
};

template <typename T>
bool readWrite(T& reg, bool write, uint32_t& value) {
    if (write) reg = value;
    else value = reg;
    return true;
}

}  // namespace omap1

#endif
