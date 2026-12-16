#ifndef FROND_OMAP3430_PERIPHERALS_H
#define FROND_OMAP3430_PERIPHERALS_H

#include "omap2420_power.h"
#include "omap3430_i2c.h"

struct Omap3430SnapshotCodec;

namespace omap3430 {

class Rx51Light final : public I2cTarget {
public:
    bool select(unsigned address, bool write) override {
        if (address != 0x29) return false;
        if (write) chip.startWrite();
        return true;
    }

    bool send(uint8_t value, uint64_t) override { chip.send(value); return true; }
    uint8_t receive(uint64_t) override { return chip.receive(); }
    void setLight(uint16_t broad, uint16_t infrared) { chip.setLight(broad, infrared); }

private:
    friend struct ::Omap3430SnapshotCodec;
    NokiaN810Tsl2563 chip;
};

class Lis302dl final : public I2cTarget {
public:
    explicit Lis302dl(uint32_t clock) : hz(clock) {}

    bool select(unsigned address, bool write) override {
        if (address != 0x1d) return false;
        first = write;
        return true;
    }

    bool send(uint8_t value, uint64_t now) override {
        if (first) {
            index = value & 0x7f;
            increment = value & 0x80;
            first = false;
            return true;
        }
        advance(now);
        const auto reg = takeIndex();
        if (reg == 0x20 || reg == 0x21 || reg == 0x22 || reg == 0x30 || reg == 0x32 || reg == 0x33 ||
            reg == 0x34 || reg == 0x36 || reg == 0x37) {
            regs[reg] = reg == 0x21 ? value & ~0x40 : value;
            resample(now);
        }
        return true;
    }

    uint8_t receive(uint64_t now) override {
        advance(now);
        const auto reg = takeIndex();
        if (reg == 0x0f) return 0x3b;
        if (reg == 0x27) return powered() ? 0x08 | (regs[0x20] & 7) : 0;
        if (reg == 0x29 || reg == 0x2b || reg == 0x2d) return sample((reg - 0x29) / 2);
        if (reg == 0x31 || reg == 0x35) {
            auto& sensor = events[(reg - 0x31) / 4];
            const auto result = sensor.source;
            if (regs[reg - 1] & 0x40) {
                sensor.source = 0;
                sensor.deadline = UINT64_MAX;
            }
            return result;
        }
        return regs[reg];
    }

    void setAcceleration(const std::array<int, 3>& milliG, uint64_t now) {
        axes = milliG;
        resample(now);
    }

    bool interrupt(unsigned pin) const {
        const auto route = (regs[0x22] >> (3 * pin)) & 7;
        const bool active = ((route & 1) && events[0].source) || ((route & 2) && events[1].source);
        return (route < 4 && active) != bool(regs[0x22] & 0x80);
    }

    uint64_t deadline() const { return std::min(events[0].deadline, events[1].deadline); }

