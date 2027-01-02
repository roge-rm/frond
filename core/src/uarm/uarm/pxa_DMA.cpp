//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#include "pxa_DMA.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

#include "cputil.h"
#include "mem.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"

#define PXA_DMA_BASE 0x40000000UL
#define PXA_DMA_SIZE 0x00002000UL

#define REG_DAR 0  // descriptor
#define REG_SAR 1  // source
#define REG_TAR 2  // dest
#define REG_CR 3   // command
#define REG_CSR 4  // status

#define SAVESTATE_VERSION 1

struct PxaDmaChannel {
    uint32_t DAR;  // descriptor address register
    uint32_t SAR;  // source address register
    uint32_t TAR;  // target address register
    uint32_t CR;   // command register
    uint32_t CSR;  // control and status register

    bool dsAddrWriten;
    bool dtAddrWriten;
    bool dcmdAddrWritten;

    template <typename T>
    void DoSaveLoad(T& chunkHelper) {
        chunkHelper.Do32(DAR).Do32(SAR).Do32(TAR).Do32(CR).Do32(CSR).Do(
            typename T::BoolPack() << dsAddrWriten << dtAddrWriten << dcmdAddrWritten);
    }
};

struct PxaDma {
    struct PxaIc* ic;
    struct ArmMem* mem;
    struct Reschedule reschedule;

    uint32_t dalgn, dpcsr;
    uint32_t DINT;
    struct PxaDmaChannel channels[32];
    uint32_t runningChannels;  // rebuilt from channel status on load
    bool pxa3xx;
    bool waitForRequest;  // the DMA task sleeps while no running channel has work
    void (*beforeWrite)(void* context);  // not saved
    void* beforeWriteContext;
    uint64_t memoryWrites;  // bursts to RAM, not saved
    uint32_t startedChannels;  // got work since pxaDmaPeriodicSteps, not saved
    uint8_t CMR[102];  // channel map registers	[  we store lower 8 bits only :-)  ]
    struct PxaDmaPeripheral peripherals[102];  // wiring by request line, never serialized

    template <typename T>
    void DoSaveLoad(T& chunkHelper, uint32_t version) {
        chunkHelper.Do32(dalgn).Do32(dpcsr).Do32(DINT).DoBuffer(CMR, version >= 1 ? sizeof(CMR) : 75);

        for (size_t i = 0; i < 32; i++) channels[i].DoSaveLoad(chunkHelper);
    }
};

static void pxaDmaPrvChannelIrqRecalc(struct PxaDma* dma, uint_fast8_t channel) {
    dma->DINT &= ~(1 << channel);

    if (dma->channels[channel].CSR & 0x20000000ul) {  // stop irq enabled?

        if (dma->channels[channel].CSR & 0x8) {  // channel in stoped state

            dma->DINT |= 1 << channel;
        }
    }
    if (dma->channels[channel].CSR & 4) {  // endintr requested and on?

        dma->DINT |= 1 << channel;
    }
    if (dma->channels[channel].CSR & 2) {  // startintr requested and on?

        dma->DINT |= 1 << channel;
    }
    if (dma->channels[channel].CSR & 1) {  // busints on?

        dma->DINT |= 1 << channel;
    }
    if ((dma->channels[channel].CSR & 0x10000200ul) == 0x10000200ul) {  // EORINT with EORIRQEN

        dma->DINT |= 1 << channel;
    }

    pxaIcInt(dma->ic, PXA_I_DMA, !!dma->DINT);
}

static bool pxaDmaPrvChannelRunningByCsrVal(uint32_t csr) {
    // previously was !(ch->CSR & 8)

    return (csr & 0x80000008ul) == 0x80000000ul;
}

static bool pxaDmaPrvChannelRunning(struct PxaDma* dma, struct PxaDmaChannel* ch) {
    return pxaDmaPrvChannelRunningByCsrVal(ch->CSR);
}

static bool pxaDmaPrvChannelHasWork(const PxaDmaChannel& ch) {
    return pxaDmaPrvChannelRunningByCsrVal(ch.CSR) &&
           ((ch.CSR & 0x100) || !(ch.CR & 0x30000000u) || !(ch.CR & 0x1fff));
}

