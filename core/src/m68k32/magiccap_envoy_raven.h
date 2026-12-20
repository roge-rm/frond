#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include "m68k32_cpu.h"

namespace MagicCap {

class EnvoyRaven {
   public:
    std::optional<M68k32::BusResult> access(const M68k32::Access& request) {
        const auto controlOffset = request.address - controlBase;
        const auto dataOffset = request.address - dataBase;
        if (request.size != M68k32::Size::byte) return std::nullopt;
        if (controlOffset == 0x80 && request.write) {
            if (request.value & 0x10) reset();
            return M68k32::BusResult{};
        }
        if ((controlOffset == 0x27 || controlOffset == 0x29) && !request.write)
            return M68k32::BusResult{};
        if (dataOffset >= registers.size()) return std::nullopt;
        if (request.write) {
            registers[dataOffset] = request.value;
            return M68k32::BusResult{};
        }
        return M68k32::BusResult{read(dataOffset)};
    }

    void reset() { registers.fill(0); }

    template <class Archive> void session(Archive& archive) {
        archive.DoBuffer(registers.data(), registers.size());
    }

   private:
    static constexpr uint32_t controlBase = 0x34000000;
    static constexpr uint32_t dataBase = 0x38000000;
    static constexpr unsigned synthControl = 0x50;
    static constexpr unsigned serialControl = 0x9b;
    static constexpr unsigned serialRead = 0x9c;
    static constexpr unsigned serialAddressHigh = 0x9d;
    static constexpr unsigned serialAddressLow = 0x9e;
    static constexpr unsigned revision = 0xa0;

    static uint8_t readEeprom(unsigned address) {
        // Local offline ESN 0x7F000001 and the low byte of the zero-seeded
        // CRC-32 of the first 127 bytes. There is no factory radio image.
        switch (address) {
            case 0: return 0x7f;
            case 3: return 1;
            case 127: return 0x35;
            default: return 0;
        }
    }

    uint8_t read(unsigned offset) const {
        // The serial engine is idle and the synthesizer accepts writes.
        if (offset == serialControl) return registers[offset] & 0x3f;
        if (offset == synthControl) return registers[offset] | 0x10;
        if (offset == revision) return (registers[offset] & 0xf3) | 0x0c;
        if (offset == serialRead) {
            if ((registers[serialControl] & 0x03) == 0x03)
                return readEeprom((unsigned(registers[serialAddressHigh]) << 8) |
                                  registers[serialAddressLow]);
            return 0;
        }
        return registers[offset];
    }

    std::array<uint8_t, 256> registers{};
};

}  // namespace MagicCap
