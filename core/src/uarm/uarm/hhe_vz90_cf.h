#ifndef FROND_HHE_VZ90_CF_H
#define FROND_HHE_VZ90_CF_H

#include <array>
#include <cstdint>

#include "cf_ata.h"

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
        if (present() || !bus.sectors || bus.sectors > CfAta::maxSectors ||
            !bus.read || !bus.write || !bus.flush) return false;

        backing = bus;
        backing.removable = true;
        backing.irqChanged = nullptr;
        backing.legacyCapacity = true;  // CFStorageLib uses the sector count in words 7 and 8.
        savedSectors = bus.sectors;
        updateDetectChanges(true);
        resetCard();
        return true;
    }

    void eject() {
        if (!present()) return;
        backing = {};
        savedSectors = 0;
        updateDetectChanges(false);
        resetCard();
    }

    bool present() const { return backing.sectors != 0; }

    void setWritable(bool writable) {
        if (!present()) return;
        backing.writable = writable;
        if (!writable) ata.AbortWrite(backing);
    }

    bool irq() const {
        return (registers[changes] & registers[changeIrqMask] & cardDetectPins) ||
               (ready() && config.IoMode() && ata.Irq());
    }

    void reset() {
        registers.fill(0);
        resetCard();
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

        if (address < commonBase) {
            for (unsigned lane = 0; lane < size; ++lane) {
                const auto offset = address - attributeBase + lane;
                // CFSlot reads MANFID before probing fixed-disk functions.
                const auto filtered = config.Attribute(offset, write, bytes[lane], windowEnabled(),
                                                       ready(), ata.PendingIrq(), false,
                                                       true /* primaryModes */, true /* includeManufacturer */);
                if (!write) bytes[lane] = filtered;
                if (write && windowEnabled() && offset == CfConfig::base && config.ResetAsserted())
                    ata = {};
            }
        } else if (ready()) {
            const auto offset = address >= ioBase ? address - ioBase : address - commonBase;
            const auto mode = config.IoMode();
            if (address >= ioBase && mode >= 1 && mode <= 3) {
                const unsigned task = mode == 2 ? 0x1f0 : mode == 3 ? 0x170 : 0;
                const unsigned alternate = task + 0x206;
                const unsigned registers = mode == 1 ? 16 : 8;
                if (offset - task < registers)
                    taskAccess(offset - task, size, write, bytes.data());
                else if (offset - alternate < 2)
                    taskAccess(offset - alternate + 0xe, size, write, bytes.data());
            } else if (address < ioBase && !mode) {
                if (offset < 16) taskAccess(offset, size, write, bytes.data());
                if (offset >= 0x400 && offset < 0x800)
                    taskAccess(offset & 1 ? 9 : 0, size, write, bytes.data());
            }
        }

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
        state.Do32(savedSectors).DoBuffer(registers.data(), registers.size());
        config.SaveLoad(state);
        ata.SaveLoad(state);
    }

    bool restore(bool swapped) {
        if (savedSectors > CfAta::maxSectors || !ata.ValidTransfer(savedSectors)) return false;
        if (!swapped) return savedSectors == backing.sectors;
        // Report the card change without resuming the old card's ATA transfer.
        if (savedSectors) updateDetectChanges(false);
        if (present()) updateDetectChanges(true);
        savedSectors = backing.sectors;
        resetCard();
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

    bool ready() const { return windowEnabled() && !config.ResetAsserted(); }

    void updateDetectChanges(bool inserted) {
        const unsigned edges = registers[fallingEdges];
        registers[changes] |= cardDetectPins & (inserted ? edges : ~edges);
    }

    void resetCard() {
        config = {};
        ata = {};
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
            if (resetAsserted || (wasEnabled && !windowEnabled())) resetCard();
        }
    }

    void taskAccess(unsigned reg, unsigned size, bool write, uint8_t* bytes) {
        if (reg == 0 || reg == 8 || reg == 9) {
            ata.Access(backing, reg, size, write, bytes);
        } else {
            for (unsigned lane = 0; lane < size && reg + lane < 16; ++lane)
                ata.Access(backing, reg + lane, 1, write, bytes + lane);
        }
    }

    std::array<uint8_t, 16> registers{};
    CfConfig config;
    CfAta ata;
    CfAta::Bus backing{};
    uint32_t savedSectors = 0;
};

#endif
