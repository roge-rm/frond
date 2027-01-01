#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>

namespace zaurus {

class LoCoMo {
public:
    static constexpr uint32_t windowSize = 0x2000;
    static constexpr unsigned keyRows = 16;
    static constexpr unsigned keyColumns = 8;

    struct State {
        std::array<uint16_t, 0xf0 / 4> registers{};
        std::array<uint16_t, keyColumns> keys{};
        uint16_t gpioInputs = 0;
    };

    explicit LoCoMo(uint32_t base, uint16_t revision = 0)
        : base_(base), revision_(revision) {
        reset();
    }

    void reset() {
        state_ = {};
        reg(SPIST) = spiWritable;
        reg(SPIRD) = 0xffff;
        reg(DAC) = dacSclReleased | dacSdaReleased;
    }

    const State& state() const { return state_; }
    void restore(const State& state) { state_ = state; }

    void setSpiExchange(std::function<uint8_t(uint8_t)> exchange) { exchange_ = std::move(exchange); }
    bool spiSelected() const { return (reg(SPICT) & 0xc1) == 0x81; }

    bool irq() const { return interruptRequests() != 0; }

    bool gpioOutput(unsigned pin) const {
        return pin < 16 && (reg(GPD) & (1u << pin)) == 0 && (reg(GPO) & (1u << pin)) != 0;
    }

    void setGpioInput(unsigned pin, bool high) {
        if (pin >= 16) return;
        const uint16_t bit = 1u << pin;
        if (((state_.gpioInputs & bit) != 0) == high) return;
        if (high)
            state_.gpioInputs |= bit;
        else
            state_.gpioInputs &= ~bit;
        reg(GIS) |= bit & reg(GPD) & reg(GPE) & reg(high ? GRIE : GFIE);
    }

    void setKey(unsigned row, unsigned column, bool pressed) {
        if (row >= keyRows || column >= keyColumns) return;
        const uint16_t bit = 1u << row;
        auto& keys = state_.keys[column];
        if (pressed && (keys & bit) == 0 && (reg(KSC) & (1u << column)) == 0)
            reg(KIC) |= sourcePending;
        if (pressed)
            keys |= bit;
        else
            keys &= ~bit;
    }

    bool access(uint32_t address, uint8_t size, bool write, void* value) {
        const uint32_t offset = address - base_;
        if (offset >= windowSize || (size != 1 && size != 2 && size != 4) ||
            offset % size != 0)
            return false;

        // Registers are 16 bits wide and spaced four bytes apart.
        const unsigned word = offset & ~3u;
        const unsigned lane = offset & 3u;
        auto* bytes = static_cast<uint8_t*>(value);
        if (write) {
            if (lane >= 2) return true;
            const uint16_t mask = size == 1 ? 0xffu << (8 * lane) : 0xffffu;
            const uint16_t data = size == 1
                ? uint16_t(bytes[0]) << (8 * lane)
                : uint16_t(bytes[0] | (uint16_t(bytes[1]) << 8));
            writeRegister(word, data, mask);
        } else {
            const bool spiLowLane = lane < 2 && shifting();
            if (word == SPIRD && spiLowLane)
                reg(SPIRD) = spiExchange(0xff);
            const uint32_t data = readRegister(word);
            for (unsigned i = 0; i < size; ++i)
                bytes[i] = static_cast<uint8_t>(data >> (8 * (lane + i)));
            if (word == SPIRD && lane < 2)
                reg(SPIST) &= ~spiReadable;
            if (word == SPIST && spiLowLane)
                finishSpiShift();
        }
        return true;
    }

private:
    enum Register : unsigned {
        VER = 0x00, ST = 0x04, ICR = 0x0c,
        KIB = 0x40, KSC = 0x44, KIC = 0x4c,
        SPICT = 0x64, SPIST = 0x68, SPIIS = 0x70, SPIWE = 0x74, SPIIE = 0x78,
        SPIIR = 0x7c, SPITD = 0x80, SPIRD = 0x84,
        GPD = 0x90, GPE = 0x94, GPL = 0x98, GPO = 0x9c,
        GRIE = 0xa0, GFIE = 0xa4, GIS = 0xa8, GWE = 0xac,
        GIE = 0xb0, GIR = 0xb4, LTINT = 0xdc, DAC = 0xe0
    };
    static constexpr uint16_t sourceEnabled = 0x0010;
    static constexpr uint16_t sourcePending = 0x0100;
    static constexpr uint16_t spiReadable = 0x0001;
    static constexpr uint16_t spiWritable = 0x0002;
    static constexpr uint16_t spiComplete = 0x0008;
    static constexpr uint16_t dacSdaReleased = 0x0001;
    static constexpr uint16_t dacSdaLevel = 0x0002;
    static constexpr uint16_t dacSclReleased = 0x0008;

