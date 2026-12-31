#ifndef FROND_GEOFOX_PCCARD_H
#define FROND_GEOFOX_PCCARD_H

#include <cstdint>
#include <cstring>

#include "HardwareLab.h"
#include "cf_ata.h"

// The Geofox socket exposes its pin status on CS3 and uses the CL-PS7110
// PCMCIA bus modes on CS7. Power and reset are GPIO outputs.
class GeofoxPcCard {
   public:
    static constexpr uint32_t registerBase = 0x30000000, cardBase = 0x70000000;
    static constexpr uint32_t windowSize = 0x04000000, size = 4 * windowSize;

    struct Pins {
        bool powerEnabled = false;
        bool resetAsserted = false;
    };

    bool present() const { return backend.sectors != 0; }
    bool detected() const { return present() && frondLab::Current().cardOnline; }
    bool powered() const { return detected() && pins.powerEnabled && frondLab::Current().cardPower; }
    bool ready() const { return powered() && !pins.resetAsserted && !config.ResetAsserted(); }
    bool interrupt() const { return ready() && config.IoMode() && ata.Irq() && frondLab::Current().cardIrq; }

    uint8_t status() const {
        if (!detected()) return 0x06;
        // Active-low CD1/CD2, VS1 grounded and VS2 open for a 3.3 V card.
        const uint8_t voltage = 0x10;
        const uint8_t batteryGood = powered() ? 0x60 : 0;
        const uint8_t writeProtect = !backend.writable && !config.IoMode() ? 1 : 0;
        const uint8_t readyPin = (config.IoMode() ? !interrupt() : ready()) && powered() ? 0x80 : 0;
        return voltage | batteryGood | writeProtect | readyPin;
    }

    bool attach(const CfAta::Bus& bus) {
        if (present() || !bus.sectors || bus.sectors > CfAta::maxSectors ||
            !bus.read || !bus.write || !bus.flush) return false;
        backend = bus;
        resetCard();
        return true;
    }

    void detach() {
        backend = {};
        resetCard();
    }

    void reset() {
        pins = {};
        resetCard();
    }

    void setPins(Pins value) {
        syncSocket();
        if ((pins.powerEnabled && !value.powerEnabled) || (!pins.resetAsserted && value.resetAsserted))
            resetCard();
        pins = value;
    }

    void setWriteProtected(bool locked) {
        backend.writable = !locked;
        if (locked) ata.AbortWrite(backend);
    }

    uint32_t sectors() const { return backend.sectors; }

    template <class A> void state(A& a, uint32_t& sectors) {
        syncSocket();
        a.Do32(sectors).DoBool(pins.powerEnabled).DoBool(pins.resetAsserted);
        config.SaveLoad(a);
        ata.SaveLoad(a);
        a.Require(sectors <= CfAta::maxSectors && ata.ValidTransfer(sectors), "Geofox PC Card");
    }

    void restoreBus(const GeofoxPcCard* live, bool swapped) {
        backend = live ? live->backend : CfAta::Bus{};
        if (swapped) resetCard();
        else if (!backend.writable) ata.AbortWrite(backend);
    }

    bool access(uint32_t offset, unsigned bytes, bool write, uint8_t* data) {
        if ((bytes != 1 && bytes != 2 && bytes != 4) || offset >= size ||
            bytes > windowSize - offset % windowSize)
            return false;

        syncSocket();
        const unsigned window = offset / windowSize;
        const uint32_t address = offset % windowSize;
        if (!powered() || pins.resetAsserted ||
            (window != 0 && (!ready() || (window == 1 ? config.IoMode() : !config.IoMode())))) {
            if (!write) std::memset(data, 0xff, bytes);
            return true;
        }

        switch (window) {
            case 0:
                for (unsigned i = 0; i < bytes; ++i) {
                    const auto value = config.Attribute(address + i, write, write ? data[i] : 0,
                                                        powered(), ready(), ata.PendingIrq());
                    if (!write) data[i] = value;
                }
                if (config.ResetAsserted()) ata = {};
                break;
            case 1:
                // Common memory splits a word into two 16-bit bus cycles.
                ata.Access(backend, address & 15, bytes > 2 ? 2 : bytes, write, data);
                if (bytes == 4) ata.Access(backend, (address + 2) & 15, 2, write, data + 2);
                break;
            case 2:
                for (unsigned i = 0; i < bytes; ++i)
                    ata.Access(backend, (address + i) & 15, 1, write, data + i);
                break;
            case 3: {
                // The 7110 puts A25 on card A1 and executes one 16-bit I/O cycle per word.
                const unsigned reg = (address & 13) | ((address >> 24) & 2);
                if (bytes == 4 && !write) data[2] = data[3] = 0;
                ata.Access(backend, reg, bytes > 2 ? 2 : bytes, write, data);
                break;
            }
        }
        return true;
    }

   private:
    CfAta::Bus backend{};
    CfAta ata;
    CfConfig config;
    Pins pins;

    uint64_t generation{};
    void syncSocket() {
        if (generation != frondLab::Current().cardGeneration) resetCard();
    }

    void resetCard() {
        generation = frondLab::Current().cardGeneration;
        ata = {};
        config = {};
    }
};

#endif
