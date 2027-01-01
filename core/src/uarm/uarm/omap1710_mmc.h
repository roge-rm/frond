#ifndef FROND_OMAP1710_MMC_H
#define FROND_OMAP1710_MMC_H

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdint>
#include <vector>

#include "LegacyCardGeometry.h"
#include "omap1_peripherals.h"
#include "sdcard.h"
#include "vSD.h"

class Omap1710Mmc {
   public:
    static constexpr uint32_t base = 0xfffb7c00, dataAddress = base + 0x20;
    static constexpr unsigned irq = 74, dmaTx = 54, dmaRx = 55;

    // Cards past 1 GiB with 1024-byte blocks go in too.
    const bool wideBlocks;

    explicit Omap1710Mmc(bool wideBlocks = false) : wideBlocks(wideBlocks) {}
    Omap1710Mmc(const Omap1710Mmc&) = delete;
    Omap1710Mmc& operator=(const Omap1710Mmc&) = delete;

    bool mount(bool locked) {
        const auto sectors = sdCardSectorCount();
        if (!mmcCardFits(sectors, wideBlocks)) return false;
        if (!card) card = vsdInit(sdCardRead, sdCardWrite, sectors, true);
        if (!card) return false;
        vsdSetLegacyMmc(card, true);
        vsdReset(card, sectors);
        vsdSetWriteProtect(card, locked);
        epoch = sdCardEpoch();
        remainingBlocks = 0;
        return true;
    }

    // An SD card, for boards whose driver speaks SD. Works before the host's card is back after a load.
    bool mountSd(uint32_t sectors) {
        if (!sectors) return false;
        if (!card) card = vsdInit(sdCardRead, sdCardWrite, sectors);
        if (!card) return false;
        vsdSetNoLock(card, plainCard);
        vsdReset(card, sectors);
        reportsBusy = true;
        remount();
        remainingBlocks = 0;
        return true;
    }

    // The card the Treo 600's driver needs: CMD5 passes without counting as illegal in the next status, and
    // there is no password lock, which the driver's format would erase the card with.
    void setPlainCard() { plainCard = true; }

    // Takes the host card that is in now as the same one.
    void remount() { epoch = sdCardEpoch(); }

    VSD* sdCard() const { return card; }

    // 16 bit words left in the block being moved.
    unsigned blockWords() const { return (blockLength - cursor + 1) / 2; }

    void unmount() {
        if (remainingBlocks) finish(dataTimeout);
        std::free(card);
        card = nullptr;
    }

    ~Omap1710Mmc() { std::free(card); }

    void setWriteProtect(bool enabled) { if (card) vsdSetWriteProtect(card, enabled); }

    bool present() const { return externalSlot ? slotCard != nullptr : card && epoch == sdCardEpoch(); }

    void selectCard(VSD* selected, bool on) {
        if (remainingBlocks && (selected != slotCard || !on)) finish(dataTimeout);
        externalSlot = true;
        slotCard = selected;
        powered = on;
    }
    bool irqPending() const { return status() & regs[5]; }

    void power(bool on) {
        const bool available = present();
        if (remainingBlocks && (!on || !available)) finish(dataTimeout);
        if (on == powered) return;
        powered = on;
        if (!on && available) vsdPowerOff(activeCard());
    }

    unsigned clocksPerWord() const {
        // 252 MHz CPU, 48 MHz MMC source and 16 data bits per word.
        return std::max<unsigned>(1, regs[3] & 0xff) * (regs[3] & 0x8000 ? 21 : 84);
    }

    uint64_t transferClocks(unsigned words, unsigned cpuHz, unsigned sourceHz) const {
        const unsigned width = regs[3] & 0x8000 ? 4 : 1;
        const unsigned divider = std::max<unsigned>(1, regs[3] & 0xff);
        const uint64_t clocks = uint64_t(words) * divider * (16 / width) * cpuHz;
        return (clocks + sourceHz - 1) / sourceHz;
    }

    bool sending() const { return writing; }

    bool dmaReady(bool write) const {
        return remainingBlocks && writing == write && present() && powered &&
               (regs[11] & (write ? dmaWrite : dmaRead));
    }

