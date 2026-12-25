#include "soc_PXA3xx.h"

#ifdef FROND_DYNARMIC
#include "jit_dynarmic.h"
#endif

#include "mem.h"
#include "savestate/savestateAll.h"
#include "patch_dispatch.h"
#include "pxa270_KPC.h"
#include "pxa270_WMMX.h"
#include "pxa270_OHCI.h"
#include "pxa3xx_WMMX.h"
#include "pxa_AC97.h"
#include "pxa_DMA.h"
#include "pxa_I2C.h"
#include "pxa_IC.h"
#include "pxa_LCD.h"
#include "pxa_MMC.h"
#include "pxa_PWM.h"
#include "pxa_RTC.h"
#include "pxa_SSP.h"
#include "pxa_TIMR.h"
#include "pxa_UART.h"
#include "xscale_cost.h"

#include <cstdlib>
#include <cstring>

namespace {
constexpr uint32_t sramBase = 0x5c000000;
constexpr uint32_t sramSize = 256 * 1024;
constexpr uint32_t uartBase[] = {PXA_FFUART_BASE, PXA_BTUART_BASE, PXA_STUART_BASE};
constexpr uint8_t uartIrq[] = {PXA_I_FFUART, PXA_I_BTUART, PXA_I_STUART};
constexpr uint8_t uartDmaRx[] = {DMA_CMR_FFUART_RX, DMA_CMR_BTUART_RX, DMA_CMR_STUART_RX};
constexpr uint32_t pwmBase[] = {PXA_PWM0_BASE, PXA_PWM1_BASE, PXA_PWM2_BASE, PXA_PWM3_BASE};
constexpr uint32_t sspBase[] = {PXA_SSP1_BASE, PXA_SSP2_BASE, PXA_SSP3_BASE, 0x41a00000};
constexpr uint8_t sspIrq[] = {PXA_I_SSP, PXA_I_SSP2, PXA_I_SSP3, 13};
constexpr uint8_t sspDma[] = {DMA_CMR_SSP_RX, DMA_CMR_SSP2_RX, DMA_CMR_SSP3_RX, 2};
constexpr uint32_t mmcBase[] = {0x41100000, 0x42000000, 0x42500000};
constexpr uint8_t mmcIrq[] = {PXA_I_MMC, 41, 55};
constexpr uint8_t mmcRx[] = {DMA_CMR_MMC_RX, 93, 100};
constexpr uint8_t mmcTx[] = {DMA_CMR_MMC_TX, 94, 101};
constexpr uint32_t i2cBase = 0x40301680;
constexpr uint32_t powerI2cBase = 0x40f500c0;

bool accessSram(void* context, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& ram = *static_cast<MemoryBuffer*>(context);
    const uint32_t offset = address - sramBase;
    if (write) {
        std::memcpy(ram.buffer + offset, buffer, size);
        memoryBufferMarkRangeDirty(&ram, offset, size);
    } else {
        std::memcpy(buffer, ram.buffer + offset, size);
    }
    return true;
}

void releaseBlock(ArmMem* memory, uint32_t base, uint32_t size, void* block) {
    if (!block) return;
    memRegionRemove(memory, base, size, block);
    std::free(block);
}
}

SocPxa3xx::SocPxa3xx() = default;

ArmCpu* SocPxa3xx::CreateCpu(ArmMem* memory, uint32_t resetPc, PatchDispatch* patch,
                             PacePatch* pace, SystemState* system) {
    auto* cpu = cpuInit(resetPc, memory, ARM_MEMORY_SYSTEM_MMU, true, false, -1, pxa310CpuId,
                        0x0b1aa1aa, patch, pace, system, ArmCpuModel::pxa310);
    patchDispatchSetCpu(patch, cpu);
    // The XScale's cycle costs with the PXA310's memory. Pxa3xxRegisters sets the clocks.
    cpuSetCostModel(cpu, true, uint8_t(cost::Core::pxa310), true);
    cpuSetJitMemoryCost(cpu, true);
    // The iPAQ 210's WinCE runs its processes under FCSE PIDs.
    cpuArm920SetJitFcseMva(cpu, true);
    cpuSetJitWordHide(cpu, true);
    cpuSetJitXscaleKernelOps(cpu, true);
#ifdef FROND_DYNARMIC
    // Boot SRAM is a device mapping and cannot invalidate generated code on writes.
    cpuJitMemoryOnly(cpu, true);
#endif
    return cpu;
}

