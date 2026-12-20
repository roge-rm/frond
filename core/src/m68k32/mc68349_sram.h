#pragma once

#include <array>
#include <optional>

#include "m68k32_cpu.h"

namespace Mc68349 {

class Sram {
   public:
    void reset();
    void resetMappings();
    uint32_t read(unsigned offset) const;
    void write(unsigned offset, uint32_t value, uint32_t mask);
    std::optional<M68k32::BusResult> access(const M68k32::Access& access);
    bool instructionCacheEnabled() const;

    template <class Archive> void session(Archive& archive) {
        for (auto& value : quadBase) archive.Do32(value);
        for (auto& value : cacheBase) archive.Do32(value);
        for (auto& bank : quadBanks) archive.DoBuffer(bank.data(), bank.size());
        for (auto& bank : cacheBanks) archive.DoBuffer(bank.data(), bank.size());
        archive.Do16(quadControl).Do16(cacheControl);
    }

   private:
    std::array<uint32_t, 4> quadBase{};
    std::array<uint32_t, 4> cacheBase{};
    std::array<std::array<uint8_t, 1024>, 4> quadBanks{};
    std::array<std::array<uint8_t, 512>, 4> cacheBanks{};
    uint16_t quadControl{};
    uint16_t cacheControl{};
};

}  // namespace Mc68349
