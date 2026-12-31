#ifndef FROND_ZAURUS_COLLIE_KEYS_H
#define FROND_ZAURUS_COLLIE_KEYS_H

#include "keys.h"

namespace zaurus {

constexpr KeyId collieLetterKey(char letter) {
    if (letter >= 'A' && letter <= 'Z') letter += 'a' - 'A';
    return letter >= 'a' && letter <= 'z' ? KeyId(keyIdKeyboard + letter - 'a') : keyInvalid;
}

constexpr KeyId collieKeyBackspace = KeyId(keyIdKeyboard + 26);
constexpr KeyId collieKeyReturn = KeyId(keyIdKeyboard + 27);
constexpr KeyId collieKeyRightShift = KeyId(keyIdKeyboard + 28);
constexpr KeyId collieKeyPeriod = KeyId(keyIdKeyboard + 29);
constexpr KeyId collieKeyComma = KeyId(keyIdKeyboard + 30);
constexpr KeyId collieKeyShift = KeyId(keyIdKeyboard + 31);
constexpr KeyId collieKeyTab = KeyId(keyIdKeyboard + 32);
constexpr KeyId collieKeyFn = KeyId(keyIdKeyboard + 33);
constexpr KeyId collieKeySpace = KeyId(keyIdKeyboard + 34);
constexpr KeyId collieKeyApostrophe = KeyId(keyIdKeyboard + 35);
constexpr KeyId collieKeySlash = KeyId(keyIdKeyboard + 36);
constexpr KeyId collieKeyOk = KeyId(keyIdKeyboard + 37);
static_assert(collieKeyOk < keyIdVoice);

// The cradle button bypasses LoCoMo. Its ID occupies an unused scan slot.
constexpr unsigned collieCradleSyncScan = 127;

// Stock LoCoMo scan numbers are one-based, with 16 rows per column.
constexpr unsigned collieScan(KeyId key) {
    constexpr uint8_t letters[] = {109, 106, 107, 76, 60, 91, 90, 74, 57, 89, 88, 72, 120,
                                    105, 56, 54, 77, 75, 93, 59, 73, 122, 61, 92, 58, 108};
    if (key >= collieLetterKey('a') && key <= collieLetterKey('z')) return letters[key - keyIdKeyboard];
    switch (int(key)) {
        case keyIdBack:
        case keyIdPower: return 1;  // Cancel and On/Off share one physical key.
        case keyIdHard1: return 2;  // Calendar
        case keyIdHard2: return 19;  // Address Book
        case keyIdHard3: return 17;  // Menu and front light
        case keyIdHard4: return 35;  // Mail
        case keyIdHome: return 18;
        case keyIdHotSync: return collieCradleSyncScan;
        case keyIdSelect: return 33;
        case keyIdRight: return 49;
        case keyIdUp: return 50;
        case keyIdLeft: return 51;
        case keyIdDown: return 66;
        case collieKeyOk: return 67;
        case collieKeyBackspace: return 70;
        case collieKeyReturn: return 86;
        case collieKeyRightShift: return 87;
        case collieKeyPeriod: return 102;
        case collieKeyComma: return 104;
        case collieKeyShift: return 110;
        case collieKeyTab: return 111;
        case collieKeyFn: return 112;
        case collieKeySpace: return 121;
        case collieKeyApostrophe: return 123;
        case collieKeySlash: return 124;
        default: return 0;
    }
}

struct CollieKeyPosition {
    unsigned row = 0, column = 0;
    bool valid = false;
};

constexpr CollieKeyPosition collieKeyPosition(KeyId key) {
    const unsigned scan = collieScan(key);
    return scan && scan != collieCradleSyncScan ? CollieKeyPosition{(scan - 1) % 16, (scan - 1) / 16, true} : CollieKeyPosition{};
}

// The SL-B500 and SL-5600 kernels read Home at scan 3 and every other key where the SL-5500 has it.
constexpr CollieKeyPosition poodleKeyPosition(KeyId key) {
    return key == keyIdHome ? CollieKeyPosition{2, 0, true} : collieKeyPosition(key);
}

}  // namespace zaurus

#endif