bool SocPxa3xx::Init(ArmMem* mem, ArmCpu* processor, SoC* board, Reschedule reschedule,
                     uint8_t* rawNand, size_t nandBytes, MemoryBuffer* lcdPalette) {
    if (memory || !mem || !processor || !reschedule.rescheduleCb ||
        nandBytes != ipaq210Nand::flashBytes || (board && !lcdPalette)) return false;
    if (!memoryBufferAllocate(&nandPage, MEMORY_BUFFER_GRANULARITY) ||
        !memoryBufferAllocate(&sram, sramSize) ||
        !memRegionAdd(mem, sramBase, sramSize, accessSram, &sram)) {
        memoryBufferRelease(&sram);
        memoryBufferRelease(&nandPage);
        return false;
    }
    memory = mem;
    cpu = processor;
    palette = lcdPalette;
    ic = pxaIcInit(cpu, memory, board, 3);
    dma = pxaDmaInit(memory, reschedule, ic, true);
    dfc = std::make_unique<Pxa3xxDfc>();
    if (!dfc->Init(memory, ic, dma, reschedule, rawNand, nandBytes, &nandPage)) return false;
    registers = std::make_unique<Pxa3xxRegisters>(memory, cpu, ic);
    gcu = std::make_unique<Pxa3xxGcu>(memory, ic, reschedule, *registers);
    registers->AttachPowerChange([](void* context) { static_cast<Pxa3xxGcu*>(context)->PowerChanged(); }, gcu.get());
    wmmx = pxa3xxWmmxInit(cpu);
    timer = pxaTimrInit(memory, ic);
    rtc = pxaRtcInit(memory, ic);
    pxaRtcEnableCalendar(rtc);
    kpc = pxaKpcInit(memory, ic);
    ac97 = pxaAC97Init(memory, ic, dma);
    i2c = pxaI2cInit(memory, ic, dma, i2cBase, PXA_I_I2C);
    powerI2c = pxaI2cInit(memory, ic, dma, powerI2cBase, PXA_I_PWR_I2C, true);

    for (unsigned i = 0; i < uart.size(); ++i) {
        uart[i] = pxaUartInit(memory, reschedule, ic, uartBase[i], uartIrq[i], true);
        uartDma[i] = {dma, uartDmaRx[i]};
        pxaUartSetDma(uart[i], [](void* context, bool receive, bool requested) {
            const auto& line = *static_cast<UartDma*>(context);
            pxaDmaExternalReq(line.dma, line.rx + (receive ? 0 : 1), requested);
        }, &uartDma[i]);
        const PxaDmaPeripheral handshake{
            [](void* context) { return pxaUartDmaValidBytes(static_cast<PxaUart*>(context)); },
            [](void* context) { return pxaUartDmaEndOfReceive(static_cast<PxaUart*>(context)); },
            [](void* context) { pxaUartDmaEndOfChain(static_cast<PxaUart*>(context)); }, uart[i],
        };
        pxaDmaSetPeripheral(dma, uartDmaRx[i], &handshake);
        pxaDmaSetPeripheral(dma, uartDmaRx[i] + 1, &handshake);
    }
    for (unsigned i = 0; i < ssp.size(); ++i)
        ssp[i] = pxaSspInit(memory, reschedule, ic, dma, sspBase[i], sspIrq[i], sspDma[i]);
    for (unsigned i = 0; i < pwm.size(); ++i)
        pwm[i] = pxaPwmInit(memory, pwmBase[i]);
    for (unsigned i = 0; i < mmc.size(); ++i)
        mmc[i] = pxaMmcInit(memory, ic, dma, true, mmcBase[i], mmcIrq[i], mmcRx[i], mmcTx[i], true);
    if (lcdPalette) lcd = pxaLcdInit(memory, board, ic, lcdPalette, 480, 640, true, false);
    ohci = std::make_unique<Pxa270Ohci>(memory, [this](bool level) { pxaIcInt(ic, PXA_I_USBH1, level); },
        [reschedule] { reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_DEVICE_TIER0); });
    return true;
}

