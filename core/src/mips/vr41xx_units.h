#pragma once
#include <initializer_list>
#include <cstring>

#include "MipsCpu.h"

class Vr41xxUnits {
  public:
    static constexpr uint32_t base = 0x0f000000;
    explicit Vr41xxUnits(MipsChip chip);
    bool read(uint32_t pa, unsigned size, uint64_t& v) const;
    bool write(uint32_t pa, unsigned size, uint64_t v);
    void gpio(unsigned bit, bool high);
    void advance(MipsCpu& cpu, uint32_t clocks);
    unsigned beforeRtcTick() const { return (hz - phase - 1) / 32768; }
    unsigned beforeRtcEvent(bool group) const {
        if (!group || !vr4131) return beforeRtcTick();
        return (uint64_t(rtcTicks) * hz - phase - 1) / 32768;
    }
    unsigned masterTicks(unsigned clocks) const {
        return (master + clocks) / ((regs[0x15] & 7) * (regs[0x15] & 16 ? 16 : 8));
    }
    // PClocks strictly before the next RTC boundary, Compare match or VTClock expiry.
    unsigned clockBudget(const MipsCpu& cpu, bool group = false) const {
        if (irqDirty) return 0;
        unsigned div = regs[0x15] & 7;
        auto compare = uint32_t(cpu.cp0.reg[11] - cpu.cp0.reg[9]);
        uint64_t edge = uint64_t(compare) * div * (regs[0x15] & 16 ? 16 : 8);
        if (get(0x120,4) & 0x1ffffff) {
            uint64_t vt = (get(0x124,4) + master / div) * div;
            if (vt < edge) edge = vt;
        }
        if (edge <= master) return 0;
        auto clocks = edge - master - 1;
        auto rtc = beforeRtcEvent(group);
        return clocks < rtc ? unsigned(clocks) : rtc;
    }
    bool quiet(const MipsCpu& cpu, unsigned clocks, bool group = false) const {
        if (irqDirty || clocks > beforeRtcEvent(group)) return false;
        auto compare = uint32_t(cpu.cp0.reg[11] - cpu.cp0.reg[9]);
        if (compare <= masterTicks(clocks)) return false;
        if (!(get(0x120,4) & 0x1ffffff)) return true;
        unsigned div = regs[0x15] & 7;
        return get(0x124,4) > (master + clocks) / div - master / div;
    }
    uint64_t alarmTicks() const { return (get(0x108,6) - elapsed()) & ((1ull << 48) - 1); }
    void forwardTicks(uint64_t ticks) { tick(ticks); }
    bool wakeAlarm(MipsCpu& cpu);
    uint32_t hz;
    uint64_t elapsed() const { return get(0x100, 6); }

    void restart(MipsCpu& cpu, bool resetSwitch);
    void resetCpu(MipsCpu& cpu) const;
    unsigned vtDiv() const { return regs[0x15] & 7; }
    template<class A> void state(A& a) {
        a.Fixed32(hz).DoBuffer(regs, sizeof regs).Do64(phase).Do32(master)
            .DoBuffer(divisor, sizeof divisor).Require(phase < hz && (regs[0x15] & 7) >= 2 && (regs[0x15] & 7) <= 6, "RTC phase");
        if constexpr (A::loading) {
            irqDirty = true;
            rtcTicks = nextRtcEvent();
        }
    }

  private:
    bool vr4131;
    bool irqDirty{true};
    unsigned irqPins{};
    uint8_t regs[0x860]{};
    uint64_t phase{};
    uint32_t master{};
    uint8_t divisor[2][2]{};
    uint64_t get(unsigned i, unsigned n = 2) const {
        uint64_t v = 0;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        if (n == 2 || n == 4 || n == 6) {
            std::memcpy(&v, regs + i, n);
            return v;
        }
#endif
        while (n) v = v * 256 + regs[i + --n];
        return v;
    }
    void put(unsigned i, uint64_t v, unsigned n = 2);
    void tick(uint64_t ticks);
    unsigned rtcTicks{32};
    unsigned nextRtcEvent() const {
        // A Fast grant can cross up to 31 ticks with no timer event.
        // Reading live counters ends the grant before the read.
        auto ticks = alarmTicks();
        if (!ticks || ticks > 32) ticks = 32;
        for (unsigned o : {0x110u, 0x118u}) {
            if (!(get(o, 4) & 0xffffff)) continue;
            unsigned count = get(o + 4, 4);
            if (count <= 1) return 1;
            if (count < ticks) ticks = count;
        }
        return ticks;
    }
};
