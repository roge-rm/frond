#ifndef FROND_HHE_MGKEY_EEPROM_H
#define FROND_HHE_MGKEY_EEPROM_H

#include <array>
#include <cstdint>

class HheMgkeyEeprom {
   public:
    static constexpr uint8_t writeAddress = 0xa0, readAddress = 0xa1;

    HheMgkeyEeprom() { bytes.fill(0xff); }

    void begin() { count = 0; }

    void write(uint8_t byte) {
        if (count < packet.size()) packet[count++] = byte;
        else count = packet.size() + 1;
    }

    bool finish() {
        if (count == 0) return true;
        const unsigned size = count;
        count = 0;
        if (size < 2 || size > packet.size()) return false;
        address = ((unsigned(packet[0]) << 8) | packet[1]) & (capacity - 1);
        const unsigned page = address & ~(pageSize - 1);
        for (unsigned i = 2; i < size; ++i) {
            bytes[address] = packet[i];
            address = page | ((address + 1) & (pageSize - 1));
        }
        return true;
    }

    uint8_t read() {
        const uint8_t byte = bytes[address];
        address = (address + 1) & (capacity - 1);
        return byte;
    }

    template <typename H> void State(H& helper) {
        helper.DoBuffer(bytes.data(), bytes.size()).DoBuffer(packet.data(), packet.size())
            .Do16(address).Do8(count);
    }

    bool valid() const { return address < bytes.size() && count <= packet.size() + 1; }

   private:
    static constexpr unsigned capacity = 4096, pageSize = 32;
    std::array<uint8_t, capacity> bytes;
    std::array<uint8_t, 2 + pageSize> packet{};
    uint16_t address{};
    uint8_t count{};
};

#endif
