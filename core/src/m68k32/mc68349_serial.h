#pragma once

#include <array>
#include <optional>

#include "mc68349_registers.h"

namespace Mc68349 {

class Serial {
   public:
    uint8_t read(unsigned offset);
    void write(unsigned offset, uint8_t value);
    void advance(uint64_t elapsed);
    void setInputPins(uint8_t pins);
    void setCts(unsigned index, bool asserted);
    bool external(unsigned index) const;
    bool receiver(unsigned index) const;
    bool transmitter(unsigned index) const;
    bool receiveRoom(unsigned index) const;
    uint16_t format(unsigned index) const;
    uint32_t receiverDisables(unsigned index) const { return hostInputs[index].disables; }
    void setRead(unsigned index, void* context, uint_fast16_t (*callback)(void*));
    void receive(unsigned channel, uint8_t value, uint8_t errors = 0);
    void setTransmit(void* context, void (*callback)(void*, unsigned, uint8_t));
    void resetChannels();
    uint8_t outputPins() const;
    unsigned baudTimesTwo(unsigned channel, bool transmit) const;
    bool restricted(unsigned offset) const { return offset < 0x10 || (module & 0x80); }
    bool stopped() const { return module & 0x8000; }
    Interrupt interrupt() const;

    template <class Archive> void session(Archive& archive) {
        archive.Do16(module).Do8(level).Do8(vector).Do8(auxiliary).Do8(interruptMask)
            .Do8(inputPins).Do8(inputChanges).Do8(outputControl).Do8(outputLatch);
        for (auto& channel : channels) {
            for (auto& character : channel.fifo)
                archive.Do8(character.value).Do8(character.errors);
            bool formerModePointer = false;
            archive.Do32(channel.head).Do32(channel.count).Do8(channel.mode1).Do8(channel.mode2)
                .Do8(channel.clock).Do8(channel.receiveErrors).Do64(channel.remaining)
                .DoBool(channel.receiver).DoBool(channel.transmitter).DoBool(formerModePointer)
                .DoBool(channel.breakReceived).DoBool(channel.overrun).DoBool(channel.sendBreak)
                .Require(channel.head < channel.fifo.size() && channel.count <= channel.fifo.size(),
                         "serial FIFO");
            const auto character = [&](std::optional<uint8_t>& slot) {
                bool occupied = slot.has_value();
                uint8_t value = slot.value_or(0);
                archive.DoBool(occupied).Do8(value);
                if constexpr (Archive::loading) slot = occupied ? std::optional{value} : std::nullopt;
            };
            character(channel.holding);
            character(channel.shifting);
        }
    }

   private:
    struct Character {
        uint8_t value{};
        uint8_t errors{};
    };

    struct Channel {
        std::array<Character, 3> fifo{};
        unsigned head{};
        unsigned count{};
        uint8_t mode1{};
        uint8_t mode2{};
        uint8_t clock{};
        uint8_t receiveErrors{};
        std::optional<uint8_t> holding;
        std::optional<uint8_t> shifting;
        uint64_t remaining{};
        bool receiver{};
        bool transmitter{};
        bool breakReceived{};
        bool overrun{};
        bool sendBreak{};
    };

    uint8_t status(unsigned index) const;
    uint8_t interruptStatus() const;
    void command(unsigned index, uint8_t value);
    void startTransmit(unsigned index);
    uint64_t frameTime(unsigned index, unsigned baudTimesTwo) const;
    void advanceReceive(unsigned index, uint64_t elapsed);
    void noteReceiverChange(unsigned index, bool wasEnabled);

    std::array<Channel, 2> channels{};
    uint16_t module{0x80};
    uint8_t level{};
    uint8_t vector{15};
    uint8_t auxiliary{};
    uint8_t interruptMask{};
    uint8_t inputPins{0xff};
    uint8_t inputChanges{};
    uint8_t outputControl{};
    uint8_t outputLatch{};
    struct HostInput {
        uint32_t disables{};
        std::optional<uint8_t> pending;
        uint64_t remaining{};
        void* context{};
        uint_fast16_t (*read)(void*){};
    };

    std::array<HostInput, 2> hostInputs{};
    void* transmitContext{};
    void (*transmitCallback)(void*, unsigned, uint8_t){};
};

}  // namespace Mc68349
