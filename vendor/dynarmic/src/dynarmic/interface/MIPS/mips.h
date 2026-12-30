// SPDX-License-Identifier: 0BSD

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

namespace Dynarmic::MIPS {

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

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace Dynarmic::MIPS
