#ifndef FROND_NETPAD_FPGA_H
#define FROND_NETPAD_FPGA_H

#include <array>
#include <cstdint>

class NetPadFpga {
   public:
    static constexpr uint32_t base = 0x40000000, span = 0x1000;
    static constexpr unsigned keyCount = 7;
    static constexpr uint32_t stockBytes = 27'621, stockCrc = 0xcfbad705, stockCrc247 = 0x2fc56915;
    explicit NetPadFpga(bool version247 = false) : expectedCrc(version247 ? stockCrc247 : stockCrc) {}
    void program(bool high);
    template <class A> void capture(A& a) {
        a.DoEnum(phase, 5).Do32(bytes).Do32(crc).Do16(pending).Do16(pressed)
            .DoBool(picIrq).DoBool(mains).DoBool(powerKey).Do8(modemPins)
            .DoBuffer16(registers.data(), registers.size());
        a.Require(bytes <= stockBytes && (phase != Phase::ready || (bytes == stockBytes && (crc ^ UINT32_MAX) == expectedCrc))
                      && pressed < (1u << keyCount) && modemPins < 8, "FPGA state");
    }
    bool init() const { return phase == Phase::loading || phase == Phase::ready; }
    bool done() const { return phase == Phase::ready; }
    bool irq() const { return !(registers[0] & 0x20) && (pending & registers[0x12 / 2]); }
    bool keyDown(unsigned bit) const { return bit < keyCount && (pressed & (1u << bit)); }
    bool keyIrq() const { return pressed != 0; }
    void setKey(unsigned bit, bool down);
    void setPowerKey(bool down) { powerKey = down; }
    bool access(uint32_t offset, unsigned size, bool write, uint32_t& value, bool mmcPresent = false,
                bool internalCard = false, bool internalReady = false);
    uint32_t loadedBytes() const { return bytes; }
    void setPicIrq(bool level);
    void setMains(bool connected) { mains = connected; }
    void setAudioIrq(unsigned flags) { pending |= flags & 0x18; }
    void latchInternalCardIrq() { pending |= 1; }
    bool internalCardPowered() const { return done() && (registers[0x06 / 2] & 2); }
    bool internalCardReset() const { return registers[0x06 / 2] & 4; }
    void setMmcMediaChanged() { pending |= 1u << 13; }
    void setModemPins(uint8_t pins);
    uint16_t powerConfig() const { return registers[0x20 / 2]; }
    bool serialRts() const { return !(registers[0x1e / 2] & 2); }
    bool serialDtr() const { return !(registers[0x1e / 2] & 1); }
    bool scannerPresent() const { return powerConfig() & 0x80; }
    bool scannerPowered() const { return (powerConfig() & 0xa0) == 0xa0; }
    bool scannerAcceptsData() const { return powerConfig() & 8; }
    unsigned backlight() const {
        return (registers[0] & 1) && !(registers[0x1e / 2] & 4) ? registers[0x08 / 2] & 31 : 0;
    }
    unsigned contrast() const { return registers[0x0a / 2] & 31; }

   private:
    enum class Phase { reset, program, loading, ready, failed };
    uint32_t expectedCrc;
    Phase phase = Phase::reset;
    uint32_t bytes = 0, crc = UINT32_MAX;
    uint16_t pending = 0, pressed = 0;
    bool picIrq = false, mains = false, powerKey = false;
    std::array<uint16_t, 0x32 / 2> registers{};
    uint8_t modemPins = 7;
};

#endif
