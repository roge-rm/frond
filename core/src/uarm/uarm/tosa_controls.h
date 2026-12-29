#pragma once

#include <cstdint>

#include "keys.h"
#include "pxa_I2C.h"

struct BatteryPower;
struct Tc6393;
struct WM9712L;
class Tc6393Display;

namespace tosa {

constexpr unsigned touchIrq = 32, onKey = 22;
constexpr unsigned wakeKey = 0, cradleSyncKey = 4, recordKey = 3;

bool SetupKeypad(Keypad*);
void Touch(PxaGpio*, WM9712L*, int x, int y);
bool Resume(ArmCpu*, ArmMem*, uint32_t ramBase, uint32_t ramSize);
void BatteryPins(PxaGpio*, const BatteryPower&, bool jacket);
void BatteryAdc(WM9712L*, const BatteryPower&, const Tc6393*, bool jacket);

class Backlight {
   public:
    bool Attach(PxaI2c*, Tc6393Display&);
    void Refresh(const Tc6393*);
    template <typename H> bool State(H& helper) {
        helper.Do8(phase).Do8(command).Do8(brightness);
        return phase <= idle;
    }

   private:
    enum Phase : uint8_t { address, select, level, idle };
    static uint_fast8_t Access(void*, ActionI2C, uint_fast8_t);
    Tc6393Display* display{};
    const Tc6393* tc6393{};
    uint8_t phase{idle}, command{}, brightness{68};
};

}  // namespace tosa
