#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "BatteryPower.h"
#include "get_emu_time.h"
#include "reschedule.h"
#include "savestate/ChunkTypeUarm.h"
#include "tc6393_display.h"
#include "tc6393_usb.h"
#include "tosa_controls.h"
#include "tosa_slots.h"

template <typename T> class SavestateLoader;

struct ArmCpu;
struct ArmMem;
struct MemoryBuffer;
struct NAND;
struct PxaGpio;
struct PxaPwrClk;
struct Tc6393;

class TosaBoard {
   public:
    TosaBoard();
    ~TosaBoard();
    bool Attach(ArmMem*, PxaGpio*, Reschedule, GetEmuTime, uint8_t* raw, size_t,
                const MemoryBuffer* pageBuffer);
    NAND* GetNand() const;
    bool AttachControls(PxaI2c*, WM9712L*, const BatteryPower&);
    void SetBattery(const BatteryPower&);
    void SetJacketAttached(bool attached);
    bool JacketAttached() const { return jacketAttached; }
    bool Boot(ArmCpu*, ArmMem*, PxaPwrClk*, MemoryBuffer& ram, uint32_t ramBase,
              bool rtcReset, bool factoryReset);
    TosaSlots& Slots() { return slots; }
    const TosaSlots& Slots() const { return slots; }
    SdCardStore& JacketStorage() { return sdCardStore(2); }
    Tc6393Display& Display() { return display; }
    Tc6393Usb& Usb() { return *usb; }
    const Tc6393Usb& Usb() const { return *usb; }
    void SetUsbSuspended(bool suspended);
    template <typename T> void Save(T&);
    void Load(SavestateLoader<ChunkType>&, bool resetting);

   private:
    void RefreshUsbClock();
    static void NandReschedule(void*, uint32_t);
    static void CompanionWrite(void*, unsigned offset, unsigned size);
    static bool AccessDisplay(void*, uint32_t, uint_fast8_t, bool, void*);
    template <typename T> void State(T&, bool loading = false);

    PxaGpio* gpio{};
    Tc6393* tc6393{};
    Tc6393Display display;
    std::unique_ptr<Tc6393Usb> usb;
    bool usbSuspended{};
    tosa::Backlight backlight;
    WM9712L* codec{};
    BatteryPower battery;
    bool jacketAttached{};
    GetEmuTime clock{};
    Reschedule reschedule{};
    TosaSlots slots;
};
