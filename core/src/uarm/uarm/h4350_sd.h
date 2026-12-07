#pragma once

#include <array>
#include <cstdint>

struct VSD;

class H4350Sd {
   public:
    void Reset();
    void SetCard(VSD*, bool signalChange);
    void SetWriteProtected(bool locked) { writeProtected = locked; }
    void SetSuspended(bool suspended);
    bool Present() const { return card != nullptr; }
    bool Powered() const;
    bool Irq() const;

    uint16_t ReadConfig(unsigned offset) const;
    void WriteConfig(unsigned offset, uint16_t value, uint16_t mask);
    uint16_t ReadControl(unsigned offset);
    void WriteControl(unsigned offset, uint16_t value, uint16_t mask);

    template <typename H> void State(H& helper) {
        helper.DoBuffer16(config.data(), config.size())
            .DoBuffer16(control.data(), control.size())
            .DoBuffer16(response.data(), response.size())
            .DoBuffer(fifo.data(), fifo.size())
            .Do32(status).Do32(irqMask)
            .Do16(blocks).Do16(blockSize).Do16(position)
            .Do16(sdioStatus)
            .Do(typename H::BoolPack() << reading << autoStop);
    }
    bool StateValid() const;

   private:
    void ResetControl();
    void RunCommand(uint16_t command);
    void StopTransfer();
    void StartBlock();
    void FinishBlock();
    void FailTransfer();
    uint16_t ReadFifo();
    void WriteFifo(uint16_t value);

    VSD* card{};
    bool writeProtected{};
    std::array<uint16_t, 0x100 / 4> config{};
    std::array<uint16_t, 0x400 / 4> control{};
    std::array<uint16_t, 8> response{};
    std::array<uint8_t, 512> fifo{};
    uint32_t status{}, irqMask{};
    uint16_t blocks{}, blockSize{}, position{}, sdioStatus{};
    bool reading{}, autoStop{};
};
