#include <initializer_list>
#include <cstring>
#include "vr41xx_units.h"

Vr41xxUnits::Vr41xxUnits(MipsChip chip) : vr4131(chip == MipsChip::VR4131) {
    hz = vr4131 ? 165888000 : 150528000;
    put(0x10, vr4131 ? 0x5000 : 0x4000);
    put(0x14, vr4131 ? 0x30c : 0x50c);
    put(0x16, 0x3800);
    put(0xcc, get(0x14) >> 8);
    put(0x144, ~0u, 4);
}

uint64_t Vr41xxUnits::get(unsigned i, unsigned n) const {
    uint64_t v = 0;
    while (n) v = v * 256 + regs[i + --n];
    return v;
}

void Vr41xxUnits::put(unsigned i, uint64_t v, unsigned n) {
    while (n--) {
        regs[i++] = v;
        v >>= 8;
    }
}

bool Vr41xxUnits::read(uint32_t pa, unsigned size, uint64_t& v) const {
    unsigned i = pa - base;
    if (!size || size > 8 || i > sizeof regs - size) return false;
    v = 0;
    for (unsigned b = 0; b < size; ++b, ++i) {
        uint8_t byte = regs[i];
        if (vr4131 && i == 0x145) byte &= ~0x40u;  // GIUPIODL bit 14 reads zero (U15350 §14.2.3).
        if (i >= 0x800 && i < 0x840) {
            unsigned port = (i >> 5) & 1, r = i & 31;
            if (r < 2 && (regs[i | 3] & 128)) byte = divisor[port][r];
            else if (!r) byte = 0;
            else if (r == 2) byte = regs[i - 1] & 2 ? 2 : 1;
            else if (r == 5) byte = 0x60;
        }
        v |= uint64_t(byte) << (8 * b);
    }
    return true;
}

bool Vr41xxUnits::write(uint32_t pa, unsigned size, uint64_t v) {
    unsigned i = pa - base;
    if (!size || size > 8 || i > sizeof regs - size) return false;
    irqDirty = true;
    for (unsigned b = 0; b < size; ++b, ++i, v >>= 8) {
        if (i >= 0x800 && i < 0x840 && (i & 31) < 2 && (regs[i | 3] & 128)) {
            divisor[(i >> 5) & 1][i & 1] = v;
            continue;
        }
        switch (i & ~1u) {
            case 0x144: case 0x146: {
                uint8_t outputs = regs[i - 4];
                regs[i] = (regs[i] & ~outputs) | (v & outputs);
                break;
            }
            case 0x10: case 0x14: case 0x80: case 0xa0: break;
            case 0x58: case 0xc0: case 0xc4: case 0x13e:
            case 0x148: case 0x14a: regs[i] &= ~v; break;
            default: regs[i] = v;
        }
    }
    for (unsigned o : {0x110u, 0x118u, 0x120u})
        if (pa - base <= o + 2 && i > o + 2) put(o + 4, get(o, 4), 4);
    return true;
}

void Vr41xxUnits::gpio(unsigned bit, bool high) {
    if (bit >= 32) return;
    uint32_t mask = 1u << bit, old = get(0x144, 4);
    if (bool(old & mask) == high) return;
    irqDirty = true;
    put(0x144, high ? old | mask : old & ~mask, 4);
    if ((get(0x150, 4) & mask) && bool(old & mask) != high && bool(get(0x154, 4) & mask) == high)
        put(0x148, get(0x148, 4) | mask, 4);
}

void Vr41xxUnits::tick(uint64_t ticks) {
    irqDirty = true;
    constexpr uint64_t mask = (1ull << 48) - 1;
    auto distance = (get(0x108, 6) - elapsed()) & mask;
    if (distance && distance <= ticks) regs[0x13e] |= 1;
    put(0x100, elapsed() + ticks, 6);
    for (unsigned o : {0x110u, 0x118u}) {
        auto period = get(o, 4) & 0xffffff, count = get(o + 4, 4);
        if (!period) continue;
        if (ticks >= count) {
            regs[0x13e] |= o == 0x110 ? 2 : 4;
            count = period - (ticks - count) % period;
        } else count -= ticks;
        put(o + 4, count, 4);
    }
}

