#ifndef FROND_OMAP2420_PERIPHERALS_H
#define FROND_OMAP2420_PERIPHERALS_H

#include <algorithm>
#include <array>
#include <cstdint>

namespace omap2420 {

inline uint64_t scale(uint64_t time, uint32_t from, uint32_t to) {
    return time / from * to + (time % from) * to / from;
}

inline uint64_t scaleCeil(uint64_t time, uint32_t from, uint32_t to) {
    return time / from * to + ((time % from) * to + from - 1) / from;
}

template <typename T>
bool reg(T& storage, bool write, uint32_t& value) {
    if (write) storage = value;
    else value = storage;
    return true;
}

struct Interrupts {
    std::array<uint32_t, 3> pending{}, software{}, mask{UINT32_MAX, UINT32_MAX, UINT32_MAX};
    std::array<uint8_t, 96> routing{};
    std::array<int, 2> active{-1, -1};
    uint32_t sysconfig = 0, protection = 0;
    bool freeze = false;

    void set(unsigned n, bool asserted) {
        const uint32_t bit = 1u << (n % 32);
        if (asserted) pending[n / 32] |= bit;
        else pending[n / 32] &= ~bit;
    }

    void select() {
        if (freeze) return;
        for (unsigned line = 0; line < active.size(); ++line) {
            if (active[line] >= 0) continue;
            unsigned best = 64;
            for (unsigned group = 0; group < pending.size(); ++group) {
                uint32_t available = (pending[group] | software[group]) & ~mask[group];
                while (available) {
                    const unsigned n = group * 32 + __builtin_ctz(available);
                    available &= available - 1;
                    const unsigned priority = routing[n] >> 2;
                    if ((routing[n] & 1) != line || priority >= best) continue;
                    best = priority;
                    active[line] = n;
                }
            }
        }
    }

    bool signal(unsigned line) const { return !freeze && active[line] >= 0; }

    bool access(unsigned offset, bool write, uint32_t& value) {
        if (offset >= 0x100 && offset < 0x280) return reg(routing[(offset - 0x100) / 4], write, value);
        if (offset >= 0x80 && offset < 0xe0) {
            const unsigned group = (offset - 0x80) / 0x20;
            const unsigned r = (offset - 0x80) % 0x20;
            uint32_t irqMask = 0;
            for (unsigned i = 0; i < 32; ++i)
                if (!(routing[group * 32 + i] & 1)) irqMask |= 1u << i;
            const uint32_t interrupts = pending[group] | software[group];
            switch (r) {
                case 0x00: if (!write) value = interrupts; return true;
                case 0x04: return reg(mask[group], write, value);
                case 0x08: if (write) mask[group] &= ~value; else value = 0; return true;
                case 0x0c: if (write) mask[group] |= value; else value = 0; return true;
                case 0x10: if (write) software[group] |= value; else value = software[group]; return true;
                case 0x14: if (write) software[group] &= ~value; else value = 0; return true;
                case 0x18: if (!write) value = interrupts & ~mask[group] & irqMask; return true;
                case 0x1c: if (!write) value = interrupts & ~mask[group] & ~irqMask; return true;
            }
        }
        switch (offset) {
            case 0x00: if (!write) value = 0x20; return true;
            case 0x10:
                if (write && (value & 2)) {
                    const auto levels = pending;
                    *this = {};
                    pending = levels;
                }
                if (write) value &= ~2u;
                return reg(sysconfig, write, value);
            case 0x14: if (!write) value = 1; return true;
            case 0x40:
            case 0x44:
                if (!write) {
                    const int n = active[(offset - 0x40) / 4];
                    value = n < 0 ? 0xffffff80u : unsigned(n);
                }
                return true;
            case 0x48:
                if (write) {
                    freeze = value & 4;
                    for (unsigned line = 0; line < active.size(); ++line)
                        if (value & (1u << line)) active[line] = -1;
                } else value = freeze ? 4 : 0;
                return true;
            case 0x4c: return reg(protection, write, value);
            case 0x50: if (!write) value = 0; return true;
            default: return false;
        }
    }
};

struct Timer {
    uint32_t config = 0, status = 0, enable = 0, wake = 0;
    uint32_t control = 0, counter = 0, load = 0, match = 0, interface = 0;
    uint64_t anchor = 0;

    uint32_t rate(uint32_t source) const {
        return control & 0x20 ? source >> (((control >> 2) & 7) + 1) : source;
    }

    void advance(uint64_t now, uint32_t cpuHz, uint32_t source) {
        if (!(control & 1)) return;
        if (!source) { anchor = now; return; }
        const unsigned hz = rate(source);
        const uint64_t elapsed = scale(now, cpuHz, hz) - scale(anchor, cpuHz, hz);
        anchor = now;
        if (!elapsed) return;
        const uint64_t untilOverflow = (uint64_t{1} << 32) - counter;
        if ((control & 0x40) && match > counter && uint64_t(match) - counter <= elapsed) status |= 1;
        if (elapsed < untilOverflow) {
            counter += elapsed;
            return;
        }
        status |= 2;
        const uint32_t reload = (control & 2) ? load : 0;
        const uint64_t period = (uint64_t{1} << 32) - reload;
        const uint64_t after = elapsed - untilOverflow;
        counter = reload + after % period;
        if ((control & 0x40) && match >= reload && uint64_t(match) - reload <= after) status |= 1;
    }

