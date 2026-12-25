#ifndef FROND_HHE_CAMERA_MODULE_H
#define FROND_HHE_CAMERA_MODULE_H

#include <array>
#include <cstdint>

// The module's registers over I2C. The UX models use 12 banks, the NX80V's CamLib up to 14.
template <unsigned banks>
class ClieCameraModule {
   public:
    static constexpr uint8_t writeAddress = 0x3e, readAddress = 0x3f;

    void begin() { count = 0; }

    void write(uint8_t byte) {
        if (count < packet.size()) packet[count++] = byte;
        else count = packet.size() + 1;
    }

    bool finish() {
        const auto size = count;
        count = 0;
        // CameraIF sends length, operation, bank, register and data or read count.
        if (size != packet.size() || packet[0] != packet.size() || packet[2] >= banks) return false;
        const unsigned address = packet[2] * registersPerBank + packet[3];
        if (packet[1] == 2) {
            registers[address] = packet[4];
            return true;
        }
        if (packet[1] == 1 && packet[4] == 1) {
            reply = {2, registers[address]};
            return true;
        }
        return false;
    }

    uint8_t read(unsigned index) const { return index < reply.size() ? reply[index] : 0xff; }
    uint8_t value(unsigned bank, unsigned index) const { return registers[bank * registersPerBank + index]; }

    template <typename H> void State(H& helper) {
        helper.DoBuffer(registers.data(), registers.size())
            .DoBuffer(packet.data(), packet.size()).Do8(count)
            .DoBuffer(reply.data(), reply.size());
    }

    bool valid() const { return count <= packet.size() + 1; }

   private:
    static constexpr unsigned registersPerBank = 256;
    std::array<uint8_t, banks * registersPerBank> registers{};
    std::array<uint8_t, 5> packet{};
    uint8_t count = 0;
    std::array<uint8_t, 2> reply{0xff, 0xff};
};
using HheCameraModule = ClieCameraModule<12>;

class HheIndexedCameraModule {
   public:
    static constexpr uint8_t writeAddress = 0x22, readAddress = 0x23;

    void begin() { count = 0; }

    void write(uint8_t byte) {
        if (count < packet.size()) packet[count++] = byte;
        else count = packet.size() + 1;
    }

    bool transfer(bool start) {
        const auto size = count;
        count = 0;
        if (size > packet.size()) return false;
        unsigned first = 0;
        // The first chunk sets the index; later chunks carry data only.
        if (start && size) index = packet[first++];
        for (unsigned i = first; i < size; ++i) registers[index++] = packet[i];
        return true;
    }

    uint8_t read() { return registers[index++]; }

    template <typename H> void State(H& helper) {
        helper.DoBuffer(registers.data(), registers.size())
            .DoBuffer(packet.data(), packet.size()).Do8(count).Do8(index);
    }

    bool valid() const { return count <= packet.size() + 1; }

   private:
    std::array<uint8_t, 256> registers{};
    std::array<uint8_t, 16> packet{};
    uint8_t count = 0, index = 0;
};

#endif