void Vr41xxUnits::advance(MipsCpu& cpu, uint32_t clocks) {
    unsigned div = (regs[0x15] & 7) * (regs[0x15] & 16 ? 16 : 8);
    uint64_t total = uint64_t(master) + clocks;
    // Most instructions finish before the next MasterOut edge.
    if (total >= div) cpu.advanceMasterOut(total / div);
    // The TClock counter counts VTClock edges (U15350E section 13.2.8).
    unsigned vtDiv = regs[0x15] & 7;
    if (auto period = get(0x120, 4) & 0x1ffffff) {
        auto count = get(0x124, 4);
        auto edges = total / vtDiv - master / vtDiv;
        if (edges >= count) {
            irqDirty = true;
            regs[0x13e] |= 8;
            count = period - (edges - count) % period;
        } else count -= edges;
        put(0x124, count, 4);
    }
    master = total < div ? total : total % div;
    phase += uint64_t(clocks) * 32768;
    if (phase >= hz) {
        tick(phase / hz);
        phase %= hz;
    }
    // Between register writes, GPIO edges and timer events the ICU outputs are stable.
    if (irqDirty) {
        uint32_t pins = get(0x144, 4);
        uint32_t level = ~(pins ^ get(0x154, 4)) & ~get(0x150, 4);
        uint32_t giu = (level | get(0x148, 4)) & get(0x14c, 4);
        put(0x88, giu);
        put(0xa2, giu >> 16);
        unsigned sys = ((regs[0x13e] & 1) ? 8 : 0) | ((regs[0x13e] & 2) ? 4 : 0);
        if ((get(0x88) & get(0x94)) || (get(0xa2) & get(0xa8))) sys |= 256;
        if (regs[0x801] & 2) sys |= 512;
        if (get(0x9a) & 1) sys |= 2048;
        put(0x80, sys);
        put(0xa0, (regs[0x13e] & 8) | ((regs[0x13e] & 4) ? 1 : 0));
        unsigned first = sys & get(0x8c), second = get(0xa0) & get(0xa6);
        irqPins = ((first & ~4u) || (second & ~1u) ? 4 : 0) |
                  (first & 4 ? 8 : 0) | (second & 1 ? 16 : 0);
        irqDirty = false;
    }
    // Reassert even stable lines on sleep entry, where they can wake the CPU.
    if (cpu.cp0.power == MipsCpu::Running && (cpu.cp0.external & 28) == irqPins &&
        (cpu.cp0.reg[13] & 0xfc00) == unsigned((cpu.cp0.external << 8) | (cpu.cp0.timer << 15))) return;
    for (unsigned pin = 2; pin <= 4; ++pin)
        cpu.setInterrupt(pin, irqPins & (1u << pin));
}

void Vr41xxUnits::resetCpu(MipsCpu& cpu) const {
    cpu.reset();
    cpu.syncVr4131Config(vtDiv());
    cpu.pclockHz = hz;
}

bool Vr41xxUnits::wakeAlarm(MipsCpu& cpu) {
    if (cpu.cp0.power != MipsCpu::Hibernate) return false;
    auto ticks = (get(0x108, 6) - elapsed()) & ((1ull << 48) - 1);
    if (!ticks) return false;
    tick(ticks);
    regs[0xc1] |= 2;
    unsigned d = regs[0xcc] & 7;
    if (d >= 2 && d <= 6) regs[0x15] = d | (regs[0xcc] & 16);
    master = phase = 0;
    resetCpu(cpu);
    return true;
}

// RSTSW and hibernate wake leave the PMU and RTC running (U15350E, chapter 12).
void Vr41xxUnits::restart(MipsCpu& cpu, bool resetSwitch) {
    Vr41xxUnits fresh(cpu.config.chip);
    std::memcpy(fresh.regs + 0xc0, regs + 0xc0, 0x20);
    std::memcpy(fresh.regs + 0x100, regs + 0x100, 0x40);
    fresh.phase = phase;
    fresh.regs[0x15] = regs[0x15];
    if (resetSwitch) fresh.regs[0xc0] |= 8;
    *this = fresh;
    resetCpu(cpu);
}