static void pxaDmaPrvSetChannelStatus(PxaDma* dma, PxaDmaChannel* ch, uint32_t status) {
    ch->CSR = status;
    const uint32_t bit = uint32_t{1} << (ch - dma->channels);
    if (pxaDmaPrvChannelRunningByCsrVal(status))
        dma->runningChannels |= bit;
    else
        dma->runningChannels &= ~bit;
}

static void pxaDmaPrvChannelStop(struct PxaDma* dma, struct PxaDmaChannel* ch) {
    ch->dsAddrWriten = false;
    ch->dtAddrWriten = false;
    ch->dcmdAddrWritten = false;
    pxaDmaPrvSetChannelStatus(dma, ch, (ch->CSR & ~uint32_t{0x80000000}) | 0x08);
}

static void pxaDmaPrvChannelDescrFetch(
    struct PxaDma* dma,
    struct PxaDmaChannel* ch)  // you must call pxaDmaPrvChannelIrqRecalc() after this func
{
    uint32_t nextD, nextS, nextT, nextC, dar = ch->DAR & ~0x0f;

    if ((ch->DAR & 2) && (ch->CSR & 0x0400))  // branch mode
        dar += 32;

    if (!memAccess<4, false>(dma->mem, dar + 0, &nextD) ||
        !memAccess<4, false>(dma->mem, dar + 4, &nextS) ||
        !memAccess<4, false>(dma->mem, dar + 8, &nextT) ||
        !memAccess<4, false>(dma->mem, dar + 12, &nextC)) {
        // ERROR
        fprintf(stderr, "DMA descriptor fetch error\n");
        ch->CSR |= 1;  // signal bus error, not running

        pxaDmaPrvChannelStop(dma, ch);
    } else {
        ch->DAR = nextD;
        ch->SAR = nextS & ~0x03;
        ch->TAR = nextT & ~0x03;
        ch->CR = nextC;

        if (nextC & 0x00400000ul)  // start irq requested?
            ch->CSR |= 2;
    }

    // fprintf(stderr, "DESCR fetched from 0x%08x: {0x%08x 0x%08x 0x%08x 0x%08x}\n", dar, nextD,
    // nextS, nextT, nextC);
}

// The handshake-capable peripheral mapped to this channel, if it is the only
// request line mapped there. A stale mapping shared with another line is ignored.
static struct PxaDmaPeripheral* pxaDmaPrvPeripheral(struct PxaDma* dma, uint_fast8_t channel) {
    struct PxaDmaPeripheral* found = nullptr;
    for (unsigned i = 0; i < (dma->pxa3xx ? sizeof(dma->CMR) : 75); i++) {
        if (!(dma->CMR[i] & 0x80) || (dma->CMR[i] & 0x1f) != channel) continue;
        if (found || !dma->peripherals[i].validBytes) return nullptr;
        found = &dma->peripherals[i];
    }
    return found;
}

// A receive channel stopping at the end of its chain signals EOC to its peripheral.
static void pxaDmaPrvEndOfChain(struct PxaDma* dma, uint_fast8_t channel) {
    if (!(dma->channels[channel].CR & 0x20000000ul)) return;
    struct PxaDmaPeripheral* peripheral = pxaDmaPrvPeripheral(dma, channel);
    if (peripheral && peripheral->endOfChain) peripheral->endOfChain(peripheral->ctx);
}

static bool pxaDmaPrvChannelCheckForEnd(
    struct PxaDma* dma, uint_fast8_t channel)  // return true if irq need updating after what we did
{
    struct PxaDmaChannel* ch = &dma->channels[channel];
    bool irqUpdate = false;

    if (!pxaDmaPrvChannelRunning(dma, ch))  // stopped? not much to do...
        return false;

