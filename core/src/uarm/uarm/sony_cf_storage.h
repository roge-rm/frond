#ifndef FROND_SONY_CF_STORAGE_H
#define FROND_SONY_CF_STORAGE_H

#include <cstdint>

#include "cf_ata.h"

// A CF storage card as Sony's CFLib and CFStorageLib drive it, for the slot controllers of the NX and VZ90.
// The controller decodes the windows and says when the card has power.
class SonyCfStorage {
public:
    bool attach(CfAta::Bus bus) {
        if (present() || !bus.sectors || bus.sectors > CfAta::maxSectors ||
            !bus.read || !bus.write || !bus.flush) return false;
        backing = bus;
        backing.removable = true;
        backing.irqChanged = nullptr;
        backing.legacyCapacity = true;  // CFStorageLib uses the sector count in words 7 and 8.
        savedSectors = bus.sectors;
        reset();
        return true;
    }

    void eject() {
        backing = {};
        savedSectors = 0;
        reset();
    }

    bool present() const { return backing.sectors != 0; }

    void setWritable(bool writable) {
        if (!present()) return;
        backing.writable = writable;
        if (!writable) ata.AbortWrite(backing);
    }

    void reset() {
        config = {};
        ata = {};
    }

    bool resetAsserted() const { return config.ResetAsserted(); }
    bool ioMode() const { return config.IoMode(); }
    bool irq() const { return config.IoMode() && ata.Irq(); }

    // The three windows. A read leaves the lanes the card doesn't drive as they were.
    void attribute(uint32_t offset, unsigned size, bool write, uint8_t* bytes, bool powered) {
        for (unsigned lane = 0; lane < size; ++lane) {
            // CFSlot reads MANFID before probing fixed-disk functions.
            const auto value = config.Attribute(offset + lane, write, bytes[lane], powered,
                                                powered && !config.ResetAsserted(), ata.PendingIrq(), false,
                                                true /* primaryModes */, true /* includeManufacturer */);
            if (!write) bytes[lane] = value;
            if (write && powered && offset + lane == CfConfig::base && config.ResetAsserted()) ata = {};
        }
    }

    void io(uint32_t offset, unsigned size, bool write, uint8_t* bytes) {
        const auto mode = config.IoMode();
        if (mode < 1 || mode > 3) return;
        const unsigned task = mode == 2 ? 0x1f0 : mode == 3 ? 0x170 : 0;
        const unsigned alternate = task + 0x206;
        const unsigned registers = mode == 1 ? 16 : 8;
        if (offset - task < registers)
            taskAccess(offset - task, size, write, bytes);
        else if (offset - alternate < 2)
            taskAccess(offset - alternate + 0xe, size, write, bytes);
    }

    void common(uint32_t offset, unsigned size, bool write, uint8_t* bytes) {
        if (config.IoMode()) return;
        if (offset < 16) taskAccess(offset, size, write, bytes);
        if (offset >= 0x400 && offset < 0x800) taskAccess(offset & 1 ? 9 : 0, size, write, bytes);
    }

    template <typename State>
    void saveLoadSectors(State& state) { state.Do32(savedSectors); }

    template <typename State>
    void saveLoadCard(State& state) {
        config.SaveLoad(state);
        ata.SaveLoad(state);
    }

    uint32_t sectorsInState() const { return savedSectors; }
    bool validState() const { return savedSectors <= CfAta::maxSectors && ata.ValidTransfer(savedSectors); }
    bool stateFitsCard() const { return savedSectors == backing.sectors; }
    // Carries on with the state of the same card.
    void restoreCard(const SonyCfStorage& saved) {
        config = saved.config;
        ata = saved.ata;
    }
    // Starts the card now in the slot afresh, without the old card's ATA transfer.
    void adoptCard() {
        savedSectors = backing.sectors;
        reset();
    }

private:
    void taskAccess(unsigned reg, unsigned size, bool write, uint8_t* bytes) {
        if (reg == 0 || reg == 8 || reg == 9) {
            ata.Access(backing, reg, size, write, bytes);
        } else {
            for (unsigned lane = 0; lane < size && reg + lane < 16; ++lane)
                ata.Access(backing, reg + lane, 1, write, bytes + lane);
        }
    }

    CfConfig config;
    CfAta ata;
    CfAta::Bus backing{};
    uint32_t savedSectors = 0;
};

#endif
