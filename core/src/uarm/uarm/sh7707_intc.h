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

    static constexpr uint32_t sourceBit(uint16_t event2) {
        if (event2 & 0x1f) return 0;
        if (event2 >= 0x800 && event2 <= 0x9a0) return 1u << ((event2 - 0x800) / 0x20);
        if (event2 >= 0x400 && event2 <= 0x5a0) return 1u << (16 + (event2 - 0x400) / 0x20);
        return 0;
    }
    void setSource(uint16_t event2, bool asserted);
    void setModuleSources(uint32_t sources, uint16_t cardFlags) {
        pccRequests[0] = cardFlags & 0x7f;
        pccRequests[1] = (cardFlags >> 8) & 0x1f;
        setModuleRequests(sources | (pccRequests[0] ? 1u << 14 : 0) | (pccRequests[1] ? 1u << 15 : 0));
    }
    bool pintEnabled() const { return pintEnable != 0; }
    void setPccInterrupts(unsigned slot, uint8_t flags);
    bool setNmi(bool high);
    void setIrl(unsigned pins);
    void setIrq(unsigned pin, bool high);
    void setPint(unsigned pin, bool high);
    void setPintPins(uint16_t levels, uint16_t inputMask) {
        if (pintLevels != levels || pintInputs != inputMask) {
            pintLevels = levels;
            pintInputs = inputMask;
            runningRequestValid = false;
        }
    }

    // The RTC oscillator supplies input sampling clocks during standby.
    void advance(uint64_t inputClockCycles);
    uint64_t idlePeripheralLimit() const;
    Request pending(bool standby = false, bool standbyClock = true) const {
        if (standby) return arbitrate(true, standbyClock);
        if (!runningRequestValid) {
            runningRequest = arbitrate(false, true);
            runningRequestValid = true;
        }
        return runningRequest;
    }
    void acknowledge(uint16_t event2);

   private:
    unsigned irqSense(unsigned pin) const;
    uint8_t irqRequests() const;
    uint16_t pintRequests() const;
    Request arbitrate(bool standby, bool standbyClock) const;
    void setModuleRequests(uint32_t requests) {
        if (moduleRequests != requests) {
            moduleRequests = requests;
            runningRequestValid = false;
        }
    }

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
    mutable bool runningRequestValid{};
    mutable Request runningRequest{};
};

}  // namespace Sh7707