    // A descriptor with no data ends as soon as it's fetched, so its end interrupt joins the one before it. WM5's
    // wavedev puts one after each buffer and counts interrupts. The limit is for a ring with no data at all.
    for (unsigned ended = 0; ended < 16 && pxaDmaPrvChannelRunning(dma, ch) && !(ch->CR & 0x1fff); ++ended) {
        // fprintf(stderr, "channel %u ran out of data\n", channel);

        if (ch->CR & 0x00200000ul) {  // end irq requested?

            ch->CSR |= 4;
            irqUpdate = true;
        }

        if (ch->CSR & 0x40000000ul) {  // no descr fetch mode?	same as no descriptors

            // fprintf(stderr, "end cause no descr\n");
            pxaDmaPrvChannelStop(dma, ch);
            pxaDmaPrvEndOfChain(dma, channel);
            irqUpdate = true;
        } else if (ch->DAR & 1) {  // no more descriptors?

            // fprintf(stderr, "end cause DAR\n");
            pxaDmaPrvChannelStop(dma, ch);
            pxaDmaPrvEndOfChain(dma, channel);
            irqUpdate = true;
        } else {  // fetch next descriptor

            // fprintf(stderr, "fetching descriptor\n");
            pxaDmaPrvChannelDescrFetch(dma, ch);
            irqUpdate = true;
        }
    }

    return irqUpdate;
}

static bool pxaDmaPrvBusError(PxaDma* dma, PxaDmaChannel* ch) {
    ch->CSR |= 1;
    pxaDmaPrvChannelStop(dma, ch);
    return true; // caller must recalculate IRQ
}

static bool pxaDmaPrvChannelDoBurst(
    struct PxaDma* dma, uint_fast8_t channel)  // return true if irq need updating after what we did
{
    struct PxaDmaChannel* ch = &dma->channels[channel];
    uint32_t num = 4 << ((ch->CR >> 16) & 3);
    if (num > (ch->CR & 0x1fff)) num = ch->CR & 0x1fff;
    // Flow-controlled FIFO peripherals: reads take only the valid bytes, and a
    // short tail goes to or from the peripheral in byte lanes (PXA27x 5.4.6).
    struct PxaDmaPeripheral* peripheral =
        (ch->CR & 0x30000000u) ? pxaDmaPrvPeripheral(dma, channel) : nullptr;
    const bool fromPeripheral = peripheral && (ch->CR & 0x20000000u);
    const bool toPeripheral = peripheral && !fromPeripheral && (ch->CR & 0x10000000u);
    if (fromPeripheral || (toPeripheral && peripheral->externalBusAddress)) {
        const uint32_t valid = peripheral->validBytes(peripheral->ctx);
        if (num > valid) num = valid;
    }
    const bool memoryMove = !(ch->CR & 0x30000000u) &&
        memIsBufferRange(dma->mem, ch->SAR, num, false) &&
        memIsBufferRange(dma->mem, ch->TAR, num, true);
    const uint32_t width = (ch->CR >> 14) & 3;
    // PXA255 DCMD: WIDTH=00 is required for memory and companion-chip transfers.
    // On-chip peripherals keep their documented nonzero widths.
    // A draining receive FIFO is read with WIDTH=00 (PXA27x 27.4.4, as Linux pxa_camera).
    const bool drainingFifo = fromPeripheral && peripheral->drain;
    const bool externalMemory = peripheral && peripheral->externalBusAddress &&
        ((fromPeripheral && !(ch->CR&0x80000000u) && ch->SAR == peripheral->externalBusAddress &&
          memIsBufferRange(dma->mem,ch->TAR,num,true)) ||
         (toPeripheral && !(ch->CR&0x40000000u) && ch->TAR == peripheral->externalBusAddress &&
          memIsBufferRange(dma->mem,ch->SAR,num,false)));
    if (!width && !memoryMove && !externalMemory && !drainingFifo) return pxaDmaPrvBusError(dma, ch);
    const uint32_t each = width ? 1u << (width - 1) : 4;

    // A short memory-to-memory tail can be split into byte lanes. Never do
    // that to MMIO: each read/write may consume FIFO data or acknowledge status.
    const uint32_t tail = num % each;
    const uint64_t tailSource = uint64_t(ch->SAR) + ((ch->CR & 0x80000000u) ? num - tail : 0);
    const uint64_t tailTarget = uint64_t(ch->TAR) + ((ch->CR & 0x40000000u) ? num - tail : 0);
    if (tail && (fromPeripheral || toPeripheral) &&
        (tailSource > 0xffffffffull || tailTarget > 0xffffffffull ||
         !memIsBufferRange(dma->mem, fromPeripheral ? tailTarget : tailSource, tail, fromPeripheral)))
        return pxaDmaPrvBusError(dma, ch);
    if (tail && !fromPeripheral && !toPeripheral &&
        (tailSource > 0xffffffffull || tailTarget > 0xffffffffull || (ch->CR & 0x30000000u) ||
                 !memIsBufferRange(dma->mem, tailSource, tail, false) ||
                 !memIsBufferRange(dma->mem, tailTarget, tail, true)))
        return pxaDmaPrvBusError(dma, ch);

