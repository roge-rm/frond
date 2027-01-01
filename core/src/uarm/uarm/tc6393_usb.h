#ifndef FROND_TC6393_USB_H
#define FROND_TC6393_USB_H

#include <array>
#include <cstdint>
#include <functional>

#include "get_emu_time.h"
#include "pxa270_OHCI.h"

class Tc6393Usb {
   public:
    Tc6393Usb(GetEmuTime time, std::function<void(bool)> irq,
              std::function<void()> reschedule);
    ~Tc6393Usb();

    bool Attach(ArmMem* memory);
    void Reset();
    void SetClock(bool enabled);
    void Tick(uint64_t now) { host.Tick(now); }
    uint64_t Wake() const { return host.Wake(); }
    Pxa270Ohci& Host() { return host; }
    const Pxa270Ohci& Host() const { return host; }

    template <typename T>
    bool State(T& helper, bool loading) {
        auto state = host.CaptureControllerState();
        helper.DoBuffer(config.data(), config.size())
            .DoBuffer(sram.data(), sram.size())
            .DoBuffer32(state.registers.data(), state.registers.size())
            .Do64(state.nextFrame)
            .Do64(state.portResetAt)
            .Do64(state.doneAt)
            .Do64(state.internalResetAt)
            .DoBool(state.defaultInternal)
            .DoBool(clocked);
        if (!loading) return true;

        UpdateBus();
        return host.RestoreControllerState(state);
    }

   private:
    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write,
                       void* data);
    bool TransferSram(uint32_t offset, void* data, unsigned size, bool write);
    void UpdateBus();
    void UpdateIrq();

    ArmMem* memory = nullptr;
    GetEmuTime time;
    std::function<void(bool)> irq;
    std::array<uint8_t, 0x100> config{};
    std::array<uint8_t, 0x8000> sram{};
    bool clocked = false, irqLevel = false;
    Pxa270Ohci host;
};

#endif