SocPxa3xx::~SocPxa3xx() {
    if (cpu) cpuDropJit(cpu);
    if (ohci) memRegionRemove(memory, 0x4c000000, 28 * sizeof(uint32_t), ohci.get());
    ohci.reset();
    dfc.reset();
    gcu.reset();
    registers.reset();
    if (memory) {
        // The board quiesces the CPU and all peripheral callbacks before destroying its SoC.
        ArmCoprocessor unbound{};
        for (unsigned slot : {0, 1, 6}) cpuCoprocessorRegister(cpu, slot, &unbound);
        for (unsigned i = 0; i < uart.size(); ++i) releaseBlock(memory, uartBase[i], 0x10000, uart[i]);
        for (unsigned i = 0; i < ssp.size(); ++i) releaseBlock(memory, sspBase[i], 0x10000, ssp[i]);
        for (unsigned i = 0; i < pwm.size(); ++i) releaseBlock(memory, pwmBase[i], 0x10, pwm[i]);
        for (unsigned i = 0; i < mmc.size(); ++i) releaseBlock(memory, mmcBase[i], 0x1000, mmc[i]);
        if (lcd) pxaLcdDestroy(memory, lcd);
        releaseBlock(memory, i2cBase, 0x24, i2c);
        releaseBlock(memory, powerI2cBase, 0x14, powerI2c);
        releaseBlock(memory, 0x40a00000, 0x10000, timer);
        releaseBlock(memory, 0x40900000, 0x1000, rtc);
        releaseBlock(memory, 0x41500000, 0x4c, kpc);
        releaseBlock(memory, 0x40500000, 0x10000, ac97);
        releaseBlock(memory, 0x40000000, 0x2000, dma);
        releaseBlock(memory, 0x40d00000, 0x10000, ic);
        memRegionRemove(memory, sramBase, sramSize, &sram);
        cpuSetWmmx(cpu, nullptr);
        std::free(wmmx);
    }
    memoryBufferRelease(&sram);
    memoryBufferRelease(&nandPage);
}

bool SocPxa3xx::TickDma() {
    pxaDmaPeriodic(dma);
    return pxaDmaTaskRequired(dma);
}

bool SocPxa3xx::PeripheralStepPending() const {
    if (nandTaskRequired(dfc->Flash()) || pxaDmaTaskRequired(dma) || gcu->StepsToDue()) return true;
    for (auto* port : ssp)
        if (pxaSspTaskRequired(port)) return true;
    return false;
}

uint64_t SocPxa3xx::DmaMemoryWrites() const { return pxaDmaMemoryWrites(dma) + gcu->MemoryWrites(); }

void SocPxa3xx::TickLcd() {
    const uint32_t frames = pxaLcdFrames(lcd);
    pxaLcdTick(lcd);
    if (pxaLcdFrames(lcd) != frames) gcu->LcdFrame();
}

uint32_t SocPxa3xx::PeripheralStepsToDue() const {
    for (auto* port : ssp)
        if (pxaSspTaskRequired(port)) return 1;
    uint32_t next = 0;
    for (const uint32_t steps : {nandStepsToReady(dfc->Flash()), pxaDmaStepsToEnd(dma), gcu->StepsToDue()})
        if (steps && (!next || steps < next)) next = steps;
    return next;
}

void SocPxa3xx::TickNand(uint32_t steps) {
    while (steps-- && nandTaskRequired(dfc->Flash())) nandPeriodic(dfc->Flash());
}

