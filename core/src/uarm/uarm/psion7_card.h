#ifndef FROND_PSION7_CARD_H
#define FROND_PSION7_CARD_H

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>

#include "cf_ata.h"
#include "sdcard.h"
#include "soc_SA11x0.h"

class Psion7Card {
   public:
    bool present() const { return store && store->epoch() == epoch; }
    bool ready() const { return present() && power && !reset && !config.ResetAsserted(); }
    bool interrupt() const { return ready() && config.IoMode() && ata.Irq(); }
    bool writeProtected() const { return protectedCard; }
    bool reading() const { return ready() && ata.Reading(); }

    void setReadDelay(uint32_t ns) { readDelay = ns; }
    uint64_t nsToEvent() const { return readLeft ? readLeft : UINT64_MAX; }
    bool advance(uint64_t ns) {
        if (!readLeft) return false;
        if (ns < readLeft) {
            readLeft -= uint32_t(ns);
            return false;
        }
        readLeft = 0;
        if (present()) ata.FinishReadDelay(bus());
        else resetController();
        return true;
    }

    bool attach(SdCardStore& card, bool locked) {
        if (present() || !card.sectorCount() || card.sectorCount() > CfAta::maxSectors) return false;
        store = &card;
        epoch = card.epoch();
        protectedCard = locked;
        resetController();
        return true;
    }

    void detach() {
        store = nullptr;
        resetController();
    }

    void setWriteProtected(bool locked) {
        protectedCard = locked;
        if (locked && present()) ata.AbortWrite(bus());
    }

    void setPins(bool powered, bool heldReset) {
        if ((power && !powered) || (!reset && heldReset)) resetController();
        power = powered;
        reset = heldReset;
    }

    void resetController() {
        ata = {};
        config = {};
        readLeft = 0;
    }

    unsigned readIoDataHalfwords(uint16_t* words, unsigned count) {
        return ready() && config.IoMode() == 1 ? ata.ReadBufferedHalfwords(words, count) : 0;
    }

    bool readIoDataWord(uint32_t& word) {
        uint16_t halfword;
        if (readIoDataHalfwords(&halfword, 1) != 1) return false;
        word = 0xffff0000u | halfword;
        return true;
    }

    bool access(Sa11x0::CardSpace space, uint32_t offset, unsigned size, bool write, uint32_t& word) {
        if (!write) word = UINT32_MAX;
        if (!present() || !power || reset) return true;
        uint8_t bytes[4];
        std::memcpy(bytes, &word, size);
        if (space == Sa11x0::CardSpace::attribute) {
            for (unsigned i = 0; i < size; ++i) {
                const auto value = config.Attribute(offset + i, write, bytes[i], true, ready(), ata.PendingIrq(),
                                                    false, true);
                if (!write) bytes[i] = value;
            }
            if (config.ResetAsserted()) ata = {};
        } else if (ready() && ((space == Sa11x0::CardSpace::io) == bool(config.IoMode()))) {
            auto reg = [this, space](uint32_t address) {
                if (space != Sa11x0::CardSpace::io || config.IoMode() == 1) return address & 15u;
                const uint32_t base = config.IoMode() == 3 ? 0x170 : 0x1f0;
                if (address == base + 0x206) return 14u;
                return address >= base && address - base < 8 ? address - base : 16u;
            };
            const auto task = reg(offset);
            if (task == 0 || task == 8 || task == 9) {
                // The socket transfers one ATA halfword even on a word access.
                ata.Access(bus(), task, std::min(size, 2u), write, bytes);
            } else {
                for (unsigned i = 0; i < size; i += 2) {
                    const auto part = reg(offset + i);
                    if (part < 16) ata.Access(bus(), part, size == 1 ? 1 : 2, write, bytes + i);
                }
            }
        }
        if (readLeft && !ata.WaitingToRead()) readLeft = 0;
        if (!write) std::memcpy(&word, bytes, size);
        return true;
    }

    template <class A> bool state(A& a, SdCardStore& card, bool allowSwap, bool* removedOnLoad = nullptr) {
        uint32_t sectors = present() ? uint32_t(store->sectorCount()) : 0;
        std::string identity = sectors ? store->getId() : "";
        a.Do32(sectors).DoString(identity, SD_CARD_ID_MAX_LEN).DoBool(protectedCard).DoBool(power).DoBool(reset);
        config.SaveLoad(a);
        ata.SaveLoad(a);
        if (readDelay) a.Do32(readLeft);
        a.Require(readLeft <= readDelay && bool(readLeft) == ata.WaitingToRead(), "ATA read deadline");
        a.Require(sectors <= CfAta::maxSectors && ata.ValidTransfer(sectors), "Series 7 ATA transfer");
        if constexpr (A::loading) {
            if (!a.ok()) return false;
            const bool matches = sectors == card.sectorCount() && identity == card.getId();
            if (sectors && !matches) {
                if (!allowSwap) return false;
                detach();
                if (removedOnLoad) *removedOnLoad = true;
            } else if (sectors) {
                store = &card;
                epoch = store->epoch();
            } else {
                store = nullptr;
            }
        }
        return true;
    }

   private:
    CfAta ata;
    CfConfig config;
    SdCardStore* store = nullptr;
    uint64_t epoch = 0;
    uint32_t readDelay = 0, readLeft = 0;
    bool protectedCard = false, power = false, reset = false;

    CfAta::Bus bus() {
        const auto defer = [](void* context) {
            auto& card = *static_cast<Psion7Card*>(context);
            card.readLeft = card.readDelay;
        };
        return {uint32_t(store->sectorCount()), !protectedCard, true, this,
                [](void* c, uint32_t sector, uint8_t* data) {
                    return static_cast<Psion7Card*>(c)->store->read(sector, data);
                },
                [](void* c, uint32_t sector, const uint8_t* data) {
                    return static_cast<Psion7Card*>(c)->store->write(sector, data);
                },
                [](void* c) { return bool(static_cast<Psion7Card*>(c)->store->snapshot()); },
                nullptr, readDelay ? +defer : nullptr};
    }
};

#endif
