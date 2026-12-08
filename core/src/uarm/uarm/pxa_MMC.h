//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _PXA_MMC_H_
#define _PXA_MMC_H_

#include "CPU.h"
#include "mem.h"
#include "pxa_DMA.h"
#include "pxa_IC.h"
#include "vSD.h"

struct PxaMmc;
class SdioCard;

struct PxaMmc* pxaMmcInit(struct ArmMem* physMem, struct PxaIc* ic, struct PxaDma* dma, bool wordFifo = false,
                          uint32_t base = 0x41100000, uint_fast8_t irq = PXA_I_MMC,
                          uint_fast8_t dmaReceive = DMA_CMR_MMC_RX, uint_fast8_t dmaTransmit = DMA_CMR_MMC_TX,
                          bool pxa3xx = false);

void pxaMmcInsert(struct PxaMmc* mmc, struct VSD* vsd);  // NULL also acceptable
// Reconnect a memory card from board state without changing the restored FIFO or IRQs.
void pxaMmcRestoreMemoryCard(struct PxaMmc* mmc, struct VSD* vsd);
// Replaces the slot contents. The caller owns the card and must detach it before destroying it.
// The board drives card detect and any external SDIO interrupt routing.
// The card owner must save and restore its state before using this in a machine session.
void pxaMmcInsertSdio(PxaMmc* mmc, SdioCard* card);
// Call on the emulation thread after changing a card IRQ source.
// Wire a restored SDIO card to restored controller state without powering it on.
void pxaMmcRestoreSdio(struct PxaMmc *mmc, SdioCard *card);
void pxaMmcSdioIrqChanged(PxaMmc* mmc);
using PxaMmcSdioIrq = void (*)(void* context, bool asserted);
void pxaMmcSetSdioIrq(PxaMmc* mmc, PxaMmcSdioIrq irq, void* context);
// With no card in: the guest has stopped the MMC clock since the card went (its driver handling the
// removal). Host only, false again after a session load.
bool pxaMmcClockStoppedSinceRemoval(struct PxaMmc* mmc);

template <typename T>
void pxaMmcSave(struct PxaMmc* mmc, T& savestate, uint32_t index = 0);

template <typename T>
void pxaMmcLoad(struct PxaMmc* mmc, T& loader, uint32_t index = 0);

#endif
