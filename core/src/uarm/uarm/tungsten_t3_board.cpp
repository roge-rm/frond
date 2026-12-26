#include "tungsten_t3_board.h"

#include <algorithm>
#include <iterator>

#include "cputil.h"
#include "device.h"
#include "pxa_battery.h"

void TungstenT3Board::Attach(SocPeriphs& sp, Keypad* keypad) {
    gpio = sp.gpio;

    // Five strobes, active low, read on three sense lines (DAL scan at 0x200aa99c).
    constexpr int8_t strobes[] = {33, 19, 20, 21, 22};
    constexpr int8_t senses[] = {0, 10, 11};
    constexpr KeyId keys[std::size(strobes)][std::size(senses)] = {
        {keyIdHard1, keyIdUp, keyInvalid},
        {keyIdHard2, keyIdDown, keyInvalid},
        {keyInvalid, keyIdLeft, keyIdHard4},
        {keyInvalid, keyIdRight, keyIdHard3},
        {keyIdVoice, keyInvalid, keyIdSelect},
    };
    for (unsigned i = 0; i < std::size(strobes); ++i) keypadDefineRow(keypad, i, strobes[i]);
    for (unsigned i = 0; i < std::size(senses); ++i) keypadDefineCol(keypad, i, senses[i]);
    for (unsigned strobe = 0; strobe < std::size(strobes); ++strobe)
        for (unsigned sense = 0; sense < std::size(senses); ++sense)
            if (keys[strobe][sense] != keyInvalid && !keypadAddMatrixKey(keypad, keys[strobe][sense], strobe, sense))
                ERR("cannot wire a Tungsten T3 matrix key");
    if (!keypadAddGpioKey(keypad, keyIdHotSync, 12, true)) ERR("cannot wire the Tungsten T3 HotSync line");

    // Reset button up, slider open, no card and nothing on the connector.
    for (unsigned pin : {1u, sliderPin, cardDetectPin, 4u}) pxaGpioSetState(gpio, pin, true);

    if (!codec.Attach(sp.ssp, sp.i2s, gpio, {24, 40, 37, 55})) ERR("cannot connect the Tungsten T3 codec");
    pxaI2cSetSlowStop(sp.i2c);
    if (!power.Attach(sp.i2c, gpio, 14)) ERR("cannot connect the Tungsten T3 power chip");
    if (!sd.Attach(sp.mem, 0x08000000, gpio, {6, 8})) ERR("cannot map the Tungsten T3 SD host");
}

void TungstenT3Board::Detach() {
    codec.Detach();
    power.Detach();
}

void TungstenT3Board::Touch(int x, int y) {
    // Both axes fall across the screen. The numbers are the ROM's own default calibration.
    if (x < 0 || y < 0) codec.SetPen(-1, -1);
    else codec.SetPen(3728 - std::min(x, 319) * 32768 / 3057, 3792 - std::min(y, 479) * 32768 / 4322);
}

void TungstenT3Board::Key(uint32_t key, bool down) {
    if (key == keyIdPower) power.SetPowerKey(down);
}

void TungstenT3Board::SetBattery(const BatteryPower& battery) {
    codec.SetBattery(pxaBatteryCount(PxaBatteryBoard::tungstenT3, battery.Percent(), battery.ExternalPower()));
    power.SetExternalPower(battery.ExternalPower());
}

void TungstenT3Board::SetSdCard(VSD* card, bool writeProtected) {
    sd.SetCard(card);
    sd.SetWriteProtected(writeProtected);
    pxaGpioSetState(gpio, cardDetectPin, !card);
}
