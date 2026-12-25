#ifndef FROND_HHE_VZ90_CF_H
#define FROND_HHE_VZ90_CF_H

#include <array>
#include <cstdint>

#include "sony_cf_storage.h"

class HheVz90Cf {
public:
    static constexpr uint32_t attributeBase = 0x80186000;
    static constexpr uint32_t commonBase = 0x80186800;
    static constexpr uint32_t ioBase = 0x80187000;
    static constexpr uint32_t controlBase = 0x80189100;
    static constexpr unsigned irqNumber = 70;

    static constexpr bool handles(uint32_t address) {
        return (address >= attributeBase && address < 0x80188000) ||
               (address >= controlBase && address < controlBase + 0x40);
    }

    bool attachBlock(CfAta::Bus bus) {
        if (!card.attach(bus)) return false;
        updateDetectChanges(true);
        return true;
    }

    void eject() {
        if (!present()) return;
        card.eject();
        updateDetectChanges(false);
    }

    bool present() const { return card.present(); }

    void setWritable(bool writable) { card.setWritable(writable); }

    bool irq() const {
        return (registers[changes] & registers[changeIrqMask] & cardDetectPins) ||
               (ready() && card.irq());
    }

    void reset() {
        registers.fill(0);
        card.reset();
    }

    bool access(uint32_t address, unsigned size, bool write, uint32_t& value) {
        if (!handles(address) || (size != 1 && size != 2 && size != 4) ||
            (address & (size - 1))) return false;

        if (address >= controlBase) {
            if (address & 3) return false;
            controlAccess((address - controlBase) / 4, write, value);
            return true;
        }

        std::array<uint8_t, 4> bytes{};
        for (unsigned lane = 0; lane < size; ++lane)
            bytes[lane] = write ? uint8_t(value >> (lane * 8)) : 0xff;

        if (address < commonBase) card.attribute(address - attributeBase, size, write, bytes.data(), windowEnabled());
        else if (ready() && address >= ioBase) card.io(address - ioBase, size, write, bytes.data());
        else if (ready()) card.common(address - commonBase, size, write, bytes.data());

        if (!write) {
            value = 0;
            for (unsigned lane = 0; lane < size; ++lane)
                value |= uint32_t(bytes[lane]) << (lane * 8);
        }
        return true;
    }

    // The image is supplied by the caller before restoring the socket state.
    template <typename State>
    void saveLoad(State& state) {
        card.saveLoadSectors(state);
        state.DoBuffer(registers.data(), registers.size());
        card.saveLoadCard(state);
    }

    bool restore(bool swapped) {
        if (!card.validState()) return false;
        if (!swapped) return card.stateFitsCard();
        // Report the card change.
        if (card.sectorsInState()) updateDetectChanges(false);
        if (present()) updateDetectChanges(true);
        card.adoptCard();
        return true;
    }

private:
    static constexpr unsigned status = 0x10 / 4;
    static constexpr unsigned changes = 0x14 / 4;
    static constexpr unsigned control = 0x24 / 4;
    static constexpr unsigned power = 0x2c / 4;
    static constexpr unsigned fallingEdges = 0x30 / 4;
    static constexpr unsigned changeIrqMask = 0x34 / 4;
    static constexpr unsigned clearChanges = 0x38 / 4;
    static constexpr uint8_t cardDetectPins = 0xc0;
    static constexpr uint8_t outputs = 0x80, resetPin = 0x10, supply = 1;

    bool windowEnabled() const {
        return present() && (registers[power] & supply) &&
               (registers[control] & (outputs | resetPin)) == outputs;
    }

    bool ready() const { return windowEnabled() && !card.resetAsserted(); }

    void updateDetectChanges(bool inserted) {
        const unsigned edges = registers[fallingEdges];
        registers[changes] |= cardDetectPins & (inserted ? edges : ~edges);
    }

    void controlAccess(unsigned index, bool write, uint32_t& value) {
        static constexpr std::array<uint8_t, 4> signature{2, 1, 0, 0};
        if (!write) {
            if (index < signature.size()) value = signature[index];
            else if (index == status) value = present() ? uint32_t(ready()) : cardDetectPins;
            else value = registers[index];
            return;
        }

        if (index == clearChanges) {
            registers[changes] &= ~value;
        } else if (index > changes) {
            const bool wasEnabled = windowEnabled();
            const bool resetAsserted = index == control && !(registers[index] & resetPin) &&
                                       (value & resetPin);
            registers[index] = uint8_t(value);
            if (resetAsserted || (wasEnabled && !windowEnabled())) card.reset();
        }
    }

    std::array<uint8_t, 16> registers{};
    SonyCfStorage card;
};

#endif