    if (memRamHost(dma->mem, ch->TAR)) ++dma->memoryWrites;
    while (num) {
        const uint32_t count = num < each ? num : each;
        // The physical memory map cannot represent a wrapping access.
        if (uint64_t(ch->SAR) + count > 0xffffffffull ||
            uint64_t(ch->TAR) + count > 0xffffffffull)
            return pxaDmaPrvBusError(dma, ch);
        uint32_t value = 0;
        bool ok = true;
        if (count == each) {
            ok = memAccess(dma->mem, ch->SAR, each, false, &value);
            if (ok) {
                ok = memAccess(dma->mem, ch->TAR, each, true, &value);
            }
        } else if (fromPeripheral) {
            // A short read takes exactly count bytes from the peripheral FIFO,
            // in halfword and byte reads, then lands in memory byte by byte.
            uint8_t bytes[4]{};
            for (unsigned i = 0; i < count && ok;) {
                const unsigned piece = count - i >= 2 ? 2 : 1;
                uint32_t part = 0;
                ok = memAccess(dma->mem, ch->SAR, piece, false, &part);
                for (unsigned k = 0; k < piece; ++k) bytes[i + k] = part >> (8 * k);
                i += piece;
            }
            for (unsigned i = 0; i < count && ok; ++i)
                ok = memAccess(dma->mem, ch->TAR + i, 1, true, &bytes[i]);
        } else {
            uint8_t bytes[4]{};
            for (unsigned i = 0; i < count && ok; ++i)
                ok = memAccess(dma->mem, ch->SAR + i, 1, false, &bytes[i]);
            for (unsigned i = 0; i < count && ok; ++i)
                ok = memAccess(dma->mem, ch->TAR + (toPeripheral ? 0 : i), 1, true, &bytes[i]);
        }
        if (!ok) return pxaDmaPrvBusError(dma, ch);
        if (ch->CR & 0x80000000u) ch->SAR += count;
        if (ch->CR & 0x40000000u) ch->TAR += count;
        ch->CR -= count;
        num -= count;
    }

    // End of receive (figure 5-9): stop, jump to the next descriptor or keep waiting.
    if (fromPeripheral && peripheral->endOfReceive && peripheral->endOfReceive(peripheral->ctx)) {
        ch->CSR |= 0x200;
        if (ch->CR & 0x1fff) {
            const bool descriptorFetch = !(ch->CSR & 0x40000000ul);
            // PXA3xx completes a no-descriptor peripheral receive on EOR (Vol. I, table 120).
            if (descriptorFetch ? (ch->CSR & 0x04000000ul) != 0 : dma->pxa3xx) {
                pxaDmaPrvChannelStop(dma, ch);
            } else if (descriptorFetch && (ch->CSR & 0x08000000ul)) {
                if (ch->DAR & 1)
                    pxaDmaPrvChannelStop(dma, ch);
                else
                    pxaDmaPrvChannelDescrFetch(dma, ch);
            }
        }
        pxaDmaPrvChannelCheckForEnd(dma, channel);
        return true;
    }

    // check for end
    return pxaDmaPrvChannelCheckForEnd(dma, channel);
}

