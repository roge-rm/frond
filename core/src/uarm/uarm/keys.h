//(c) uARM project    https://github.com/uARM-Palm/uARM    uARM@dmitry.gr

#ifndef _KEYS_H_
#define _KEYS_H_

#include <cstdint>
#include <functional>

#include "pxa_GPIO.h"
#include "device_type5.h"

struct Keypad;

enum KeyId {
    keyInvalid = 0,
    keyIdHard1 = 1,
    keyIdHard2 = 2,
    keyIdHard3 = 3,
    keyIdHard4 = 4,
    keyIdUp = 5,
    keyIdDown = 6,
    keyIdLeft = 7,
    keyIdRight = 8,
    keyIdSelect = 9,
    keyIdPower = 10,
    // CLIE PEG-TG50 keys: Home and Graffiti in the app row, the side Jog Dial and Back,
    // then its 42 keyboard keys in rows from the top left.
    keyIdHome = 11,
    keyIdGraffiti = 12,
    keyIdJogUp = 13,
    keyIdJogDown = 14,
    keyIdJogPress = 15,
    keyIdBack = 16,
    keyIdKeyboard = 17,
    // Zire 72 side voice button (KPC direct key 7), after the TG50's keyboard keys.
    keyIdVoice = keyIdKeyboard + 42,
    keyIdHold = keyIdVoice + 1,
    // The connector's HotSync line (E2 GPIO4, TX GPIO10), pulled low while pressed.
    keyIdHotSync = keyIdHold + 1,
    // Tapwave Zodiac Function key and shoulder triggers. Its Home key is keyIdHome and its
    // Action keys are keyIdHard1-4.
    keyIdFunction = keyIdHotSync + 1,
    keyIdTriggerLeft = keyIdFunction + 1,
    keyIdTriggerRight = keyIdTriggerLeft + 1,
    // Pushing the Zodiac's analogue stick in.
    keyIdStickPress = keyIdTriggerRight + 1,
    // The Zodiac's Bluetooth button.
    keyIdBluetooth = keyIdStickPress + 1,
    // Sony PEGA-GC10 game controller on a CLIE's connector: its four arrows, A, B, X, Y, Home,
    // Menu and the Hold slide.
    keyIdPadUp = keyIdBluetooth + 1,
    keyIdPadDown = keyIdPadUp + 1,
    keyIdPadLeft = keyIdPadDown + 1,
    keyIdPadRight = keyIdPadLeft + 1,
    keyIdPadA = keyIdPadRight + 1,
    keyIdPadB = keyIdPadA + 1,
    keyIdPadX = keyIdPadB + 1,
    keyIdPadY = keyIdPadX + 1,
    keyIdPadHome = keyIdPadY + 1,
    keyIdPadMenu = keyIdPadHome + 1,
    keyIdPadHold = keyIdPadMenu + 1,
    keyIdVolumeUp = keyIdPadHold + 1,
    keyIdVolumeDown = keyIdVolumeUp + 1,
    // The Treo 180, 180g, 270 and 300 flip lid as drawn closed: a press opens it.
    keyIdLid = keyIdVolumeDown + 1,
    keyIdAntenna,
    keyIdRedwoodSwivel,
    keyIdCameraRotate,
    keyIdCapture,
    keyIdWireless,
    keyIdGeofoxKeyboard = keyIdKeyboard + 7 * 11,
    keyIdSiboKeyboard = keyIdGeofoxKeyboard + 8 * 12,
    keyIdAsic2Keyboard = keyIdSiboKeyboard + 8 * 11,
    keyIdSeries7Keyboard = keyIdAsic2Keyboard + 10 * 8,
    keyIdTungstenWKeyboard = keyIdSeries7Keyboard + 8 * 8 + 1,
    keyIdTosaKeyboard = keyIdTungstenWKeyboard + 48,
    keyIdCount = keyIdTosaKeyboard + 7 * 11
};

// Microsoft Device Emulator keys: soft keys 0 and 1, Talk and End 2 and 3,
// then the phone keypad (1 to 9, *, 0, #). keyIdHard1 and 2 are the Pocket PC's Button 1 and 2.
constexpr KeyId deviceEmulatorKey(int n) { return KeyId(keyIdKeyboard + n); }
// The Pocket PC's Button 3 and 4 (VK_APP3 and 4), which the SDK skins leave out.
constexpr KeyId deviceEmulatorButton3 = deviceEmulatorKey(16), deviceEmulatorButton4 = deviceEmulatorKey(17);
constexpr KeyId deviceEmulatorScanKey(unsigned scan) { return KeyId(keyIdKeyboard + 128 + scan); }

