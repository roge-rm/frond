#pragma once

#include <array>
#include <cstdint>

namespace MagicCap {

class EnvoyEeprom {
   public:
    void resetWire() {
        phase = Phase::reset;
        zeroPulses = 0;
        bitIndex = 0;
        command = 0;
        lowSince = 0;
        low = false;
        output = false;
    }

    void drive(bool pullLow, uint64_t nanoseconds) {
        if (pullLow == low) return;
        low = pullLow;
        if (low) {
            lowSince = nanoseconds;
            return;
        }
        // The guest holds the line low longer for a zero than for a one.
        consume(nanoseconds - lowSince < 10000);
    }

    bool read() const { return !low && output; }
    const auto& contents() const { return memory; }

    template <class Archive> void session(Archive& archive) {
        archive.DoBuffer(memory.data(), memory.size()).DoBuffer(incoming.data(), incoming.size())
            .DoEnum(phase, 4).Do32(zeroPulses).Do32(bitIndex).Do8(command)
            .Do64(lowSince).DoBool(low).DoBool(output)
            .Require(zeroPulses < resetPulses && bitIndex < dataBits &&
                     (phase != Phase::command || bitIndex < 8), "Envoy EEPROM protocol");
    }

   private:
    enum class Phase { reset, command, read, program };
    static constexpr unsigned resetPulses = 264;
    static constexpr unsigned dataBits = 256;

    void consume(bool bit) {
        switch (phase) {
            case Phase::reset:
                if (bit) {
                    zeroPulses = 0;
                } else if (++zeroPulses == resetPulses) {
                    zeroPulses = 0;
                    bitIndex = 0;
                    command = 0;
                    phase = Phase::command;
                }
                break;
            case Phase::command:
                // OAK sends commands LSB first and the payload MSB first.
                command |= unsigned(bit) << bitIndex;
                if (++bitIndex == 8) {
                    bitIndex = 0;
                    phase = command == 0x01 ? Phase::read :
                            command == 0xf9 ? Phase::program : Phase::reset;
                    if (phase == Phase::program) incoming.fill(0);
                }
                break;
            case Phase::read:
                output = memory[bitIndex / 8] & (0x80u >> (bitIndex % 8));
                if (++bitIndex == dataBits) {
                    phase = Phase::reset;
                    bitIndex = 0;
                }
                break;
            case Phase::program:
                if (bit) incoming[bitIndex / 8] |= 0x80u >> (bitIndex % 8);
                if (++bitIndex == dataBits) {
                    memory = incoming;
                    phase = Phase::reset;
                    bitIndex = 0;
                }
                break;
        }
    }

    std::array<uint8_t, 32> memory{}, incoming{};
    Phase phase{Phase::reset};
    uint32_t zeroPulses{}, bitIndex{};
    uint8_t command{};
    uint64_t lowSince{};
    bool low{}, output{};
};

}  // namespace MagicCap