static void pxaDmaPrvChannelActIfNeeded(struct PxaDma* dma, uint_fast8_t channel) {
    bool irqUpdate = false, doWork = false, justOne = true;
    struct PxaDmaChannel* ch = &dma->channels[channel];

    if (!pxaDmaPrvChannelRunning(dma, ch))  // stopped? not much to do...
        return;

    // check for end
    if (pxaDmaPrvChannelCheckForEnd(dma, channel)) irqUpdate = true;

    // CSR.8 might change from above call, so this cannot be removed despite the earlier check

    if (pxaDmaPrvChannelRunning(dma, ch)) {  // if we are running, get working...

        // check for work
        if (ch->CSR & 0x100)  // request?
            doWork = true;

        if (!(ch->CR & 0x30000000ul)) {  // no flow control?

            doWork = true;
            justOne = false;  // do it all
        }
        // A draining peripheral is read for as long as it holds its request.
        bool drain = false;
        if (doWork && justOne) {
            const struct PxaDmaPeripheral* peripheral = pxaDmaPrvPeripheral(dma, channel);
            drain = peripheral && peripheral->drain && (ch->CR & 0x20000000u);
        }

        if (doWork) {
            // A descriptor chain may be a ring. Yield even for unpaced memory
            // transfers so guest execution, reset and checkpoint requests can
            // run. One maximum-length descriptor still fits in this budget
            // at the smallest burst size; running channels remain scheduled.
            unsigned bursts = 0;
            do {
                if (pxaDmaPrvChannelDoBurst(dma, channel)) irqUpdate = true;

            } while (++bursts < 2048 && pxaDmaPrvChannelRunning(dma, ch) &&
                     (ch->CR & 0x1fff) && (!justOne || (drain && (ch->CSR & 0x100))));
        }
    }

    if (irqUpdate) pxaDmaPrvChannelIrqRecalc(dma, channel);
}

static void pxaDmaPrvChannelMaybeStart(struct PxaDma* dma, struct PxaDmaChannel* ch,
                                       uint32_t prevCsrVal) {
    if (pxaDmaPrvChannelRunning(dma, ch) && !pxaDmaPrvChannelRunningByCsrVal(prevCsrVal)) {
        // fprintf(stderr, "channel %u started\n", (unsigned)(ch - dma->channels));

        dma->startedChannels |= uint32_t{1} << (ch - dma->channels);
        dma->reschedule.rescheduleCb(dma->reschedule.ctx, RESCHEDULE_TASK_DMA);

        // REQPEND reflects the peripheral request level. Starting a channel must not
        // discard a request that was asserted before RUN was set.
        if (!(ch->CSR & 0x40000000ul)) {  // not no-fetch mode

            ch->CR &= ~0x1fff;  // so we fatch descr on first request

            pxaDmaPrvChannelDescrFetch(dma, ch);
        }
    }
}

static bool pxaDmaPrvChannelRegWrite(struct PxaDma* dma, uint_fast8_t channel, uint_fast8_t reg,
                                     uint32_t val) {
    struct PxaDmaChannel* ch = &dma->channels[channel];
    bool checkForStart = false, maybeStart = false;
    uint32_t prevCsr = ch->CSR;
    const bool waiting = dma->waitForRequest && pxaDmaPrvChannelRunningByCsrVal(prevCsr) && !pxaDmaPrvChannelHasWork(*ch);

    if (reg == REG_DAR) {
        // fprintf(stderr, "DAR[%d] set to 0x%08x\n", channel, val);
        ch->DAR = val;

        // only in descr fetch mode
        if (val && !(ch->CSR & 0x40000000ul)) maybeStart = true;
    } else if (reg == REG_SAR) {
        if (ch->CSR & 0x40000000ul) checkForStart = true;
        ch->dsAddrWriten = true;
        ch->SAR = val & ~0x03;
    } else if (reg == REG_TAR) {
        if (ch->CSR & 0x40000000ul) checkForStart = true;
        ch->dtAddrWriten = true;
        ch->TAR = val & ~0x03;
    } else if (reg == REG_CR) {
        if (ch->CSR & 0x40000000ul) checkForStart = true;
        ch->dcmdAddrWritten = true;
        ch->CR = val;
    } else {  // CSR

        uint32_t newVal = ((prevCsr & 0x0000031ful) | (val & 0xfcc00400ul)) & ~(val & 0x00000217ul);

        if (val & 0x02000000ul)
            newVal |= 0x0400;
        else if (val & 0x01000000ul)
            newVal &= ~0x0400;

        if (newVal & 0x00400000ul)  // MaskRun
            newVal = (newVal & ~0x80000000ul) | (prevCsr & 0x80000000ul);

        // fprintf(stderr, "csr %u write 0x%08x->0x%08x (via write of 0x%08x) \n", channel, prevCsr,
        // newVal, val);

        // In descriptor mode a rising RUN fetches DDADR even after the previous chain stopped.
        if ((newVal & 0xc0000000u) == 0x80000000u && !(prevCsr & 0x80000000u))
            newVal &= ~uint32_t{0x08};
        pxaDmaPrvSetChannelStatus(dma, ch, newVal);

        pxaDmaPrvChannelMaybeStart(dma, &dma->channels[channel], prevCsr);

        if (!(newVal & 0x80000000ul) && (prevCsr & 0x80000000ul)) {  // just stopped

            // fprintf(stderr, "channel %u stopped\n", channel);
            pxaDmaPrvChannelStop(dma, ch);
        }

        pxaDmaPrvChannelIrqRecalc(dma, channel);

        // fprintf(stderr, "dma->DINT is now 0x%08x\n", dma->DINT);
    }

    if (checkForStart && ch->dsAddrWriten && ch->dtAddrWriten && ch->dcmdAddrWritten)
        maybeStart = true;

    if (maybeStart) {
        pxaDmaPrvSetChannelStatus(dma, ch, ch->CSR & ~uint32_t{0x08});
        // fprintf(stderr, "maybe start 0x%08x -> 0x%08x\n", prevCsr, ch->CSR);
        pxaDmaPrvChannelMaybeStart(dma, ch, prevCsr);
    }

    if (waiting && pxaDmaPrvChannelHasWork(*ch)) {
        dma->startedChannels |= uint32_t{1} << channel;
        dma->reschedule.rescheduleCb(dma->reschedule.ctx, RESCHEDULE_TASK_DMA);
    }
    return true;
}