    void advance(uint64_t now) {
        for (auto& event : events) {
            if (now < event.deadline) continue;
            event.source = event.pending | 0x40;
            event.deadline = UINT64_MAX;
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    struct Event {
        uint64_t deadline = UINT64_MAX;
        uint8_t source = 0, pending = 0;
    };

    bool powered() const { return regs[0x20] & 0x40; }

    int sample(unsigned axis) const {
        if (!powered() || !(regs[0x20] & (1u << axis))) return 0;
        const int units = regs[0x20] & 0x20 ? 72 : 18;
        const int test = regs[0x20] & 0x10 ? 12 : regs[0x20] & 8 ? -12 : 0;
        return std::clamp(axes[axis] / units + (axis == 0 ? -test : test), -128, 127);
    }

    unsigned takeIndex() {
        const auto reg = index;
        if (increment) index = (index + 1) & 0x7f;
        return reg;
    }

    void resample(uint64_t now) {
        for (unsigned i = 0; i < events.size(); ++i) {
            auto& event = events[i];
            const unsigned reg = 0x30 + 4 * i;
            const unsigned config = regs[reg], threshold = regs[reg + 2] & 0x7f;
            const unsigned enabled = config & 63;
            unsigned conditions = 0;
            if (powered() && enabled) {
                for (unsigned axis = 0; axis < 3; ++axis) {
                    const int value = sample(axis);
                    if (value > int(threshold)) conditions |= 2u << (axis * 2);
                    if (value < -int(threshold)) conditions |= 1u << (axis * 2);
                }
            }
            conditions &= enabled;
            if (!conditions || (config & 0x80 && conditions != enabled)) {
                event.deadline = UINT64_MAX;
                if (!(config & 0x40) || !powered()) event.source = 0;
            } else if (!event.source && (event.deadline == UINT64_MAX || conditions != event.pending)) {
                const unsigned rate = regs[0x20] & 0x80 ? 400 : 100;
                event.deadline = now + uint64_t(regs[reg + 3] + 1) * hz / rate;
                event.pending = conditions;
            }
        }
    }

    std::array<uint8_t, 128> regs{};
    std::array<int, 3> axes{0, 0, 1000};
    std::array<Event, 2> events{};
    uint32_t hz;
    unsigned index = 0;
    bool first = false, increment = false;
};

class Lp5523 final : public I2cTarget {
public:
    explicit Lp5523(uint32_t clock) : hz(clock) {}

    void setEnabled(bool on) {
        if (!on && enabled) reset();
        enabled = on;
    }

    bool select(unsigned address, bool write) override {
        if (address != 0x32 || !enabled) return false;
        first = write;
        return true;
    }

    bool send(uint8_t value, uint64_t now) override {
        if (first) {
            pointer = value;
            first = false;
            return true;
        }
        advance(now);
        const auto reg = takeRegister();
        if (reg == 0x3d && value == 0xff) {
            reset();
            return true;
        }
        if (reg >= 0x50 && reg < 0x70) {
            if (regs[0x4f] < 6) program[regs[0x4f] * 32 + reg - 0x50] = value;
            return true;
        }
        if (reg == 0x3a || reg == 0x42) return true;
        regs[reg] = value;
        if (reg == 0 || reg == 1 || (reg >= 0x4c && reg <= 0x4e)) {
            for (unsigned engine = 0; engine < engines.size(); ++engine) {
                auto& e = engines[engine];
                const unsigned shift = 4 - engine * 2;
                const bool run = (regs[0] & 0x40) && ((regs[0] >> shift) & 3) == 2 &&
                                 ((regs[1] >> shift) & 3) == 2;
                if (!run) {
                    e.running = false;
                    e.waiting = 0;
                    e.deadline = UINT64_MAX;
                } else if (!e.running) {
                    e.loops.fill(0);
                    e.rampLeft = 0;
                    e.running = true;
                    e.pc = regs[0x4c + engine] & 0x7f;
                    e.deadline = now + clocks(16);
                }
            }
        }
        if (reg == 0x41) {
            regs[0x3a] &= 0x7f;
            finishTest = (value & 0x80) ? now + clocks(89) : UINT64_MAX;
        }
        return true;
    }

    uint8_t receive(uint64_t now) override {
        advance(now);
        const auto reg = takeRegister();
        if (reg == 0x3a) {
            const uint8_t status = regs[reg] | ((regs[0x36] & 3) ? 8 : 0);
            regs[reg] &= 0xf8;
            return status;
        }
        if (reg >= 0x50 && reg < 0x70)
            return regs[0x4f] < 6 ? program[regs[0x4f] * 32 + reg - 0x50] : 0;
        if (reg >= 0x37 && reg <= 0x39) return engines[reg - 0x37].pc;
        return regs[reg];
    }

    bool irq() const { return regs[0x3a] & 7; }

    uint8_t brightness(unsigned channel) const {
        const unsigned mask = (regs[4] << 8) | regs[5];
        return (regs[0] & 0x40) && (mask & (1u << channel)) ? regs[0x16 + channel] : 0;
    }

    uint64_t deadline() const {
        return std::min({finishTest, engines[0].deadline, engines[1].deadline, engines[2].deadline});
    }

    void advance(uint64_t now) {
        for (;;) {
            auto next = std::min_element(engines.begin(), engines.end(),
                                         [](const auto& a, const auto& b) { return a.deadline < b.deadline; });
            if (next->deadline > now) break;
            step(*next, next - engines.begin());
        }
        if (finishTest <= now) {
            finishTest = UINT64_MAX;
            regs[0x42] = 128;
            regs[0x3a] |= 0x80;
        }
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    struct Engine {
        uint64_t deadline = UINT64_MAX;
        unsigned pc = 0, muxStart = 0, muxEnd = 0, muxIndex = 0, ledMask = 0;
        std::array<uint8_t, 96> loops{};
        unsigned rampLeft = 0, rampTicks = 0;
        int rampDirection = 0;
        unsigned triggered = 0, waiting = 0;
        uint64_t waitUntil = 0;
        bool running = false;
    };

    uint64_t clocks(unsigned steps) const { return (uint64_t(steps) * hz + 32767) / 32768; }

    void reset() {
        regs.fill(0);
        program.fill(0);
        engines = {};
        finishTest = UINT64_MAX;
    }

    unsigned takeRegister() {
        const unsigned reg = pointer;
        if (regs[0x36] & 0x40) ++pointer;
        return reg;
    }

    unsigned word(unsigned address) const {
        if (address >= program.size() / 2) return 0;
        return unsigned(program[address * 2]) << 8 | program[address * 2 + 1];
    }

    void step(Engine& e, unsigned index) {
        if (e.rampLeft) {
            for (unsigned channel = 0; channel < 9; ++channel) {
                if (!(e.ledMask & (1u << channel))) continue;
                auto& pwm = regs[0x16 + channel];
                pwm = std::clamp(int(pwm) + e.rampDirection, 0, 255);
            }
            if (--e.rampLeft) {
                e.deadline += clocks(e.rampTicks);
                return;
            }
        }
        const unsigned pc = e.pc;
        if (pc >= program.size() / 2) {
            e.deadline = UINT64_MAX;
            return;
        }
        const unsigned op = word(e.pc++);
        unsigned ticks = 16;
        if ((op & 0xe7ff) == 0xc000) {
            if (op & 0x1000) regs[0x3a] |= 1u << index;
            if (op & 0x0800) {
                e.pc = regs[0x4c + index] & 0x7f;
                regs[0x48 + index] = 0;
                for (unsigned channel = 0; channel < 9; ++channel)
                    if (e.ledMask & (1u << channel)) regs[0x16 + channel] = 0;
            }
            e.deadline = UINT64_MAX;
            return;
        }
        if (op == 0xc400) regs[0x3a] |= 1u << index;
        else if ((op & 0xff80) == 0x9e00) e.muxStart = op & 0x7f;
        else if ((op & 0xff80) == 0x9c80) e.muxEnd = op & 0x7f;
        else if ((op & 0xff80) == 0x9c00 || (op & 0xff80) == 0x9f80) {
            e.muxIndex = op & 0x7f;
            if ((op & 0xff80) == 0x9c00) e.muxStart = e.muxIndex;
            e.ledMask = word(e.muxIndex);
        } else if ((op & 0xff80) == 0x9d00) {
            const unsigned channel = op & 0x7f;
            e.ledMask = channel && channel <= 9 ? 1u << (channel - 1) : 0;
        } else if (op == 0x9d80 || op == 0x9dc0 || op == 0x9d81 || op == 0x9dc1) {
            const bool prev = op & 0x40;
            if (prev) e.muxIndex = e.muxIndex <= e.muxStart ? e.muxEnd : e.muxIndex - 1;
            else e.muxIndex = e.muxIndex >= e.muxEnd ? e.muxStart : e.muxIndex + 1;
            if (!(op & 1)) e.ledMask = word(e.muxIndex);
        } else if ((op & 0xff00) == 0x4000) {
            for (unsigned channel = 0; channel < 9; ++channel)
                if (e.ledMask & (1u << channel)) regs[0x16 + channel] = op;
        } else if (!op) e.pc = regs[0x4c + index] & 0x7f;
        else if (!(op & 0x8000)) {
            // Stock Maemo uses zero in the step field. Treat it as one tick.
            ticks = std::max(1u, (op >> 9) & 31) * (op & 0x4000 ? 512 : 16);
            e.rampLeft = op & 255;
            e.rampTicks = ticks;
            e.rampDirection = op & 0x100 ? -1 : 1;
        } else if ((op & 0xe000) == 0xa000) {
            const unsigned count = (op >> 7) & 63;
            if (!count || e.loops[pc]++ < count) e.pc = (regs[0x4c + index] & 0x7f) + (op & 0x7f);
            else e.loops[pc] = 0;
        } else if ((op & 0xe000) == 0xe000) {
            const unsigned send = (op >> 1) & 7;
            for (unsigned target = 0; target < engines.size(); ++target) {
                if (!(send & (1u << target))) continue;
                auto& recipient = engines[target];
                recipient.triggered |= 1u << index;
                if (recipient.waiting && (recipient.triggered & recipient.waiting) == recipient.waiting) {
                    recipient.deadline = std::max(e.deadline, recipient.waitUntil);
                    recipient.triggered &= ~recipient.waiting;
                    recipient.waiting = 0;
                }
            }
            const unsigned wait = ((op >> 7) & 7) | ((op & 0x1000) ? 8 : 0);
            if ((e.triggered & wait) != wait) {
                e.waiting = wait;
                e.waitUntil = e.deadline + clocks(ticks);
                e.deadline = UINT64_MAX;
                return;
            }
            e.triggered &= ~wait;
        } else {
            e.deadline = UINT64_MAX;
            return;
        }
        e.deadline += clocks(ticks);
    }

    std::array<uint8_t, 256> regs{};
    std::array<uint8_t, 192> program{};
    std::array<Engine, 3> engines{};
    uint64_t finishTest = UINT64_MAX;
    uint32_t hz;
    uint8_t pointer = 0;
    bool enabled = false, first = false;
};

}  // namespace omap3430

#endif
