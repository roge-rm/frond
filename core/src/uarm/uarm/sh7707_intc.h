#pragma once

#include <array>
#include <cstdint>

namespace Sh7707 {

class Intc {
   public:
    struct Request {
        uint16_t event{};
        uint16_t event2{};
        unsigned priority{};
        bool ignoreBlock{};
    };

    bool read(uint32_t address, unsigned size, uint32_t& value);
    bool write(uint32_t address, unsigned size, uint32_t value);

    void setSource(uint16_t event2, bool asserted);
    void setPccInterrupts(unsigned slot, uint8_t flags);
    bool setNmi(bool high);
    void setIrl(unsigned pins);
    void setIrq(unsigned pin, bool high);
    void setPint(unsigned pin, bool high);
    void setPintPins(uint16_t levels, uint16_t inputMask);

    // The RTC oscillator supplies input sampling clocks during standby.
    void advance(uint64_t inputClockCycles);
    uint64_t idlePeripheralLimit() const;
    Request pending(bool standby = false, bool standbyClock = true) const;
    void acknowledge(uint16_t event2);

   private:
    unsigned irqSense(unsigned pin) const;
    uint8_t irqRequests() const;
    uint16_t pintRequests() const;

    std::array<uint16_t, 6> priorities{};
    uint16_t control0{};
    uint16_t control1{0x4000};
    uint16_t control2{};
    uint16_t pintEnable{};
    uint16_t pintLevels{0xffff};
    uint16_t pintInputs{0xffff};
    uint32_t moduleRequests{};
    std::array<uint8_t, 2> pccRequests{};
    std::array<uint8_t, 6> irqStableCycles{};
    uint8_t irqLevels{0x3f};
    uint8_t sampledIrqLevels{0x3f};
    uint8_t sampledIrl{0xf};
    uint8_t irlStableCycles{};
    uint8_t irqEdges{};
    uint8_t irqRead{};
    uint8_t nmiInhibit{};
    bool nmiLevel{true};
    bool nmiEdge{};
};

}  // namespace Sh7707
