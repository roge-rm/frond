#ifndef FROND_HELEN_MMC_H
#define FROND_HELEN_MMC_H

#include <algorithm>
#include <cstdint>

#include "omap1710_mmc.h"

// The OMAP1510's MMC controller, the same block as the OMAP1710's, with the slot of Nokia's Series 80
// phones. Commands and the words DMA moves take their time on the wire.
struct HelenMmc {
    static constexpr unsigned dmaTx = 21, dmaRx = 22;

    Omap1710Mmc slot{true};
    // Clocks when the command under way ends and when DMA takes its next words.
    uint64_t finish = UINT64_MAX, nextWords = UINT64_MAX;

    bool irq() const { return slot.irqPending(); }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value, uint64_t now, uint32_t cpuHz) {
        // Commands need the block's power bit.
        if (offset || !write) return slot.access(offset, size, write, value);
        if (size != 2) return false;
        slot.regs[0] = value;
        if (slot.regs[3] & 0x800) {
            const unsigned divider = std::max(slot.regs[3] & 0xff, 1);
            unsigned clocks = 48;
            if (value & 0x80) clocks += 80;  // The start-up clocks.
            if (value & 0x700) clocks += slot.present() && slot.powered ? 48 : slot.regs[6] & 0xff;  // The reply or its time-out.
            finish = now + uint64_t(clocks) * divider * cpuHz / 48000000;
        }
        return true;
    }

    void tick() {
        finish = UINT64_MAX;
        // The start-up clocks go out before the command.
        const uint16_t sent = slot.regs[0];
        slot.command(sent & ~0x80);
        slot.regs[0] = sent;
        // The card is busy for no time after a command that asks to wait for it.
        if ((sent & 0x800) && !(slot.regs[4] & Omap1710Mmc::commandTimeout)) slot.regs[4] |= Omap1710Mmc::endBusy;
    }

    // Words the FIFO takes or gives for each request.
    unsigned words() const { return ((slot.regs[11] >> (slot.writing ? 0 : 8)) & 31) + 1; }

    void schedule(uint64_t now, uint32_t cpuHz, bool channel) {
        if (!channel || !slot.dmaReady(slot.writing)) nextWords = UINT64_MAX;
        else if (nextWords == UINT64_MAX) nextWords = now + slot.transferClocks(words(), cpuHz, 48000000);
    }

    // The part a save had before cards worked. The rest is in archive().
    template <typename Helper> void state(Helper& h) {
        for (unsigned i = 0; i < 24; ++i) h.Do16(slot.regs[i]);
        h.Do64(finish);
    }
    template <class A> void archive(A& a) {
        slot.archive(a);
        a.Do64(nextWords);
    }
};

#endif
