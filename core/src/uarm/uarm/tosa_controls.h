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

constexpr KeyId MatrixKey(unsigned sense, unsigned strobe) {
    constexpr uint16_t switches[] = {0xe2, 0xef, 0xef, 0x1ff, 0x2ff, 0x45f, 0xff};
    if (sense >= 7 || strobe >= 11 || !(switches[sense] & (1u << strobe))) return keyInvalid;
    switch (sense * 11 + strobe) {
        case 3 * 11 + 4: return keyIdHard2;
        case 3 * 11 + 5: return keyIdBack;
        case 3 * 11 + 6: return keyIdSelect;
        case 4 * 11 + 4: return keyIdHard1;
        case 4 * 11 + 5: return keyIdHome;
        case 5 * 11 + 4: return keyIdHard3;
        case 5 * 11 + 6: return keyIdUp;
        case 6 * 11 + 4: return keyIdHard4;
        case 6 * 11 + 5: return keyIdLeft;
        case 6 * 11 + 6: return keyIdDown;
        case 6 * 11 + 7: return keyIdRight;
        default: return KeyId(keyIdTosaKeyboard + sense * 11 + strobe);
    }
}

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
