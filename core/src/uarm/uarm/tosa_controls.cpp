#include "tosa_controls.h"

#include <algorithm>

#include "BatteryPower.h"
#include "ac97dev_WM9712L.h"
#include "tc6393.h"
#include "tc6393_display.h"

namespace tosa {
namespace {
constexpr unsigned acIn = 2, jacketDetect = 7, batteryLocked = 38;
constexpr unsigned batteryFull = 14, jacketFull = 12, batteryLow = 17, jacketLow = 84;
constexpr unsigned backlightEnable = 3, mainVoltage = 9, jacketVoltage = 10;
constexpr unsigned backupVoltage = 11, mainTemperature = 15, jacketTemperature = 14;
}

bool SetupKeypad(Keypad* keypad) {
    for (unsigned strobe = 0; strobe < 11; ++strobe)
        if (!keypadDefineRow(keypad, strobe, 58 + strobe)) return false;
    for (unsigned sense = 0; sense < 7; ++sense)
        if (!keypadDefineCol(keypad, sense, 69 + sense)) return false;
    for (unsigned strobe = 0; strobe < 11; ++strobe)
        for (unsigned sense = 0; sense < 7; ++sense) {
            const auto key = MatrixKey(sense, strobe);
            if (key != keyInvalid && !keypadAddMatrixKey(keypad, key, strobe, sense)) return false;
        }
    return keypadAddGpioKey(keypad, keyIdPower, onKey, false) &&
           keypadAddGpioKey(keypad, keyIdPower, wakeKey, false) &&
           keypadAddGpioKey(keypad, keyIdVoice, recordKey, false) &&
           keypadAddGpioKey(keypad, keyIdHotSync, cradleSyncKey, false);
}

void Touch(PxaGpio* gpio, WM9712L* codec, int x, int y) {
    const bool pressed = x >= 0 && y >= 0;
    // Invert the stock TRIsoft 1.12 E calibration for the 480x640 panel.
    const int rawX = pressed ? (32985244 - std::min(x, 479) * 65536 + 4202) / 8404 : -1;
    const int rawY = pressed ? (44168125 - std::min(y, 639) * 65536 + 5607) / 11215 : -1;
    wm9712LsetPen(codec, rawX, rawY, 150);
    pxaGpioSetState(gpio, touchIrq, pressed);
}

bool Resume(ArmCpu* cpu, ArmMem* memory, uint32_t ramBase, uint32_t ramSize) {
    uint32_t address = 0;
    if (!memAccess(memory, 0x40f00008, sizeof(address), false, &address) ||
        (address & 3) || address < ramBase || address - ramBase >= ramSize)
        return false;

    // The Sharp boot loader releases the sleep holds before running the Linux resume stub in SDRAM.
    uint32_t holds = 0x30;
    if (!memAccess(memory, 0x40f00004, sizeof(holds), true, &holds)) return false;
    cpuSetReg(cpu, 15, address);
    return true;
}

void BatteryPins(PxaGpio* gpio, const BatteryPower& power, bool jacket) {
    pxaGpioSetState(gpio, acIn, !power.ExternalPower());
    pxaGpioSetState(gpio, jacketDetect, !jacket);
    pxaGpioSetState(gpio, batteryLocked, true);
    pxaGpioSetState(gpio, batteryFull, power.ExternalPower() && power.Percent() == 100);
    pxaGpioSetState(gpio, jacketFull, jacket && power.ExternalPower() && power.Percent() == 100);
    pxaGpioSetState(gpio, batteryLow, power.Percent() > 5);
    pxaGpioSetState(gpio, jacketLow, !jacket || power.Percent() > 5);
}

void BatteryAdc(WM9712L* codec, const BatteryPower& power, const Tc6393* chip, bool jacket) {
    // Main and jacket voltage share AUX3 through the TC6393 GPIO mux.
    const bool batterySelected = tc6393GpioOutput(chip, mainVoltage) ||
                                 (jacket && tc6393GpioOutput(chip, jacketVoltage));
    const unsigned percent = power.Percent();
    const uint16_t count = 1551 + (233 * percent + 50) / 100;
    wm9712LsetAuxCount(codec, WM9712LauxPinBmon, batterySelected ? count : 0);
    const bool thermistor = tc6393GpioOutput(chip, mainTemperature) ||
                            (jacket && tc6393GpioOutput(chip, jacketTemperature));
    wm9712LsetAuxCount(codec, WM9712LauxPinAux2, thermistor ? 1000 : 0);
    // The 3 V backup cell uses a separate 1266-count-per-volt divider.
    wm9712LsetAuxCount(codec, WM9712LauxPinAux4, tc6393GpioOutput(chip, backupVoltage) ? 3798 : 0);
}

bool Backlight::Attach(PxaI2c* i2c, Tc6393Display& panel) {
    display = &panel;
    return pxaI2cDeviceAdd(i2c, Access, this);
}

void Backlight::Refresh(const Tc6393* companion) {
    tc6393 = companion;
    display->SetBacklight(tc6393GpioOutput(tc6393, backlightEnable) ? brightness : 0);
}

uint_fast8_t Backlight::Access(void* context, ActionI2C action, uint_fast8_t byte) {
    auto& dac = *static_cast<Backlight*>(context);
    switch (action) {
        case i2cStart:
        case i2cRestart: dac.phase = address; return 0;
        case i2cStop: dac.phase = idle; return 0;
        case i2cRx: return 0;
        case i2cTx: break;
    }
    switch (dac.phase) {
        case address:
            dac.phase = byte == 0x9c ? select : idle;
            return dac.phase == select;
        case select:
            dac.command = byte;
            dac.phase = level;
            return 1;
        case level:
            if (dac.command == 1) {
                dac.brightness = byte;
                if (dac.tc6393) dac.Refresh(dac.tc6393);
            }
            dac.phase = idle;
            return 1;
        default: return 0;
    }
}
}  // namespace tosa