static bool pxaDmaPrvChannelRegRead(struct PxaDma* dma, uint_fast8_t channel, uint_fast8_t reg,
                                    uint32_t* retP) {
    switch (reg) {
        case REG_DAR:
            *retP = dma->channels[channel].DAR;
            break;

        case REG_SAR:
            *retP = dma->channels[channel].SAR;
            break;

        case REG_TAR:
            *retP = dma->channels[channel].TAR;
            break;

        case REG_CR:
            *retP = dma->channels[channel].CR;
            break;

        case REG_CSR:
            *retP = dma->channels[channel].CSR;
            break;

        default:
            return false;
    }

    return true;
}

void pxaDmaExternalReq(struct PxaDma* dma, uint_fast8_t chNum, bool requested) {
    if (chNum >= (dma->pxa3xx ? sizeof(dma->CMR) : 75)) return;
    uint32_t cfg = dma->CMR[chNum];

    if (cfg & 0x80) {  // is it mapped to a channel at all?

        uint32_t ch = cfg & 0x1f;

        if (!requested)
            dma->channels[ch].CSR &= ~0x100;
        else if (!(dma->channels[ch].CSR & 0x100)) {  // already pending? do nothing

            dma->channels[ch].CSR |= 0x100;  // req pend
            // The task may be asleep while a channel waits for this request.
            if (dma->waitForRequest && pxaDmaPrvChannelRunning(dma, dma->channels + ch)) {
                dma->startedChannels |= uint32_t{1} << ch;
                dma->reschedule.rescheduleCb(dma->reschedule.ctx, RESCHEDULE_TASK_DMA);
            }
        }
    }
}

void pxaDmaSetPeripheral(struct PxaDma* dma, uint_fast8_t chNum,
                         const struct PxaDmaPeripheral* peripheral) {
    if (chNum >= (dma->pxa3xx ? sizeof(dma->CMR) : 75)) return;
    if (peripheral)
        dma->peripherals[chNum] = *peripheral;
    else
        dma->peripherals[chNum] = PxaDmaPeripheral{};
}

// PXA250 5.1.2.1: internal PREQs are level sensitive. Query-backed lines
// can assert while unmapped; sampling a new mapping must not lose that level.
static void pxaDmaPrvRefreshRequest(PxaDma* dma, unsigned line) {
    const auto& p = dma->peripherals[line];
    if (p.requested) pxaDmaExternalReq(dma, line, p.requested(p.ctx));
}

static void pxaDmaPrvStep(PxaDma* dma, uint32_t channels) {
    uint32_t visited = ~channels;
    // A transfer can write DMA registers. Recheck later channels in order after each transfer.
    while (const uint32_t running = dma->runningChannels & ~visited) {
        const unsigned channel = __builtin_ctz(running);
        visited |= UINT32_MAX >> (31 - channel);
        pxaDmaPrvChannelActIfNeeded(dma, channel);
    }
}