    bool data(bool write, uint32_t& value) {
        if (!remainingBlocks || write != writing) return false;
        if (!present() || !powered) {
            finish(dataTimeout);
            return false;
        }
        if (!cursor && !write && vsdDataXferBlockFromCard(activeCard(), block.data(), blockLength) != SdDataOk) {
            finish(dataTimeout);
            return false;
        }
        if (!write) value = 0;
        for (unsigned i = 0; i < 2 && cursor < blockLength; ++i) {
            if (write) block[cursor] = value >> (i * 8);
            else value |= uint32_t(block[cursor]) << (i * 8);
            ++cursor;
        }
        if (cursor == blockLength) {
            if (write && vsdDataXferBlockToCard(activeCard(), block.data(), blockLength) != SdDataOk) {
                finish(dataTimeout);
                return false;
            }
            cursor = 0;
            if (!--remainingBlocks) finish(write && reportsBusy ? endData | endBusy : endData);
        }
        return true;
    }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if ((offset & 3) || size != 2 || offset >= regs.size() * 4) return false;
        switch (offset / 4) {
            case 0:
                if (write) command(value);
                else value = regs[0];
                return true;
            case 4:
                if (write) regs[4] &= ~value;
                else value = status();
                return true;
            case 8:
                if (!data(write, value) && !write) value = 0;
                return true;
            case 15:
                if (!write) value = 0x20;
                return true;
            case 25:
                if (write && (value & 2)) {
                    regs.fill(0);
                    remainingBlocks = 0;
                    if (present()) vsdStopTransfer(activeCard());
                }
                return omap1::readWrite(regs[25], write, value);
            case 26:
                if (!write) value = 1;
                return true;
            default:
                return omap1::readWrite(regs[offset / 4], write, value);
        }
    }

    // The controller without its card.
    template <class Helper>
    void state(Helper& h) {
        h.DoBool(powered).DoBool(writing).Do32(remainingBlocks).Do32(blockLength).Do32(cursor);
        h.DoBuffer(block.data(), block.size());
        for (auto& reg : regs) h.Do16(reg);
    }
    bool valid() const {
        return remainingBlocks <= 2048 && blockLength <= block.size() && cursor <= blockLength &&
               (!remainingBlocks || (blockLength && cursor < blockLength));
    }

    // The registers, the block under way and the card's own state. Loading needs the card's image in place.
    template <class A> void archive(A& a) {
        bool inserted = present();
        a.DoBool(inserted).DoBool(powered).DoBool(writing).Do32(remainingBlocks).Do32(blockLength).Do32(cursor);
        a.DoBuffer(block.data(), block.size());
        a.DoBuffer16(regs.data(), regs.size());
        a.Require(remainingBlocks <= 2048 && blockLength <= block.size() && cursor <= blockLength &&
                  (!remainingBlocks || (inserted && blockLength && cursor < blockLength)),
                  "OMAP1710 MMC transfer");

        std::vector<uint8_t> state;
        if constexpr (!A::loading) {
            if (inserted) vsdMachineSave(card, state);
        }
        a.DoVector(state, 2048);
        if constexpr (A::loading) {
            if (!a.ok()) return;
            if (!inserted) {
                a.Require(state.empty(), "OMAP1710 absent MMC state");
                return;
            }
            // Mount sets up callbacks and identifies the current backing without touching its bytes.
            const auto remaining = remainingBlocks;
            a.Require(mount(false), "OMAP1710 MMC backing");
            remainingBlocks = remaining;
            if (a.ok()) a.Require(vsdMachineLoad(card, state.data(), state.size()), "OMAP1710 MMC protocol");
        }
    }

   private:
    friend struct HelenMmc;
    friend struct Omap1710SnapshotCodec;
    friend struct Omap2420SnapshotCodec;

    static constexpr uint16_t endCommand = 1, endData = 1 << 3, endBusy = 1 << 4,
                              dataTimeout = 1 << 5, commandTimeout = 1 << 7, fifoFull = 1 << 10,
                              fifoEmpty = 1 << 11, ocrBusy = 1 << 12, cardError = 1 << 14;
    static constexpr unsigned dmaRead = 1 << 15, dmaWrite = 1 << 7;

    VSD* card = nullptr;
    VSD* slotCard = nullptr;
    bool externalSlot = false;
    // The card's programming time after a write ends in an end-of-busy status, which Palm's driver waits for.
    bool reportsBusy = false;
    bool plainCard = false;
    VSD* activeCard() const { return externalSlot ? slotCard : card; }
    uint64_t epoch = 0;
    bool powered = false, writing = false;
    unsigned remainingBlocks = 0, blockLength = 0, cursor = 0;
    std::array<uint8_t, 2048> block{};
    std::array<uint16_t, 27> regs{};

    unsigned status() const {
        unsigned result = regs[4];
        if (remainingBlocks && !writing && !(regs[11] & dmaRead)) result |= fifoFull;
        if (remainingBlocks && writing && !(regs[11] & dmaWrite)) result |= fifoEmpty;
        return result;
    }

    void finish(uint16_t event) {
        remainingBlocks = 0;
        regs[4] |= event;
    }

    void command(uint16_t value) {
        const unsigned opcode = value & 63;
        const unsigned response = (value >> 8) & 7;
        const unsigned commandType = (value >> 12) & 3;
        regs[0] = value;
        std::fill_n(regs.begin() + 16, 8, 0);
        // INIT asks the controller to transmit idle clocks and completes without a card response.
        if (value & (1u << 7)) {
            regs[4] |= endCommand;
            return;
        }
        if (!present() || !powered || (plainCard && opcode == 5)) {
            regs[4] |= response ? commandTimeout : endCommand;
            return;
        }
        uint8_t reply[17]{};
        const uint32_t arg = regs[1] | (uint32_t(regs[2]) << 16);
        const auto type = vsdCommand(activeCard(), opcode, arg, reply);
        if (response && type == SdReplyNone) {
            regs[4] |= commandTimeout;
            return;
        }
        regs[4] |= endCommand;
        if (type == SdReply136bits) {
            for (unsigned i = 0; i < 8; ++i)
                regs[23 - i] = (reply[1 + 2 * i] << 8) | reply[2 + 2 * i];
        } else if (type != SdReplyNone) {
            regs[23] = (reply[1] << 8) | reply[2];
            regs[22] = (reply[3] << 8) | reply[4];
            if (type == SdReply48bitsAndBusy || (reportsBusy && (value & (1 << 11)))) regs[4] |= endBusy;
            if (response == 3 && (reply[1] & 0x80)) regs[4] |= ocrBusy;
        }
        if (opcode == 0 || opcode == 12) remainingBlocks = 0;
        if (commandType != 3) return;
        if (vsdWriteRejected(opcode, reply)) {
            finish(cardError);
            return;
        }
        blockLength = (regs[9] & 0x7ff) + 1;
        remainingBlocks = (regs[10] & 0x7ff) + 1;
        writing = !(value & (1 << 15));
        cursor = 0;
    }
};

#endif
