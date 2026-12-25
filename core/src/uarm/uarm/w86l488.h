#ifndef FROND_W86L488_H
#define FROND_W86L488_H

#include <array>
#include <cstdint>

#include "mem.h"
#include "pxa_GPIO.h"

struct VSD;

// Winbond W86L488 SD and SDIO host on a 16-bit bus: eight registers and a bank of indexed ones.
class W86l488 {
   public:
    // Both active low: card events, and commands and data.
    struct Pins { uint8_t card, irq; };

    bool Attach(ArmMem* mem, uint32_t base, PxaGpio* gpio, Pins pins);
    void Reset();
    void RefreshPins();
    void SetCard(VSD* card);
    void SetWriteProtected(bool locked) { writeProtected = locked; }

    template <typename T> void Save(T& savestate);
    template <typename T> void Load(T& loader);

   private:
    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data);
    uint16_t Read(unsigned offset);
    void Write(unsigned offset, uint16_t value);
    uint16_t ReadIndexed();
    void WriteIndexed(uint16_t value);
    bool Powered() const;
    void RunCommand();
    void StopTransfer();
    bool StartBlock();
    void FinishBlock();
    void FailTransfer();
    uint16_t ReadFifo();
    void WriteFifo(uint16_t value);

    template <typename H> void Serialize(H& helper) {
        helper.DoBuffer16(registers.data(), registers.size())
            .DoBuffer16(indexed.data(), indexed.size())
            .DoBuffer16(frame.data(), frame.size())
            .DoBuffer(response.data(), response.size())
            .DoBuffer(buffer.data(), buffer.size())
            .Do16(blocks).Do16(blockSize).Do16(position)
            .Do8(frameSize).Do8(responseSize).Do8(responseRead).Do8(lastCommand)
            .Do(typename H::BoolPack() << reading << endless);
    }
    bool StateValid() const;

    PxaGpio* gpio{};
    Pins pins{};
    uint32_t base{};
    VSD* card{};
    bool writeProtected{};
    std::array<uint16_t, 8> registers{};
    std::array<uint16_t, 0x20> indexed{};
    // The command being written, its response and the block under way.
    std::array<uint16_t, 3> frame{};
    std::array<uint8_t, 18> response{};
    std::array<uint8_t, 512> buffer{};
    uint16_t blocks{}, blockSize{}, position{};
    uint8_t frameSize{}, responseSize{}, responseRead{}, lastCommand{};
    bool reading{}, endless{};
};

#endif