// Treo 650 keys in art order, beginning with Q and ending with Menu.
constexpr KeyId treoKey(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int treoKeyCount = 36;

// TG50 keyboard key at drive line 2-7 and column 0-6 of the ROM's keyboard code table; column c
// reads sense bit (c == 0 ? 1 : c == 1 ? 0 : c). Column 0 holds the modifiers and Tab.
constexpr KeyId tg50Key(int drive, int column) { return KeyId(keyIdKeyboard + (drive - 2) * 7 + column); }

// The CLIE NX70V keyboard shares the TG50's matrix. Its keys are numbered in art order from the top
// left (nx70vKey in DeviceControls.h); this gives the key at a TG50 matrix position.
constexpr KeyId nxMatrixKey(int drive, int column) {
    constexpr uint8_t keys[6][7] = {
        {41, 0, 1, 2, 3, 4, 15},        // Caps lock, Q W E R T, H
        {19, 5, 6, 7, 8, 9, 16},        // Tab, Y U I O P, J
        {36, 10, 11, 12, 13, 14, 17},   // Shift, A S D F G, K
        {28, 20, 21, 22, 23, 24, 18},   // Ctrl, Z X C V B, L
        {29, 25, 26, 33, 32, 34, 39},   // Fn, N M ; . page up, page down
        {30, 37, 31, 38, 40, 35, 27},   // Alt, space, comma, left, right, Enter, Backspace
    };
    return KeyId(keyIdKeyboard + keys[drive - 2][column]);
}

// AtlantiC keyboard matrix in the order the stock ROM strobes it.
constexpr int tungstenWKeyCount = 48;
constexpr KeyId tungstenWKey(int position) { return KeyId(keyIdTungstenWKeyboard + position); }

// Redwood keyboard key on row PR0–5 and column PJ0–6.
constexpr KeyId redwoodKey(int row, int column) { return KeyId(keyIdKeyboard + row * 7 + column); }

// Palm Tungsten C thumb keyboard key n, 0-33 from the top left. Home is keyIdHome.
constexpr KeyId tungstenCKey(int n) { return KeyId(keyIdKeyboard + n); }
constexpr int tungstenCKeyCount = 34;

// Psion Revo keyboard key at its matrix column 0-7 and row 0-6 (revoBoard::revoKeys).
constexpr KeyId revoKey(int column, int row) { return KeyId(keyIdKeyboard + column * 7 + row); }

// Geofox One keyboard at its Eiger matrix column 0-7 and row 0-11.
constexpr KeyId geofoxKey(int column, int row) { return KeyId(keyIdGeofoxKeyboard + column * 12 + row); }

// Spitz sense and strobe are the row and column in the device's key art.
constexpr KeyId spitzKey(int sense, int strobe) {
    constexpr uint16_t switches[] = {0x7ff, 0x7fe, 0xff, 0x2ff, 0x37f, 0x4bf, 0x1ff};
    if (sense < 0 || sense >= 7 || strobe < 0 || strobe >= 11 ||
        !(switches[sense] & (1u << strobe)))
        return keyInvalid;
    switch (sense * 11 + strobe) {
        case 0 * 11 + 9: return keyIdJogPress;
        case 1 * 11 + 9: return keyIdJogDown;
        case 1 * 11 + 10: return keyIdJogUp;
        case 3 * 11 + 0: return keyIdHard2;
        case 4 * 11 + 0: return keyIdHard1;
        case 5 * 11 + 0: return keyIdHard3;
        case 5 * 11 + 7: return keyIdUp;
        case 6 * 11 + 0: return keyIdHome;
        case 6 * 11 + 3: return keyIdBack;
        case 6 * 11 + 4: return keyIdSelect;
        case 6 * 11 + 5: return keyIdHard4;
        case 6 * 11 + 6: return keyIdLeft;
        case 6 * 11 + 7: return keyIdDown;
        case 6 * 11 + 8: return keyIdRight;
        default: return KeyId(keyIdKeyboard + sense * 11 + strobe);
    }
}

// Nokia Series 80 key by its number (helen_keys.h), 8 to 95 and the lid's 0x70 to 0x88. No key has
// number 71, which keyIdLid falls on.
constexpr KeyId nokiaS80Key(int number) {
    if (number >= 0x70 && number < 0x89) return KeyId(keyIdKeyboard + 88 + number - 0x70);
    return number >= 8 && number < 96 ? KeyId(keyIdKeyboard + number - 8) : keyInvalid;
}
constexpr int nokiaS80KeyNumber(KeyId key) {
    const int index = int(key) - keyIdKeyboard;
    if (index < 0 || index >= 113) return -1;
    return index < 88 ? index + 8 : index - 88 + 0x70;
}

// The HP 360LX keyboard, numbered from the top left as shown on its key art.
constexpr int hp360lxKeyCount = 64;
constexpr KeyId hp360lxKey(int index) {
    return KeyId(index < 50 ? keyIdKeyboard + index : keyIdPadHold + 1 + index - 50);
}
constexpr int hp360lxKeyIndex(KeyId key) {
    if (key >= hp360lxKey(0) && key <= hp360lxKey(49)) return key - hp360lxKey(0);
    if (key >= hp360lxKey(50) && key < hp360lxKey(hp360lxKeyCount)) return 50 + key - hp360lxKey(50);
    switch (key) {
        case keyIdSelect: return 40;
        case keyIdUp: return 52;
        case keyIdLeft: return 61;
        case keyIdDown: return 62;
        case keyIdRight: return 63;
        default: return -1;
    }
}
static_assert(hp360lxKey(49) < keyIdPadUp && hp360lxKey(hp360lxKeyCount - 1) < keyIdGeofoxKeyboard);

// Corgi sense 0–7 and strobe 0–11 use the stock keyboard scan order.
constexpr KeyId corgiKey(unsigned sense, unsigned strobe) {
    constexpr uint16_t switches[] = {0x1fe, 0x1fe, 0xff, 0x2ff, 0x57f, 0x8bf, 0x1ff, 0x1f};
    if (sense >= 8 || strobe >= 12 || !(switches[sense] & (1u << strobe))) return keyInvalid;
    switch (sense * 12 + strobe) {
        case 3 * 12 + 0: return keyIdHard2;
        case 4 * 12 + 0: return keyIdHard1;
        case 5 * 12 + 0: return keyIdHard3;
        case 5 * 12 + 7: return keyIdUp;
        case 6 * 12 + 0: return keyIdHome;
        case 6 * 12 + 3: return keyIdBack;
        case 6 * 12 + 4: return keyIdSelect;
        case 6 * 12 + 5: return keyIdHard4;
        case 6 * 12 + 6: return keyIdLeft;
        case 6 * 12 + 7: return keyIdDown;
        case 6 * 12 + 8: return keyIdRight;
        case 7 * 12 + 0: return keyIdPower;
        case 7 * 12 + 1: return keyIdJogPress;
        case 7 * 12 + 3: return keyIdJogDown;
        case 7 * 12 + 4: return keyIdJogUp;
        default: return KeyId(keyIdKeyboard + sense * 12 + strobe);
    }
}

constexpr int spitzTabletKeyY = 665;

// ASIC9 keyboard columns and Port AB bits.
constexpr KeyId siboKey(unsigned column, unsigned row, DeviceType5 type = deviceTypePsion3a) {
    if (deviceTypeIsAsic1Sibo5(type)) {
        constexpr uint8_t switches[] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x87, 3, 7, 1};
        return column <= 10 && row < 8 && (switches[column] & (1u << row))
            ? KeyId(keyIdAsic2Keyboard + column * 8 + row) : keyInvalid;
    }
    constexpr uint16_t clamshell[] = {0x7ff, 0x7fe, 0x6ff, 0x0fe, 0x0ff, 0x0fe, 0x07e, 0x17e};
    constexpr uint16_t siena[] = {0x1ff, 0x3ff, 0x3ff, 0x2ff, 0x2ff, 0x3ff, 0x3ff, 0x2ff};
    if (column >= 8 || row >= 11) return keyInvalid;
    const unsigned workabout = 0x7f | (column == 0 ? (type == deviceTypePsionWorkaboutMx ? 0x80 : 0x100) : 0);
    const unsigned mask = deviceTypeIsWorkabout5(type) ? workabout :
                          type == deviceTypePsionSiena ? siena[column] :
                          deviceTypeSiboHasBacklight5(type) && column == 2 ? 0x7ff : clamshell[column];
    return mask & (1u << row) ? KeyId(keyIdSiboKeyboard + column * 11 + row) : keyInvalid;
}

