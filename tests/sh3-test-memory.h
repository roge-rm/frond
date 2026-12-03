#pragma once

#include "sh3_cpu.h"

#include <array>
#include <cassert>
#include <cstring>
#include <optional>

namespace Sh3Test {

// Guest memory at physical 0 behind a read map, so the CPU and the Fast block runner read and
// write it directly. Every line fill or uncached access counts as a transfer.
template <size_t Words>
struct Memory {
    static_assert(Words >= 8 && !(Words & (Words - 1)), "whole code lines, a power of two");
    std::array<uint16_t, Words> words{};
    const Sh3::ReadMap map{{{{reinterpret_cast<const uint8_t*>(words.data()), 0, uint32_t(sizeof words),
                              uint32_t(sizeof words - 1), true}, {}}}};
    std::optional<Sh3::BusFault> fault;
    unsigned transfers{};

    Memory() = default;
    Memory(const Memory&) = delete;
    Memory& operator=(const Memory&) = delete;

    Sh3::Bus bus() {
        return {
            this,
            [](void* context, uint32_t address, unsigned size, uint32_t& value) {
                return static_cast<Memory*>(context)->map.read(address, size, value);
            },
            [](void* context, uint32_t address, unsigned size, uint32_t value) {
                return static_cast<Memory*>(context)->map.write(address, size, value);
            },
            [](void* context, uint32_t, unsigned, bool) { ++static_cast<Memory*>(context)->transfers; },
            nullptr,
            nullptr,
            nullptr,
            &map,
            &fault,
        };
    }
    uint32_t longAt(uint32_t address) const {
        uint32_t value;
        std::memcpy(&value, reinterpret_cast<const uint8_t*>(words.data()) + address, 4);
        return value;
    }
};

inline void same(const Sh3::Registers& a, const Sh3::Registers& b) {
    assert(a.r == b.r && a.bank == b.bank);
    assert(a.pc == b.pc && a.sr == b.sr && a.ssr == b.ssr && a.spc == b.spc);
    assert(a.gbr == b.gbr && a.vbr == b.vbr && a.mach == b.mach && a.macl == b.macl && a.pr == b.pr);
}

// Write-back cache on, privileged mode, at pc.
inline void start(Sh3::Cpu& cpu, uint32_t pc, uint32_t sr = 0x40000000) {
    Sh3::Registers regs{};
    regs.pc = pc;
    regs.sr = sr;
    cpu.setRegisters(regs);
    Sh3::Translation fault;
    assert(cpu.mmu().writeInternal(0xffffffec, 4, 1, {}, fault) && !fault.event);
}

}  // namespace Sh3Test