void pxaDmaPeriodic(struct PxaDma* dma) { pxaDmaPrvStep(dma, UINT32_MAX); }

void pxaDmaPeriodicSteps(struct PxaDma* dma, uint32_t steps) {
    const uint32_t started = dma->startedChannels;
    if (!steps && started) pxaDmaPrvStep(dma, started);
    while (steps) {
        pxaDmaPrvStep(dma, --steps ? ~started : UINT32_MAX);
        if (!pxaDmaTaskRequired(dma)) break;
    }
    dma->startedChannels = 0;
}

static bool pxaDmaPrvMemAccessF(void* userData, uint32_t pa, uint_fast8_t size, bool write,
                                void* buf) {
    struct PxaDma* dma = (struct PxaDma*)userData;
    uint_fast8_t reg, set;
    uint32_t val = 0;

    if (size != 4) {
        fprintf(stderr, "%s: Unexpected %s of %u bytes to 0x%08lx\n", __func__,
                write ? "write" : "read", size, (unsigned long)pa);
        return false;
    }

    if (dma->pxa3xx && pa >= PXA_DMA_BASE + 0x1100 && pa <= PXA_DMA_BASE + 0x1194) {
        if (pa & 3) return false;
        const unsigned line = 64 + (pa - PXA_DMA_BASE - 0x1100) / 4;
        if (write) {
            if ((dma->CMR[line] & 0x80) && dma->peripherals[line].requested)
                pxaDmaExternalReq(dma, line, false);
            dma->CMR[line] = *static_cast<uint32_t*>(buf);
            pxaDmaPrvRefreshRequest(dma, line);
        } else {
            *static_cast<uint32_t*>(buf) = dma->CMR[line];
        }
        return true;
    }

    pa = (pa - PXA_DMA_BASE) >> 2;

    if (write) {
        if (dma->beforeWrite) dma->beforeWrite(dma->beforeWriteContext);
        val = *(uint32_t*)buf;

        switch (pa >> 6) {  // weird, but quick way to avoid repeated if-then-elses. this is faster
            case 0:
                if (pa == 0x28) {
                    dma->dalgn = val;
                    break;
                } else if (pa == 0x28) {
                    dma->dpcsr = val;
                    break;
                } else if (pa == 0x3c) {
                    // no part of DINT is writeable but it MUST accept writes
                    break;
                }

                if (pa >= 32) return false;

                reg = REG_CSR;
                set = pa;
                if (!pxaDmaPrvChannelRegWrite(dma, set, reg, val)) return false;
                break;

            case 17:  // DRCMR64-74 at 0x1100: on to CMR[64] after case 1 takes 64 off
                pa -= 1088;
                pa += 128;
                // fallthrough
            case 1:
                pa -= 64;
                if (pa >= 75) return false;
                if (dma->peripherals[pa].requested && (dma->CMR[pa] & 0x80))
                    pxaDmaExternalReq(dma, pa, false);
                dma->CMR[pa] = val;
                pxaDmaPrvRefreshRequest(dma, pa);
                break;

            case 2:
            case 3:
                pa -= 128;
                set = pa >> 2;
                reg = pa & 3;
                if (set >= 32) return false;
                if (!pxaDmaPrvChannelRegWrite(dma, set, reg, val)) return false;
                break;

            default:
                // The rest of the 0x1000 page is reserved and takes writes without a fault;
                // the Zire 72 camera driver writes DRCMR68 there by mistake.
                if ((pa >> 6) >= 16 && (pa >> 6) < 32) break;
                return false;
        }
    } else {
        switch (pa >> 6) {  // weird, but quick way to avoide repeated if-then-elses. this is faster
            case 0:
                if (pa == 0x28) {
                    val = dma->dalgn;
                    break;
                } else if (pa == 0x28) {
                    val = dma->dpcsr;
                    break;
                } else if (pa == 0x3c) {
                    val = dma->DINT;
                    break;
                }

                if (pa >= 32) return false;

                reg = REG_CSR;
                set = pa;
                if (!pxaDmaPrvChannelRegRead(dma, set, reg, &val)) return false;
                break;

            case 17:  // DRCMR64-74 at 0x1100: on to CMR[64] after case 1 takes 64 off
                pa -= 1088;
                pa += 128;
                // fallthrough
            case 1:
                pa -= 64;
                if (pa >= 75) return false;

                val = dma->CMR[pa];
                break;

            case 2:
            case 3:
                pa -= 128;
                set = pa >> 2;
                reg = pa & 3;
                if (set >= 32) return false;
                if (!pxaDmaPrvChannelRegRead(dma, set, reg, &val)) return false;
                break;

            default:
                if ((pa >> 6) >= 16 && (pa >> 6) < 32) break;  // reserved, reads 0
                return false;
        }

        *(uint32_t*)buf = val;
    }

    return true;
}

