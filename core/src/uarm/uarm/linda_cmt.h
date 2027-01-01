#ifndef FROND_LINDA_CMT_H
#define FROND_LINDA_CMT_H

#include <array>
#include <cstdint>

class LindaCmt {
   public:
    static constexpr uint32_t firstRegister = 0x12000;
    static constexpr uint32_t lastRegister = 0x121fc;
    static constexpr unsigned coverWidth = 84;
    static constexpr unsigned coverHeight = 48;

    // Raw 10-bit samples at the CCONT pins.
    struct PowerInputs {
        uint16_t battery = 800;
        uint16_t batteryType = 250;
        uint16_t temperature = 0;
        uint16_t chargerVoltage = 0;
        uint16_t chargerCurrent = 0;
    };
    void setPowerInputs(PowerInputs inputs) { power = inputs; }

    uint32_t read(uint32_t offset, uint64_t clocks);
    void write(uint32_t offset, uint32_t value, uint32_t mask, uint64_t clocks);
    void advance(uint64_t clocks);
    uint64_t nextEvent() const;
    void dspMailboxReady() { registers[0x24 / 4] |= 0x10; }
    void dspRingReady() { registers[0x20 / 4] |= 2; }
    bool dspRunning() const { return (registers[0x08 / 4] & 1) != 0; }
    bool irq() const {
        return (registers[0x24 / 4] & ~registers[0x2c / 4]) != 0 || softwareIrq;
    }
    bool fiq() const { return (registers[0x20 / 4] & ~registers[0x28 / 4]) != 0; }
    const auto& coverRam() const { return displayRam; }
    using CoverFrame = std::array<uint16_t, coverWidth * coverHeight>;
    bool coverEnabled() const { return !(displayFunction & 4) && displayControl != 0; }
    bool coverNormal() const { return coverEnabled() && displayControl == 4; }
    bool copyCoverFrame(CoverFrame& output) const;

   private:
    friend class LindaMachine;
    void writeCcont(uint8_t data, uint64_t clocks);
    void writeCoverCommand(uint8_t command);
    void writeCoverData(uint8_t data);

    std::array<uint32_t, (lastRegister - firstRegister) / 4 + 1> registers{};
    std::array<uint8_t, 32> ccont{};
    std::array<uint8_t, coverWidth * coverHeight / 8> displayRam{};
    uint64_t lastCompareClocks = 0;
    uint64_t serialResetExpires = 0;
    PowerInputs power;
    uint8_t dayOffset = 0;
    uint16_t adc = 0;
    uint8_t ccontRegister = 0;
    uint8_t ccontReply = 0;
    uint8_t displayX = 0;
    uint8_t displayBank = 0;
    uint8_t displayFunction = 0;
    uint8_t displayControl = 0;
    bool softwareIrq = false;
    bool ccontWriting = false;
    bool ccontReadReady = false;
};

#endif
