#pragma once

#include <array>

#include "m68k32_cpu.h"
#include "mc68349_registers.h"

namespace Mc68349 {

struct DmaBus {
    void* context{};
    M68k32::BusResult (*transfer)(void*, const M68k32::Access&){};
    // The peripheral participates in the same cycle as the addressed memory.
    M68k32::BusResult (*singleAddress)(void*, unsigned channel, const M68k32::Access&){};
};

class Dma {
   public:
    uint32_t read(unsigned offset) const;
    void write(unsigned offset, uint32_t value, uint32_t mask);
    void setRequest(unsigned channel, bool asserted);
    void advance(unsigned clocks, unsigned cpuInterruptMask, const DmaBus& bus);
    void resetChannels();
    Interrupt interrupt(unsigned channel) const;
    bool restricted(unsigned offset) const;
    bool stopped() const { return sharedMode & 0x8000; }

    template <class Archive> void session(Archive& archive) {
        archive.Do16(sharedMode).Do64(busyClocks);
        for (auto& channel : channels) {
            archive.Do16(channel.mode).Do16(channel.vector).Do16(channel.control)
                .Do8(channel.status).Do8(channel.functionCode).Do32(channel.source)
                .Do32(channel.destination).Do32(channel.count).Do64(channel.clocksUntilTransfer)
                .DoBool(channel.request).DoBool(channel.requestEdge);
        }
    }

   private:
    struct Channel {
        uint16_t mode{0x80};
        uint16_t vector{15};
        uint16_t control{};
        uint8_t status{};
        uint8_t functionCode{};
        uint32_t source{};
        uint32_t destination{};
        uint32_t count{};
        uint64_t clocksUntilTransfer{};
        bool request{};
        bool requestEdge{};
    };

    bool ready(const Channel& channel, unsigned cpuInterruptMask) const;
    unsigned transfer(unsigned index, const DmaBus& bus);

    std::array<Channel, 2> channels{};
    uint16_t sharedMode{};
    uint64_t busyClocks{};
};

}  // namespace Mc68349
