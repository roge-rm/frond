// SPDX-License-Identifier: 0BSD

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace Dynarmic::MIPS {

inline constexpr std::size_t MAX_TRACE_STEPS = 128;

// One instruction on the recorded path. Include executed slots only.
struct TraceStep {
    std::uint32_t pc, word;
    std::uint32_t expected;  // PC after the slot, or 1 KiB data page address
    std::uint32_t taken;     // branch outcome, 0 or 1
};

// One instance per CPU, used on the guest thread.
class Jit final {
public:
    Jit();
    ~Jit();

    // Map a 4 KiB virtual page for the next Run only. Null removes the mapping.
    void MapPage(std::uint32_t virtual_address, std::uint8_t* page_base);
    void ClearCache();

    // The caller checks every iteration for aligned, mapped RAM accesses and
    // code changes from stores. Only taken branches to pc may repeat here.
    // Returns completed iterations, zero if unsupported or out of budget.
    std::uint32_t Run(std::uint32_t pc, const std::uint32_t* words, std::size_t count,
                      std::uint64_t* gpr, std::uint32_t budget, std::uint32_t& next_pc, bool& taken);

    // The caller checks code, clocks and RAM permissions before entry. At
    // each memory step i, pages[i] points to the start of the expected 1 KiB
    // of private RAM. Stores must not alias code. On success addresses[i]
    // holds the actual virtual address. On failure RAM and GPRs are unchanged.
    bool RunTrace(const TraceStep* steps, std::size_t count, std::uint64_t* gpr,
                  std::uint8_t* const* pages, std::uint32_t* addresses);

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace Dynarmic::MIPS