struct PxaDma* pxaDmaInit(struct ArmMem* physMem, struct Reschedule reschedule, struct PxaIc* ic, bool pxa3xx) {
    struct PxaDma* dma = (struct PxaDma*)malloc(sizeof(*dma));
    uint_fast8_t i;

    if (!dma) ERR("cannot alloc DMA");

    memset(dma, 0, sizeof(*dma));
    dma->ic = ic;
    dma->pxa3xx = dma->waitForRequest = pxa3xx;
    dma->reschedule = reschedule;
    dma->mem = physMem;

    for (i = 0; i < 32; i++) dma->channels[i].CSR = 8;  // stopped or uninitialized

    if (!memRegionAdd(physMem, PXA_DMA_BASE, PXA_DMA_SIZE, pxaDmaPrvMemAccessF, dma))
        ERR("cannot add DMA to MEM\n");

    return dma;
}

void pxaDmaSetWaitForRequest(struct PxaDma* dma) { dma->waitForRequest = true; }

void pxaDmaSetBeforeWrite(struct PxaDma* dma, void (*beforeWrite)(void* context), void* context) {
    dma->beforeWrite = beforeWrite;
    dma->beforeWriteContext = context;
}

bool pxaDmaTaskRequired(struct PxaDma* dma) {
    if (!dma->waitForRequest) return dma->runningChannels != 0;
    for (uint32_t running = dma->runningChannels; running; running &= running - 1)
        if (pxaDmaPrvChannelHasWork(dma->channels[__builtin_ctz(running)])) return true;
    return false;
}

uint64_t pxaDmaMemoryWrites(const struct PxaDma* dma) { return dma->memoryWrites; }

uint32_t pxaDmaStepsToEnd(const struct PxaDma* dma) {
    uint32_t steps = 0;
    for (uint32_t running = dma->runningChannels; running; running &= running - 1) {
        const PxaDmaChannel& ch = dma->channels[__builtin_ctz(running)];
        if (!pxaDmaPrvChannelHasWork(ch)) continue;
        // A memory move takes its whole descriptor in one step, a paced channel one burst.
        const uint32_t burst = 4 << ((ch.CR >> 16) & 3);
        const uint32_t left = (ch.CR & 0x30000000u) ? std::max(1u, ((ch.CR & 0x1fff) + burst - 1) / burst) : 1;
        if (!steps || left < steps) steps = left;
    }
    return steps;
}

template <typename T>
void pxaDmaSave(PxaDma* dma, T& savestate) {
    const uint32_t version = dma->pxa3xx ? SAVESTATE_VERSION : 0;
    auto chunk = savestate.GetChunk(ChunkType::pxaDma, version);
    if (!chunk) ERR("unable to allocate chunk");

    SaveChunkHelper helper(*chunk);
    dma->DoSaveLoad(helper, version);
}

template <typename T>
void pxaDmaLoad(PxaDma* dma, T& loader) {
    uint32_t version;
    auto chunk = loader.GetChunkOrFail(ChunkType::pxaDma, dma->pxa3xx ? SAVESTATE_VERSION : 0, "pxaDma", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    dma->DoSaveLoad(helper, version);
    for (auto& channel : dma->channels) pxaDmaPrvSetChannelStatus(dma, &channel, channel.CSR);
}

template void pxaDmaSave<Savestate<ChunkType>>(PxaDma* dma, Savestate<ChunkType>& savestate);
template void pxaDmaSave<SavestateProbe<ChunkType>>(PxaDma* dma,
                                                    SavestateProbe<ChunkType>& savestate);
template void pxaDmaLoad<SavestateLoader<ChunkType>>(PxaDma* dma,
                                                     SavestateLoader<ChunkType>& loader);