bool SocPxa3xx::TickDma(uint32_t steps) {
    pxaDmaPeriodicSteps(dma, steps);
    return pxaDmaTaskRequired(dma);
}

uint32_t SocPxa3xx::IdleCycles(uint32_t cycles, bool skip, bool batched) const {
    // Keep the existing step path if the guest relies on an unsupported wake source.
    if (!registers->CoreIdle() || pxaTimrTicksToNextInterrupt(timer) == UINT32_MAX) return 0;
    return skip && (batched || !PeripheralStepPending()) ? cycles : 1;
}

void SocPxa3xx::TickNand() {
    nandPeriodic(dfc->Flash());
}

template <typename T>
void SocPxa3xx::Save(T& state) {
    auto* chunk = state.GetChunk(ChunkType::pxa3xxMemory, 1);
    chunk->PutBuffer(sram.buffer, sram.size);
    chunk->PutBuffer(nandPage.buffer, nandPage.size);
    if (palette) chunk->PutBuffer(palette->buffer, palette->size);
    registers->Save(state);
    dfc->Save(state);
    gcu->Save(state);
    nandSave(dfc->Flash(), state);
    pxaDmaSave(dma, state);
    pxaI2cSave(i2c, state, 0);
    pxaI2cSave(powerI2c, state, 1);
    pxaTimrSave(timer, state);
    pxaRtcSave(rtc, state);
    pxaKpcSave(kpc, state);
    pxaAC97Save(ac97, state);
    pxaLcdSave(lcd, state, true);
    pxa270wmmxSave(wmmx, state);
    ohci->Save(state);
    for (unsigned i = 0; i < uart.size(); ++i) pxaUartSave(uart[i], state, i);
    for (unsigned i = 0; i < ssp.size(); ++i) pxaSspSave(ssp[i], state, i);
    for (unsigned i = 0; i < pwm.size(); ++i) pxaPwmSave(pwm[i], state, i);
    for (unsigned i = 0; i < mmc.size(); ++i) pxaMmcSave(mmc[i], state, i);
    pxaIcSave(ic, state);
}

template void SocPxa3xx::Save(Savestate<ChunkType>&);
template void SocPxa3xx::Save(SavestateProbe<ChunkType>&);

void SocPxa3xx::Load(SavestateLoader<ChunkType>& loader) {
    auto* chunk = loader.GetChunkOrFail(ChunkType::pxa3xxMemory, 1, "PXA310 internal memory");
    if (!chunk) return;
    chunk->GetBuffer(sram.buffer, sram.size);
    chunk->GetBuffer(nandPage.buffer, nandPage.size);
    if (palette) chunk->GetBuffer(palette->buffer, palette->size);
    registers->Load(loader);
    dfc->Load(loader);
    gcu->Load(loader);
    nandLoad(dfc->Flash(), loader);
    pxaDmaLoad(dma, loader);
    pxaI2cLoad(i2c, loader, 0);
    pxaI2cLoad(powerI2c, loader, 1);
    pxaTimrLoad(timer, loader);
    pxaRtcLoad(rtc, loader);
    pxaKpcLoad(kpc, loader);
    pxaAC97Load(ac97, loader);
    pxaLcdLoad(lcd, loader);
    pxa270wmmxLoad(wmmx, loader);
    if (!loader.HasChunk(ChunkType::spitzOhci)) loader.NotifyError();
    else ohci->Load(loader);
    for (unsigned i = 0; i < uart.size(); ++i) pxaUartLoad(uart[i], loader, i);
    for (unsigned i = 0; i < ssp.size(); ++i) pxaSspLoad(ssp[i], loader, i);
    for (unsigned i = 0; i < pwm.size(); ++i) pxaPwmLoad(pwm[i], loader, i);
    for (unsigned i = 0; i < mmc.size(); ++i) pxaMmcLoad(mmc[i], loader, i);
    pxaIcLoad(ic, loader);
}