constexpr int siboKeyIndex(KeyId key, DeviceType5 type) {
    const bool asic2 = deviceTypeIsAsic1Sibo5(type);
    const int index = key - (asic2 ? keyIdAsic2Keyboard : keyIdSiboKeyboard);
    const int rows = asic2 ? 8 : 11;
    return index >= 0 && siboKey(index / rows, index % rows, type) == key && key != keyInvalid ? index : -1;
}

namespace tosa {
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
}

struct Keypad *keypadInit(struct PxaGpio *gpio, bool matrixHasPullUps);
bool keypadDefineRow(struct Keypad *kp, unsigned rowIdx, int8_t gpio);
bool keypadDefineCol(struct Keypad *kp, unsigned colIdx, int8_t gpio);
bool keypadAddGpioKey(struct Keypad *kp, enum KeyId key, int8_t gpioNum, bool activeHigh);
bool keypadAddMatrixKey(struct Keypad *kp, enum KeyId key, unsigned row, unsigned col);

void keypadKeyEvt(struct Keypad *kp, enum KeyId key, bool wentDown);

void keypadSetWakeGpio(struct Keypad* kp, int8_t wake, int8_t power);
void keypadReset(struct Keypad *kp);
std::function<void()> keypadCaptureInput(struct Keypad *kp);

#endif