    uint16_t& reg(unsigned offset) { return state_.registers[offset / 4]; }
    uint16_t reg(unsigned offset) const { return state_.registers[offset / 4]; }

    uint16_t keyInputs() const {
        uint16_t rows = 0xffff;
        for (unsigned column = 0; column < keyColumns; ++column) {
            if ((reg(KSC) & (1u << column)) == 0)
                rows &= ~state_.keys[column];
        }
        return rows;
    }

    uint16_t gpioRequests() const { return reg(GIS) & reg(GIE) & reg(GPD); }
    uint16_t spiRequests() const { return reg(SPIIS) & reg(SPIIE) & 0x000f; }

    static bool pendingSource(uint16_t value) {
        return (value & (sourceEnabled | sourcePending)) == (sourceEnabled | sourcePending);
    }

    uint16_t interruptRequests() const {
        uint16_t requests = 0;
        if (pendingSource(reg(KIC))) requests |= 0x0100;
        if (gpioRequests() != 0) requests |= 0x0200;
        if (pendingSource(reg(LTINT))) requests |= 0x0400;
        if (spiRequests() != 0) requests |= 0x0800;
        return requests & ((reg(ICR) & 0x00f0u) << 4);
    }

    uint16_t readRegister(unsigned offset) const {
        switch (offset) {
            case VER: return revision_;
            case ICR: return reg(ICR) | interruptRequests();
            case KIB: return keyInputs();
            case KIC:
            case LTINT: return reg(offset) | ((reg(offset) & sourcePending) != 0);
            case SPIIR: return spiRequests();
            case GPL: return (state_.gpioInputs & reg(GPD) & reg(GPE)) | (reg(GPO) & ~reg(GPD));
            case GIR: return gpioRequests();
            case DAC: return reg(DAC) | ((reg(DAC) & dacSdaReleased) ? dacSdaLevel : 0);
            default: return offset < 0xf0 ? reg(offset) : 0;
        }
    }

    bool shifting() const { return exchange_ && (reg(SPICT) & 0x81) == 0x81; }
    uint8_t spiExchange(uint8_t byte) { return spiSelected() ? exchange_(byte) : 0xff; }

    void finishSpiShift() {
        // The guest polls for the ready bits to fall after a register access.
        const uint16_t status = reg(SPIST);
        const uint16_t next = spiReadable | spiWritable | spiComplete;
        reg(SPIST) = status | next;
        reg(SPIIS) |= next & ~status;
    }

    void writeRegister(unsigned offset, uint16_t value, uint16_t mask) {
        switch (offset) {
            case VER:
            case ST:
            case KIB:
            case SPIST:
            case SPIIR:
            case SPIRD:
            case GPL:
            case GIR: return;
            case ICR: mask &= 0x00ff; break;
            case KIC:
            case LTINT:
                if ((mask & sourcePending) != 0 && (value & sourcePending) == 0)
                    reg(offset) &= ~sourcePending;
                mask &= ~(sourcePending | 1u);
                break;
            case SPIIS: mask &= reg(SPIWE) & 0x000f; break;
            case GIS: mask &= reg(GWE); break;
            case DAC: mask &= ~dacSdaLevel; break;
            default: break;
        }
        if (offset >= 0xf0) return;
        reg(offset) = (reg(offset) & ~mask) | (value & mask);
        if (offset == SPITD && (mask & 0xff) != 0) {
            if (shifting()) {
                spiExchange(reg(SPITD));
                reg(SPIST) &= ~(spiReadable | spiWritable | spiComplete);
            } else {
                reg(SPIRD) = 0xffff;
                reg(SPIST) |= spiReadable | spiComplete;
                reg(SPIIS) |= spiReadable | spiWritable | spiComplete;
            }
        }
    }

    uint32_t base_;
    uint16_t revision_;
    State state_{};
    std::function<uint8_t(uint8_t)> exchange_;
};

}  // namespace zaurus
