#pragma once

#include <memory>

#include "CardBacking.h"
#include "m68k32_cpu.h"

namespace MagicCap {

class MemoryCard {
   public:
    enum class Kind { sram, flash };
    static constexpr uint32_t maxBytes = 64u << 20;
    static bool validSize(uint64_t bytes);

    bool attach(std::shared_ptr<CardBacking> media, Kind type, bool locked);
    void detach() { backing.reset(); }
    bool present() const { return bool(backing); }
    bool writeProtected() const { return locked || type == Kind::flash; }
    Kind kind() const { return type; }
    const CardBacking& media() const { return *backing; }
    M68k32::BusResult access(const M68k32::Access& request, uint32_t offset, bool attribute,
                            unsigned waitCycles);

   private:
    uint8_t cisByte(uint32_t offset) const;

    std::shared_ptr<CardBacking> backing;
    Kind type{Kind::sram};
    bool locked{};
};

}  // namespace MagicCap