    uint64_t deadline(uint32_t cpuHz, uint32_t source) const {
        if (!(control & 1) || !source) return UINT64_MAX;
        uint64_t ticks = 0;
        if ((enable & 2) && !(status & 2)) ticks = (uint64_t{1} << 32) - counter;
        if ((control & 0x40) && (enable & 1) && !(status & 1)) {
            uint64_t untilMatch = match > counter ? uint64_t(match) - counter : 0;
            if (!untilMatch && !(control & 2 && match < load))
                untilMatch = (uint64_t{1} << 32) - counter + match - ((control & 2) ? load : 0);
            if (untilMatch && (!ticks || untilMatch < ticks)) ticks = untilMatch;
        }
        const unsigned hz = rate(source);
        return ticks ? scaleCeil(scale(anchor, cpuHz, hz) + ticks, hz, cpuHz) : UINT64_MAX;
    }

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now, uint32_t cpuHz, uint32_t source) {
        advance(now, cpuHz, source);
        switch (offset) {
            case 0x00: if (!write) value = 0x21; return true;
            case 0x10:
                if (write && (value & 2)) *this = {};
                if (write) value &= ~2u;
                return reg(config, write, value);
            case 0x14: if (!write) value = 1; return true;
            case 0x18: if (write) status &= ~value; else value = status; return true;
            case 0x1c: return reg(enable, write, value);
            case 0x20: return reg(wake, write, value);
            case 0x24: if (write && ((control ^ value) & 0x3f)) anchor = now; return reg(control, write, value);
            case 0x28: if (write) anchor = now; return reg(counter, write, value);
            case 0x2c: return reg(load, write, value);
            case 0x30: if (write) { anchor = now; counter = load; } else value = 0; return true;
            case 0x34:
            case 0x3c: if (!write) value = 0; return true;
            case 0x38: return reg(match, write, value);
            case 0x40: return reg(interface, write, value);
            default: return false;
        }
    }

    bool irq() const { return (status & enable) != 0; }
};

struct Gpio {
    uint32_t input = 0, output = 0, oe = UINT32_MAX;
    uint32_t status1 = 0, status2 = 0, enable1 = 0, enable2 = 0;
    uint32_t low = 0, high = 0, rising = 0, falling = 0;
    uint32_t sysconfig = 0, control = 0, wake = 0, debounce = 0, debounceTime = 0;

    void set(unsigned pin, bool asserted) {
        const uint32_t bit = 1u << pin;
        const uint32_t old = input;
        if (asserted) input |= bit;
        else input &= ~bit;
        const uint32_t edge = ((~old & input & rising) | (old & ~input & falling)) & bit;
        status1 |= edge;
        status2 |= edge;
    }

    uint32_t levels() const { return (input & high) | (~input & low); }
    bool out(unsigned pin) const { return (output | oe) & (1u << pin); }
    bool irq() const { return ((status1 | levels()) & enable1) != 0; }

    bool access(unsigned offset, bool write, uint32_t& value) {
        switch (offset) {
            case 0x00: if (!write) value = 0x18; return true;
            case 0x10:
                if (write && (value & 2)) {
                    const uint32_t pins = input;
                    *this = {};
                    input = pins;
                }
                if (write) value &= ~2u;
                return reg(sysconfig, write, value);
            case 0x14: if (!write) value = 1; return true;
            case 0x18: if (write) status1 &= ~value; else value = status1 | levels(); return true;
            case 0x1c: return reg(enable1, write, value);
            case 0x20: return reg(wake, write, value);
            case 0x28: if (write) status2 &= ~value; else value = status2 | levels(); return true;
            case 0x2c: return reg(enable2, write, value);
            case 0x30: return reg(control, write, value);
            case 0x34: return reg(oe, write, value);
            case 0x38: if (!write) value = (input & oe) | (output & ~oe); return true;
            case 0x3c: return reg(output, write, value);
            case 0x40: return reg(low, write, value);
            case 0x44: return reg(high, write, value);
            case 0x48: return reg(rising, write, value);
            case 0x4c: return reg(falling, write, value);
            case 0x50: return reg(debounce, write, value);
            case 0x54: return reg(debounceTime, write, value);
            case 0x60: if (write) enable1 &= ~value; else value = enable1; return true;
            case 0x64: if (write) enable1 |= value; else value = enable1; return true;
            case 0x70: if (write) enable2 &= ~value; else value = enable2; return true;
            case 0x74: if (write) enable2 |= value; else value = enable2; return true;
            case 0x80: if (write) wake &= ~value; else value = wake; return true;
            case 0x84: if (write) wake |= value; else value = wake; return true;
            case 0x90: if (write) output &= ~value; else value = output; return true;
            case 0x94: if (write) output |= value; else value = output; return true;
            default: return false;
        }
    }
};

}  // namespace omap2420

#endif
