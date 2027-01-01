#ifndef FROND_LINDA_INNER_IO_H
#define FROND_LINDA_INNER_IO_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

class LindaInnerIo {
   public:
    static constexpr unsigned width = 640;
    static constexpr unsigned height = 200;
    static constexpr unsigned pixelCount = width * height;
    using Frame = std::array<uint16_t, pixelCount>;
    using Interrupt = std::function<void(unsigned, bool)>;

    explicit LindaInnerIo(uint32_t cpuHz, Interrupt interrupt);
    uint32_t readLcd(unsigned offset) const;
    void writeLcd(unsigned offset, uint32_t value, uint32_t mask);
    uint32_t readKeys(unsigned offset) const;
    void writeKeys(unsigned offset, uint32_t value, uint32_t mask);
    bool setKey(unsigned column, unsigned row, bool pressed);
    bool setScanCode(uint8_t code, bool pressed);
    void advance(uint64_t clocks);
    uint64_t nextFrameClock() const { return nextFrame; }
    bool copyFrame(const uint8_t* ram, size_t size, Frame& output) const;

   private:
    friend class LindaMachine;
    void updateKeyInterrupts();
    uint16_t activeRows() const;

    Interrupt interrupt;
    const uint64_t frameClocks;
    uint64_t clocks = 0;
    uint64_t nextFrame = UINT64_MAX;
    std::array<uint32_t, 15> lcd{};
    std::array<uint32_t, 11> keyboard{};
    std::array<uint16_t, 10> heldKeys{};
    uint16_t pressRows = 0;
    uint16_t releaseRows = 0;
    bool column9Changed = false;
};

#endif
