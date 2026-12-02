#ifndef FROND_PSION_ETNA_H
#define FROND_PSION_ETNA_H

#include <array>
#include <cstdint>
#include <cstring>

#include "cf_ata.h"
#include "sdcard.h"

// ETNA socket A on the Series 5mx. The board routes its card IRQ and door switch separately.
class PsionEtna {
   public:
    static constexpr uint32_t cardBase = 0x40000000, windowSize = 0x04000000;
    static constexpr uint8_t portA = 0x0c, cardIrq = 1;
    using CardId = std::array<uint8_t, SD_CARD_ID_MAX_LEN>;

    bool present() const { return sectors && epoch == sdCardStore(1).epoch(); }
    bool powered() const { return present() && (socketControl & socketPower) && !powerDisabled; }
    bool ready() const { return powered() && !(socketControl & socketReset) && !config.ResetAsserted(); }
    bool interrupt() const { return present() && (pending & mask); }

    bool attach(bool locked) {
        const auto& store = sdCardStore(1);
        if (present() || !store.sectorCount() || store.sectorCount() > CfAta::maxSectors ||
            std::strlen(store.getId()) != id.size()) return false;
        std::memcpy(id.data(), store.getId(), id.size());
        sectors = uint32_t(store.sectorCount());
        epoch = store.epoch();
        writeProtected = locked;
        resetCard();
        return true;
    }

    void detach() {
        sectors = 0;
        id = {};
        resetCard();
    }

    void reset() {
        port = wake = pending = mask = socketControl = socketB0 = socketB1 = 0;
        powerDisabled = false;
        resetCard();
    }

    void setPowerDisabled(bool disabled) {
        const bool wasPowered = powered();
        powerDisabled = disabled;
        if (wasPowered && !powered()) resetCard();
    }

    void setWriteProtected(bool locked) {
        writeProtected = locked;
        if (locked) ata.AbortWrite(bus());
    }

    uint8_t readReg(unsigned offset, bool eepromBit, bool bootFlash) const {
        switch (offset) {
            case 0x06: return pending;
            case 0x07: return mask;
            // The Pro bootloader also reads the first socket's status at 0x0a.
            case 0x0a: if (!bootFlash) return 0; [[fallthrough]];
            case 0x09: return present() ? uint8_t(0x38 | (ready() ? 0x80 : 0) |
                                                    (writeProtected ? 0x40 : 0)) : 1;
            case 0x0b: return socketControl;
            case portA: return (port & ~8u) | (eepromBit ? 8u : 0u);
            case 0x0d: return socketB0;
            case 0x0e: return socketB1;
            case 0x0f: return wake;
            default: return 0;
        }
    }

    void writeReg(unsigned offset, uint8_t value) {
        switch (offset) {
            case 0x06: case 0x08: pending &= ~value; break;
            case 0x07: mask = value; break;
            case 0x0b: {
                const bool wasReady = ready();
                const bool wasPowered = powered();
                socketControl = value;
                if ((wasPowered && !powered()) || (wasReady && !ready())) resetCard();
                break;
            }
            case portA: port = value; break;
            case 0x0d: socketB0 = value; break;
            case 0x0e: socketB1 = value; break;
            case 0x0f: wake = value; break;
        }
    }

    void accessCard(uint32_t offset, unsigned size, bool write, uint8_t* data, bool dataPort16 = false) {
        const unsigned window = offset / windowSize;
        const uint32_t address = offset % windowSize;
        if (window == 0) {
            for (unsigned i = 0; i < size; ++i) {
                const uint8_t value = config.Attribute(address + i, write, write ? data[i] : 0,
                                                       powered(), ready(), ata.PendingIrq());
                if (!write) data[i] = value;
            }
            if (write) {
                if (config.ResetAsserted()) resetAta();
                else ataChanged();
            }
        } else if (ready() && (window == 1 || config.IoMode())) {
            const auto reg = address & 15;
            // Series 5 EKern uses a word access for each halfword on the 16-bit data port.
            if (dataPort16 && size == 4 && (reg == 0 || reg == 8 || reg == 9)) {
                if (!write) data[2] = data[3] = 0;
                size = 2;
            }
            ata.Access(bus(), reg, size, write, data);
        } else if (!write) {
            std::memset(data, 0xff, size);
        }
    }

    // Bytes reads at offset can take from the ATA data register before its sector ends, 0 where they don't
    // reach it (accessCard's routing).
    unsigned cardDataReadable(uint32_t offset) const {
        const unsigned window = offset / windowSize, reg = offset % windowSize & 15;
        if (window == 0 || !ready() || !(window == 1 || config.IoMode()) || (reg != 0 && reg != 8 && reg != 9))
            return 0;
        return ata.ReadableBytes();
    }

    template <typename A>
    void state(A& a) {
        uint32_t count = present() ? sectors : 0;
        CardId card = count ? id : CardId{};
        stateFields(a, count, card);
    }

    template <typename A>
    bool restore(A& a, const PsionEtna& live, bool allowSwap, bool& swapped) {
        stateFields(a, sectors, id);
        if (sectors > CfAta::maxSectors || (sectors == 0) != (id == CardId{}) ||
            !ata.ValidTransfer(sectors))
            return false;
        const auto liveSectors = live.present() ? live.sectors : 0;
        swapped = sectors != liveSectors || (sectors && id != live.id);
        if (swapped) {
            if (!allowSwap || (sectors && liveSectors)) return false;
            sectors = liveSectors;
            id = liveSectors ? live.id : CardId{};
            resetCard();
        }
        epoch = live.epoch;
        writeProtected = live.writeProtected;
        ireq = ready() && config.IoMode() && ata.Irq();
        if (writeProtected) ata.AbortWrite(bus());
        return true;
    }

    uint8_t port = 0, wake = 0;

   private:
    // Socket A ENABLE and RESET in ETNA's socket-control register.
    static constexpr uint8_t socketPower = 1, socketReset = 2;

    template <typename A>
    void stateFields(A& a, uint32_t& count, CardId& card) {
        a.Do8(port).Do8(wake).Do8(pending).Do8(mask).Do8(socketControl).Do8(socketB0).Do8(socketB1)
            .DoBool(powerDisabled).Do32(count).DoBuffer(card.data(), card.size());
        config.SaveLoad(a);
        ata.SaveLoad(a);
    }

    CfAta::Bus bus() {
        return {sectors, !writeProtected, true, this,
                [](void*, uint32_t sector, uint8_t* data) { return sdCardStore(1).read(sector, data); },
                [](void*, uint32_t sector, const uint8_t* data) { return sdCardStore(1).write(sector, data); },
                [](void*) { return bool(sdCardStore(1).snapshot()); },
                [](void* self) { static_cast<PsionEtna*>(self)->ataChanged(); }};
    }

    void ataChanged() {
        const bool request = ready() && config.IoMode() && ata.Irq();
        if (request && !ireq) pending |= cardIrq;
        ireq = request;
    }

    void resetAta() {
        ata = {};
        ireq = false;
        pending &= ~cardIrq;
    }
    void resetCard() {
        config = {};
        resetAta();
    }

    CfAta ata;
    CfConfig config;
    CardId id{};
    uint64_t epoch = 0;
    uint32_t sectors = 0;
    bool writeProtected = false, powerDisabled = false, ireq = false;
    uint8_t pending = 0, mask = 0, socketControl = 0, socketB0 = 0, socketB1 = 0;
};

#endif
