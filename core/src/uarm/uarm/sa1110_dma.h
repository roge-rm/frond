#ifndef FROND_SA1110_DMA_H
#define FROND_SA1110_DMA_H

#include <cstdint>
#include <functional>

struct Sa1110Dma {
    static constexpr uint32_t run = 1, irqEnable = 2, error = 4, doneA = 8, startA = 16;
    static constexpr uint32_t doneB = 32, startB = 64, bufferInUse = 128;

    using Memory = std::function<bool(uint32_t address, unsigned width, bool write, uint32_t& value)>;
    using Ready = std::function<bool(unsigned request, bool receive)>;
    using Device = std::function<void(unsigned request, bool receive, uint32_t& value)>;

    static bool access(uint32_t (&channel)[8], unsigned reg, bool write, uint32_t& value);
    static bool transfer(uint32_t (&channel)[8], const Memory&, const Ready&, const Device&);
};

#endif
