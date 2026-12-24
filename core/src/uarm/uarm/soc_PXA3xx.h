#ifndef FROND_SOC_PXA3XX_H
#define FROND_SOC_PXA3XX_H

#include "memory_buffer.h"
#include "pxa3xx_DFC.h"
#include "pxa3xx_GCU.h"
#include "pxa3xx_Registers.h"

#include <array>
#include <memory>

class SoC;
class Pxa270Ohci;
struct Pxa270wmmx;
struct PxaAC97;
struct PxaI2c;
struct PxaKpc;
struct PxaLcd;
struct PxaMmc;
struct PxaPwm;
struct PxaRtc;
struct PxaSsp;
struct PxaTimr;
struct PxaUart;

// The board owns CPU, address space, NAND image and scheduler. This object owns the I/O blocks.
class SocPxa3xx {
public:
    SocPxa3xx();
    ~SocPxa3xx();
    SocPxa3xx(const SocPxa3xx&) = delete;
    SocPxa3xx& operator=(const SocPxa3xx&) = delete;

    static ArmCpu* CreateCpu(ArmMem* memory, uint32_t resetPc, PatchDispatch* patch,
                             PacePatch* pace, SystemState* system);
    bool Init(ArmMem* memory, ArmCpu* cpu, SoC* board, Reschedule reschedule,
              uint8_t* rawNand, size_t nandBytes, MemoryBuffer* lcdPalette);
    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);
    bool TickDma();
    void TickNand();
    bool PeripheralStepPending() const;
    // For batches: steps until the NAND, DMA, graphics or SSP work under way next finishes something, 0 with none; and the
    // work of that many steps. DMA channels that got work since the last TickDma take one.
    uint32_t PeripheralStepsToDue() const;
    // Grows with each write to memory by DMA or the graphics controller.
    uint64_t DmaMemoryWrites() const;
    void TickNand(uint32_t steps);
    bool TickDma(uint32_t steps);
    void TickGraphics(uint32_t steps) { gcu->Step(steps); }
    void TickLcd();
    // The clocks to idle, at most cycles. With batched, cycles already ends at PeripheralStepsToDue.
    uint32_t IdleCycles(uint32_t cycles, bool skip, bool batched = false) const;

    Pxa3xxRegisters& Registers() { return *registers; }
    Pxa3xxDfc& FlashController() { return *dfc; }
    PxaIc* Interrupts() const { return ic; }
    PxaI2c* PowerI2c() const { return powerI2c; }
    PxaLcd* Lcd() const { return lcd; }
    PxaPwm* Pwm(unsigned index) const { return pwm[index]; }
    PxaMmc* Mmc(unsigned index) const { return index < mmc.size() ? mmc[index] : nullptr; }
    PxaUart* Uart(unsigned index) const { return index < uart.size() ? uart[index] : nullptr; }
    PxaSsp* Ssp(unsigned index) const { return index < ssp.size() ? ssp[index] : nullptr; }
    PxaRtc* Rtc() const { return rtc; }
    PxaTimr* Timer() const { return timer; }
    PxaKpc* Keypad() const { return kpc; }
    PxaAC97* Audio() const { return ac97; }
    Pxa270Ohci* UsbHost() const { return ohci.get(); }

private:
    ArmMem* memory = nullptr;
    ArmCpu* cpu = nullptr;
    MemoryBuffer* palette = nullptr;
    MemoryBuffer nandPage{};
    MemoryBuffer sram{};
    std::unique_ptr<Pxa3xxRegisters> registers;
    std::unique_ptr<Pxa3xxDfc> dfc;
    std::unique_ptr<Pxa3xxGcu> gcu;
    std::unique_ptr<Pxa270Ohci> ohci;
    PxaIc* ic = nullptr;
    PxaDma* dma = nullptr;
    Pxa270wmmx* wmmx = nullptr;
    PxaI2c* i2c = nullptr;
    PxaI2c* powerI2c = nullptr;
    PxaTimr* timer = nullptr;
    PxaRtc* rtc = nullptr;
    PxaKpc* kpc = nullptr;
    PxaLcd* lcd = nullptr;
    PxaAC97* ac97 = nullptr;
    struct UartDma {
        PxaDma* dma;
        unsigned rx;
    };
    std::array<PxaUart*, 3> uart{};
    std::array<UartDma, 3> uartDma{};
    std::array<PxaMmc*, 3> mmc{};
    std::array<PxaSsp*, 4> ssp{};
    std::array<PxaPwm*, 4> pwm{};
};

#endif
