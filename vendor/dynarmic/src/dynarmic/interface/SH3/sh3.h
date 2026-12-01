#pragma once

#include <array>
#include <cstdint>
#include <memory>

namespace Dynarmic::SH3 {

class Jit {
public:
    static constexpr unsigned maxInstructions = 16;
    using Words = std::array<uint16_t, maxInstructions>;
    using Literals = std::array<uint32_t, maxInstructions>;

    struct Memory {
        void* context;
        bool (*read)(void*, uint32_t, unsigned, uint32_t&);
    };

    Jit();
    ~Jit();

    // The caller validates the instruction fetches and supplies the active register bank.
    // Timing and exception state belong to the machine.
    bool Run(const Words& words, const Literals& literals, unsigned count, std::array<uint32_t, 16>& regs,
             uint32_t& pc, uint32_t& sr, uint32_t& mach, uint32_t& macl, uint32_t& pr, uint32_t& gbr,
             unsigned readMask, Memory memory, bool* branchT);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace Dynarmic::SH3
