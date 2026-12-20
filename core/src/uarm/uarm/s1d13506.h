#ifndef FROND_S1D13506_H
#define FROND_S1D13506_H

#include <array>
#include <cstdint>
#include <vector>

class StateWriter;
class StateReader;

class S1d13506 {
   public:
    static constexpr unsigned width = 640, height = 240;
    static constexpr uint32_t dataPort = 0x100000, memoryBase = 0x200000, memoryBytes = 512 * 1024;

    S1d13506();
    void reset(bool clearMemory);
    bool access(uint32_t offset, unsigned bytes, bool write, uint32_t& value);
    void advance(uint64_t ns);
    void frame(std::vector<uint16_t>& rgb565) const;

    void state(StateWriter& a);
    void state(StateReader& a);

   private:
    template <class A> void visitState(A& a);

    struct Blit {
        unsigned op, control, pixelBytes, rop, width, height, pitch;
        uint32_t src, dst;
        uint16_t bg, fg;
        unsigned x = 0, y = 0;
        bool active = false;
    };

    uint32_t reg(unsigned offset, unsigned bytes) const;
    uint8_t readReg(unsigned offset);
    void writeReg(unsigned offset, uint8_t data);
    uint16_t pixel(uint32_t address, unsigned bytes) const;
    void setPixel(uint32_t address, unsigned bytes, uint16_t colour);
    uint32_t blitAddress(bool source) const;
    void stepPixel();
    void emit(uint16_t source);
    void expand(bool bit);
    void startBlit();
    void writeData(uint16_t data);
    uint16_t readData();
    unsigned hostPhase() const;
    unsigned wordsRemaining() const;
    unsigned visibleLines() const;
    unsigned blankLines() const;
    uint64_t displayTime() const;
    uint16_t cursorPixel(unsigned x, unsigned y, uint16_t background) const;

    std::array<uint8_t, 0x200> registers{};
    std::array<std::array<uint8_t, 3>, 256> palette{};
    std::array<uint8_t, 3> lutWrite{};
    unsigned lutChannel = 0;
    std::vector<uint8_t> memory;
    Blit blit{};
    uint64_t frameNs = 0, powerDownNs = 0;
    uint16_t cursorX = 0, cursorY = 0, nextCursorX = 0, nextCursorY = 0;
    uint8_t cursorStart = 0;
    bool cursorPending = false;
};

#endif
