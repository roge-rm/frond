#ifndef FROND_BUILT_IN_KEYBOARD_MAPPING_H
#define FROND_BUILT_IN_KEYBOARD_MAPPING_H
#include "DeviceControls.h"
#include "WorkaboutKeys.h"

// The Siena types ' and ? with one key and / with its keypad's.
inline KeyId sienaHostKey(SDL_Scancode scan, bool shift = false) {
    if (scan == SDL_SCANCODE_SLASH) scan = shift ? SDL_SCANCODE_APOSTROPHE : SDL_SCANCODE_KP_DIVIDE;
    switch (scan) {
        case SDL_SCANCODE_7: case SDL_SCANCODE_KP_7: return siboKey(0, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_6: case SDL_SCANCODE_KP_6: return siboKey(0, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_5: case SDL_SCANCODE_KP_5: return siboKey(0, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_4: case SDL_SCANCODE_KP_4: return siboKey(0, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_3: case SDL_SCANCODE_KP_3: return siboKey(0, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_2: case SDL_SCANCODE_KP_2: return siboKey(0, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_1: case SDL_SCANCODE_KP_1: return siboKey(0, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_0: case SDL_SCANCODE_KP_0: return siboKey(0, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_HOME: return siboKey(0, 8, deviceTypePsionSiena);
        case SDL_SCANCODE_W: return siboKey(1, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_D: return siboKey(1, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_C: return siboKey(1, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_SPACE: return siboKey(1, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_SEMICOLON: return siboKey(1, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_O: return siboKey(1, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_8: case SDL_SCANCODE_KP_8: return siboKey(1, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_RCTRL: return siboKey(1, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_PAGEUP: return siboKey(1, 8, deviceTypePsionSiena);
        case SDL_SCANCODE_F3: return siboKey(1, 9, deviceTypePsionSiena);
        case SDL_SCANCODE_E: return siboKey(2, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_F: return siboKey(2, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_V: return siboKey(2, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_F10: case SDL_SCANCODE_INSERT: return siboKey(2, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_COMMA: return siboKey(2, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_P: return siboKey(2, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_9: case SDL_SCANCODE_KP_9: return siboKey(2, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return siboKey(2, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_PAGEDOWN: return siboKey(2, 8, deviceTypePsionSiena);
        case SDL_SCANCODE_F4: return siboKey(2, 9, deviceTypePsionSiena);
        case SDL_SCANCODE_R: return siboKey(3, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_G: return siboKey(3, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_B: return siboKey(3, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_LEFT: return siboKey(3, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_PERIOD: return siboKey(3, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_MINUS: return siboKey(3, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_EQUALS: case SDL_SCANCODE_KP_EQUALS: return siboKey(3, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_LSHIFT: return siboKey(3, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_F5: return siboKey(3, 9, deviceTypePsionSiena);
        case SDL_SCANCODE_T: return siboKey(4, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_H: return siboKey(4, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_N: return siboKey(4, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_DOWN: return siboKey(4, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_UP: return siboKey(4, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return siboKey(4, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_KP_PLUS: return siboKey(4, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_RSHIFT: return siboKey(4, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_F6: return siboKey(4, 9, deviceTypePsionSiena);
        case SDL_SCANCODE_Y: return siboKey(5, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_J: return siboKey(5, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_M: return siboKey(5, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_RIGHT: return siboKey(5, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_APOSTROPHE: return siboKey(5, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_BACKSPACE: return siboKey(5, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_KP_MULTIPLY: return siboKey(5, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_END: return siboKey(5, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_F8: return siboKey(5, 8, deviceTypePsionSiena);
        case SDL_SCANCODE_F7: return siboKey(5, 9, deviceTypePsionSiena);
        case SDL_SCANCODE_Q: return siboKey(6, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_S: return siboKey(6, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_X: return siboKey(6, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_CAPSLOCK: return siboKey(6, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_L: return siboKey(6, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_I: return siboKey(6, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_KP_DIVIDE: return siboKey(6, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_KP_MINUS: return siboKey(6, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_ESCAPE: return siboKey(6, 8, deviceTypePsionSiena);
        case SDL_SCANCODE_F2: return siboKey(6, 9, deviceTypePsionSiena);
        case SDL_SCANCODE_TAB: return siboKey(7, 0, deviceTypePsionSiena);
        case SDL_SCANCODE_A: return siboKey(7, 1, deviceTypePsionSiena);
        case SDL_SCANCODE_Z: return siboKey(7, 2, deviceTypePsionSiena);
        case SDL_SCANCODE_F11: return siboKey(7, 3, deviceTypePsionSiena);
        case SDL_SCANCODE_K: return siboKey(7, 4, deviceTypePsionSiena);
        case SDL_SCANCODE_U: return siboKey(7, 5, deviceTypePsionSiena);
        case SDL_SCANCODE_KP_PERIOD: return siboKey(7, 6, deviceTypePsionSiena);
        case SDL_SCANCODE_LCTRL: return siboKey(7, 7, deviceTypePsionSiena);
        case SDL_SCANCODE_F1: return siboKey(7, 9, deviceTypePsionSiena);
        default: return keyInvalid;
    }
}

inline KeyId siboHostKey(SDL_Scancode scan, DeviceType5 type = deviceTypePsion3a, bool laser = false, bool shift = false) {
    if (type == deviceTypePsionSiena) return sienaHostKey(scan, shift);
    if (deviceTypeIsWorkabout5(type)) {
        const auto key = [type](unsigned col, unsigned row) { return siboKey(col, row, type); };
        if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z)
            return workaboutCharacter(char('a' + scan - SDL_SCANCODE_A), type, laser).key;
        if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0)
            return workaboutCharacter("1234567890"[scan - SDL_SCANCODE_1], type, laser).key;
        if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_0)
            return workaboutCharacter("1234567890"[scan - SDL_SCANCODE_KP_1], type, laser).key;
        switch (scan) {
            case SDL_SCANCODE_ESCAPE: return key(0, type == deviceTypePsionWorkaboutMx ? 7 : 8);
            case SDL_SCANCODE_UP: return key(4, 6);
            case SDL_SCANCODE_DOWN: return key(0, 6);
            case SDL_SCANCODE_LEFT: return key(7, 5);
            case SDL_SCANCODE_RIGHT: return key(1, 6);
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return key(1, 4);
            case SDL_SCANCODE_BACKSPACE: case SDL_SCANCODE_DELETE: return key(2, 6);
            case SDL_SCANCODE_TAB: return key(3, 6);
            case SDL_SCANCODE_APPLICATION: case SDL_SCANCODE_F11: return key(5, 6);
            case SDL_SCANCODE_RALT: case SDL_SCANCODE_LALT: return key(3, 0);
            case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return key(6, 0);
            case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return key(2, 0);
            case SDL_SCANCODE_SPACE: return key(7, 0);
            case SDL_SCANCODE_F8: return key(6, 5);
            case SDL_SCANCODE_F9: return key(7, 6);
            case SDL_SCANCODE_F10: return key(6, 6);
            case SDL_SCANCODE_MINUS: case SDL_SCANCODE_KP_MINUS: return workaboutCharacter('-', type, laser).key;
            case SDL_SCANCODE_EQUALS: return laser ? key(2, 5) : key(5, 4);
            case SDL_SCANCODE_KP_PLUS: return laser ? keyInvalid : key(5, 4);
            case SDL_SCANCODE_KP_MULTIPLY: case SDL_SCANCODE_SEMICOLON: return laser ? keyInvalid : key(5, 5);
            case SDL_SCANCODE_KP_PERIOD: case SDL_SCANCODE_PERIOD: case SDL_SCANCODE_COMMA:
                return workaboutCharacter('.', type, laser).key;
            case SDL_SCANCODE_KP_DIVIDE: case SDL_SCANCODE_SLASH: return workaboutCharacter('/', type, laser).key;
            case SDL_SCANCODE_F7: return laser ? key(3, 5) : keyInvalid;
            default: return keyInvalid;
        }
    }
    if (deviceTypeIsAsic1Sibo5(type)) {
        constexpr SDL_Scancode matrix[][8] = {
            {SDL_SCANCODE_1, SDL_SCANCODE_Q, SDL_SCANCODE_F, SDL_SCANCODE_R, SDL_SCANCODE_COMMA, SDL_SCANCODE_K, SDL_SCANCODE_SLASH, SDL_SCANCODE_RIGHT},
            {SDL_SCANCODE_2, SDL_SCANCODE_A, SDL_SCANCODE_V, SDL_SCANCODE_4, SDL_SCANCODE_F10, SDL_SCANCODE_I, SDL_SCANCODE_MINUS, SDL_SCANCODE_RSHIFT},
            {SDL_SCANCODE_6, SDL_SCANCODE_Z, SDL_SCANCODE_C, SDL_SCANCODE_5, SDL_SCANCODE_M, SDL_SCANCODE_8, SDL_SCANCODE_EQUALS, SDL_SCANCODE_Y},
            {SDL_SCANCODE_PERIOD, SDL_SCANCODE_F11, SDL_SCANCODE_D, SDL_SCANCODE_T, SDL_SCANCODE_J, SDL_SCANCODE_9, SDL_SCANCODE_0, SDL_SCANCODE_LEFT},
            {SDL_SCANCODE_UP, SDL_SCANCODE_CAPSLOCK, SDL_SCANCODE_E, SDL_SCANCODE_G, SDL_SCANCODE_U, SDL_SCANCODE_O, SDL_SCANCODE_P, SDL_SCANCODE_DOWN},
            {SDL_SCANCODE_H, SDL_SCANCODE_X, SDL_SCANCODE_3, SDL_SCANCODE_B, SDL_SCANCODE_7, SDL_SCANCODE_L, SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_N},
            {SDL_SCANCODE_W, SDL_SCANCODE_S, SDL_SCANCODE_LCTRL, SDL_SCANCODE_LSHIFT, SDL_SCANCODE_LALT, SDL_SCANCODE_BACKSPACE, SDL_SCANCODE_RETURN, SDL_SCANCODE_SPACE},
            {SDL_SCANCODE_F2, SDL_SCANCODE_F5, SDL_SCANCODE_F8, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_TAB},
            {SDL_SCANCODE_F3, SDL_SCANCODE_F6},
            {SDL_SCANCODE_F1, SDL_SCANCODE_F4, SDL_SCANCODE_F7},
            {SDL_SCANCODE_ESCAPE},
        };
        switch (scan) {
        case SDL_SCANCODE_KP_ENTER: scan = SDL_SCANCODE_RETURN; break;
        case SDL_SCANCODE_RALT: scan = SDL_SCANCODE_LALT; break;
        case SDL_SCANCODE_RCTRL: scan = SDL_SCANCODE_LCTRL; break;
        default: break;
        }
        if (scan == SDL_SCANCODE_UNKNOWN) return keyInvalid;
        for (unsigned col = 0; col < 11; ++col) {
            for (unsigned row = 0; row < 8; ++row) {
                if (matrix[col][row] == scan) return siboKey(col, row, type);
            }
        }
        return keyInvalid;
    }
    if (scan == SDL_SCANCODE_F9) return siboKey(2, 8, type);
    switch (scan) {
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_RETURN: return siboKey(0, 0);
        case SDL_SCANCODE_RIGHT: return siboKey(0, 1);
        case SDL_SCANCODE_TAB: return siboKey(0, 2);
        case SDL_SCANCODE_Y: return siboKey(0, 3);
        case SDL_SCANCODE_LEFT: return siboKey(0, 4);
        case SDL_SCANCODE_DOWN: return siboKey(0, 5);
        case SDL_SCANCODE_N: return siboKey(0, 6);
        case SDL_SCANCODE_RALT:
        case SDL_SCANCODE_LALT: return siboKey(0, 7);
        case SDL_SCANCODE_F8: return siboKey(0, 8);
        case SDL_SCANCODE_F5: return siboKey(0, 9);
        case SDL_SCANCODE_F2: return siboKey(0, 10);
        case SDL_SCANCODE_SLASH: return siboKey(1, 1);
        case SDL_SCANCODE_MINUS: return siboKey(1, 2);
        case SDL_SCANCODE_EQUALS: return siboKey(1, 3);
        case SDL_SCANCODE_0: return siboKey(1, 4);
        case SDL_SCANCODE_P: return siboKey(1, 5);
        case SDL_SCANCODE_SEMICOLON: return siboKey(1, 6);
        case SDL_SCANCODE_LSHIFT: return siboKey(1, 7);
        case SDL_SCANCODE_F7: return siboKey(1, 8);
        case SDL_SCANCODE_F4: return siboKey(1, 9);
        case SDL_SCANCODE_F1: return siboKey(1, 10);
        case SDL_SCANCODE_DELETE:
        case SDL_SCANCODE_BACKSPACE: return siboKey(2, 0);
        case SDL_SCANCODE_K: return siboKey(2, 1);
        case SDL_SCANCODE_I: return siboKey(2, 2);
        case SDL_SCANCODE_8: return siboKey(2, 3);
        case SDL_SCANCODE_9: return siboKey(2, 4);
        case SDL_SCANCODE_O: return siboKey(2, 5);
        case SDL_SCANCODE_L: return siboKey(2, 6);
        case SDL_SCANCODE_RCTRL:
        case SDL_SCANCODE_LCTRL: return siboKey(2, 7);
        case SDL_SCANCODE_F6: return siboKey(2, 9);
        case SDL_SCANCODE_F3: return siboKey(2, 10);
        case SDL_SCANCODE_COMMA: return siboKey(3, 1);
        case SDL_SCANCODE_INSERT:
        case SDL_SCANCODE_F10: return siboKey(3, 2);
        case SDL_SCANCODE_M: return siboKey(3, 3);
        case SDL_SCANCODE_J: return siboKey(3, 4);
        case SDL_SCANCODE_U: return siboKey(3, 5);
        case SDL_SCANCODE_7: return siboKey(3, 6);
        case SDL_SCANCODE_RSHIFT: return siboKey(3, 7);
        case SDL_SCANCODE_SPACE: return siboKey(4, 0);
        case SDL_SCANCODE_R: return siboKey(4, 1);
        case SDL_SCANCODE_4: return siboKey(4, 2);
        case SDL_SCANCODE_5: return siboKey(4, 3);
        case SDL_SCANCODE_T: return siboKey(4, 4);
        case SDL_SCANCODE_G: return siboKey(4, 5);
        case SDL_SCANCODE_B: return siboKey(4, 6);
        case SDL_SCANCODE_CAPSLOCK: return siboKey(4, 7);
        case SDL_SCANCODE_F: return siboKey(5, 1);
        case SDL_SCANCODE_V: return siboKey(5, 2);
        case SDL_SCANCODE_C: return siboKey(5, 3);
        case SDL_SCANCODE_D: return siboKey(5, 4);
        case SDL_SCANCODE_E: return siboKey(5, 5);
        case SDL_SCANCODE_3: return siboKey(5, 6);
        case SDL_SCANCODE_APPLICATION:
        case SDL_SCANCODE_F11: return siboKey(5, 7);
        case SDL_SCANCODE_Q: return siboKey(6, 1);
        case SDL_SCANCODE_A: return siboKey(6, 2);
        case SDL_SCANCODE_Z: return siboKey(6, 3);
        case SDL_SCANCODE_S: return siboKey(6, 4);
        case SDL_SCANCODE_W: return siboKey(6, 5);
        case SDL_SCANCODE_X: return siboKey(6, 6);
        case SDL_SCANCODE_1: return siboKey(7, 1);
        case SDL_SCANCODE_2: return siboKey(7, 2);
        case SDL_SCANCODE_6: return siboKey(7, 3);
        case SDL_SCANCODE_PERIOD: return siboKey(7, 4);
        case SDL_SCANCODE_UP: return siboKey(7, 5);
        case SDL_SCANCODE_H: return siboKey(7, 6);
        case SDL_SCANCODE_POWER:
        case SDL_SCANCODE_ESCAPE: return siboKey(7, 8);
        default: return keyInvalid;
    }
}

// The game controller covers the TG50's keyboard while attached, so host keys go to the pad:
// arrows, Z/X for A/B, A/S for X/Y, Q Home, W Menu, H the Hold slide.
inline KeyId clieGamepadHostKey(SDL_Scancode scan) {
    switch (scan) {
        case SDL_SCANCODE_UP: return keyIdPadUp;
        case SDL_SCANCODE_DOWN: return keyIdPadDown;
        case SDL_SCANCODE_LEFT: return keyIdPadLeft;
        case SDL_SCANCODE_RIGHT: return keyIdPadRight;
        case SDL_SCANCODE_Z: return keyIdPadA;
        case SDL_SCANCODE_X: return keyIdPadB;
        case SDL_SCANCODE_A: return keyIdPadX;
        case SDL_SCANCODE_S: return keyIdPadY;
        case SDL_SCANCODE_Q: return keyIdPadHome;
        case SDL_SCANCODE_W: return keyIdPadMenu;
        case SDL_SCANCODE_H: return keyIdPadHold;
        default: return keyInvalid;
    }
}

// The Psion Revo's keyboard from the host's, by key position (the Revo's own layout, UK or US, makes
// the characters). Alt is Fn, the Menu key Menu; keys the Revo only has under Fn aren't mapped.
// The Series 5 and 5mx family put Record, Play and Stop on Insert, Home and Page Up.
inline KeyId revoHostKey(SDL_Scancode scan, bool recorder = false, bool osaris = false, bool geofox = false,
                         bool series7 = false) {
    constexpr std::string_view letters[] = {
        "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m",
        "n", "o", "p", "q", "r", "s", "t", "u", "v", "w", "x", "y", "z"
    };
    constexpr std::string_view digits[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "0"};
    std::string_view name;
    if (geofox) {
        if (scan == SDL_SCANCODE_POWER || scan == SDL_SCANCODE_SLEEP) return keyIdPower;
        if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_9) {
            constexpr std::string_view keypad[] = {
                "pad-1", "pad-2", "pad-3", "pad-4", "pad-5", "pad-6", "pad-7", "pad-8", "pad-9"
            };
            name = keypad[scan - SDL_SCANCODE_KP_1];
        } else switch (scan) {
            case SDL_SCANCODE_KP_0: name = "pad-0"; break;
            case SDL_SCANCODE_KP_DIVIDE: name = "pad-divide"; break;
            case SDL_SCANCODE_KP_MULTIPLY: name = "pad-times"; break;
            case SDL_SCANCODE_KP_MINUS: name = "pad-minus"; break;
            case SDL_SCANCODE_KP_PLUS: name = "pad-plus"; break;
            case SDL_SCANCODE_KP_PERIOD: name = "pad-dot"; break;
            case SDL_SCANCODE_KP_EQUALS: name = "pad-equals"; break;
            case SDL_SCANCODE_MINUS: name = "minus"; break;
            case SDL_SCANCODE_EQUALS: name = "equals"; break;
            case SDL_SCANCODE_GRAVE: case SDL_SCANCODE_NONUSHASH: name = "hash"; break;
            case SDL_SCANCODE_LEFTBRACKET: name = "lbracket"; break;
            case SDL_SCANCODE_RIGHTBRACKET: name = "rbracket"; break;
            case SDL_SCANCODE_BACKSLASH: case SDL_SCANCODE_NONUSBACKSLASH: name = "backslash"; break;
            case SDL_SCANCODE_SEMICOLON: name = "semicolon"; break;
            case SDL_SCANCODE_SLASH: name = "slash"; break;
            default: break;
        }
    }
    if (series7) {
        switch (scan) {
            case SDL_SCANCODE_MINUS: name = "minus"; break;
            case SDL_SCANCODE_EQUALS: case SDL_SCANCODE_KP_EQUALS: name = "equals"; break;
            case SDL_SCANCODE_SEMICOLON: name = "semicolon"; break;
            case SDL_SCANCODE_SLASH: case SDL_SCANCODE_KP_DIVIDE: name = "slash"; break;
            case SDL_SCANCODE_BACKSLASH: case SDL_SCANCODE_NONUSBACKSLASH: name = "backslash"; break;
            case SDL_SCANCODE_F10: name = "notify"; break;
            case SDL_SCANCODE_POWER: case SDL_SCANCODE_SLEEP: return keyIdPower;
            default: break;
        }
    }
    if (name.empty()) {
        if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) name = letters[scan - SDL_SCANCODE_A];
        else if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0) name = digits[scan - SDL_SCANCODE_1];
        else switch (scan) {
            case SDL_SCANCODE_ESCAPE: name = "esc"; break;
            case SDL_SCANCODE_BACKSPACE: case SDL_SCANCODE_DELETE: name = series7 ? "delete" : "del"; break;
            case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: name = "enter"; break;
            case SDL_SCANCODE_TAB: name = "tab"; break;
            case SDL_SCANCODE_SPACE: name = "space"; break;
            case SDL_SCANCODE_APOSTROPHE: name = "quote"; break;
            case SDL_SCANCODE_COMMA: name = "comma"; break;
            case SDL_SCANCODE_PERIOD: name = "dot"; break;
            case SDL_SCANCODE_LSHIFT: name = "lshift"; break;
            case SDL_SCANCODE_RSHIFT: name = "rshift"; break;
            case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: name = "ctrl"; break;
            case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: name = "fn"; break;
            case SDL_SCANCODE_APPLICATION: case SDL_SCANCODE_MENU: case SDL_SCANCODE_F1: name = "menu"; break;
            case SDL_SCANCODE_UP: name = "up"; break;
            case SDL_SCANCODE_DOWN: name = "down"; break;
            case SDL_SCANCODE_LEFT: name = "left"; break;
            case SDL_SCANCODE_RIGHT: name = "right"; break;
            case SDL_SCANCODE_INSERT: name = recorder ? "record" : ""; break;
            case SDL_SCANCODE_HOME: name = recorder ? "play" : ""; break;
            case SDL_SCANCODE_PAGEUP: name = recorder ? "stop" : ""; break;
            default: return keyInvalid;
        }
    }
    const RevoLegends legends = series7 ? RevoLegends::series7 : geofox ? RevoLegends::geofox :
        osaris ? RevoLegends::osaris : recorder ? RevoLegends::series5mx : RevoLegends::uk;
    const int index = name.empty() ? -1 : revoKeyIndex(legends, name);
    return index < 0 ? keyInvalid : revoArtKey(revoArt(legends).keys[index]);
}

inline KeyId netPadHostKey(SDL_Scancode scan) {
    switch (scan) {
        case SDL_SCANCODE_UP: return keyIdUp;
        case SDL_SCANCODE_DOWN: return keyIdDown;
        case SDL_SCANCODE_LEFT: return keyIdLeft;
        case SDL_SCANCODE_RIGHT: return keyIdRight;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return keyIdSelect;
        case SDL_SCANCODE_ESCAPE: return keyIdBack;
        case SDL_SCANCODE_F1: return keyIdFunction;
        case SDL_SCANCODE_POWER: case SDL_SCANCODE_SLEEP: return keyIdPower;
        default: return keyInvalid;
    }
}

inline KeyId hp360lxHostKey(SDL_Keysym key) {
    if (key.scancode == SDL_SCANCODE_POWER || key.scancode == SDL_SCANCODE_SLEEP) return keyIdPower;
    // SDL symbols follow the host layout. In AZERTY, A/Q, W/Z and M change
    // positions. Use the physical scancode for digits and non-printing keys.
    auto scan = key.scancode;
    if (key.sym >= SDLK_a && key.sym <= SDLK_z) {
        scan = SDL_Scancode(SDL_SCANCODE_A + key.sym - SDLK_a);
    } else if (scan < SDL_SCANCODE_1 || scan > SDL_SCANCODE_0) {
        switch (key.sym) {
            case SDLK_COMMA: scan = SDL_SCANCODE_COMMA; break;
            case SDLK_PERIOD: scan = SDL_SCANCODE_PERIOD; break;
            case SDLK_SEMICOLON: scan = SDL_SCANCODE_SEMICOLON; break;
            case SDLK_SLASH: scan = SDL_SCANCODE_SLASH; break;
            case SDLK_EQUALS: scan = SDL_SCANCODE_EQUALS; break;
            case SDLK_MINUS: scan = SDL_SCANCODE_MINUS; break;
            default: break;
        }
    }
    if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_9)
        scan = SDL_Scancode(SDL_SCANCODE_1 + scan - SDL_SCANCODE_KP_1);
    switch (scan) {
        case SDL_SCANCODE_KP_0: scan = SDL_SCANCODE_0; break;
        case SDL_SCANCODE_KP_PERIOD: scan = SDL_SCANCODE_PERIOD; break;
        case SDL_SCANCODE_KP_ENTER: scan = SDL_SCANCODE_RETURN; break;
        case SDL_SCANCODE_RCTRL: scan = SDL_SCANCODE_LCTRL; break;
        case SDL_SCANCODE_RGUI: scan = SDL_SCANCODE_LGUI; break;
        case SDL_SCANCODE_CAPSLOCK: scan = SDL_SCANCODE_RSHIFT; break;
        default: break;
    }
    constexpr SDL_Scancode scans[] = {
        SDL_SCANCODE_ESCAPE, SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4,
        SDL_SCANCODE_5, SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9,
        SDL_SCANCODE_0, SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_BACKSPACE,
        SDL_SCANCODE_GRAVE, SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R,
        SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P,
        SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_BACKSLASH,
        SDL_SCANCODE_TAB, SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F,
        SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L,
        SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_RETURN,
        SDL_SCANCODE_LSHIFT, SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V,
        SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M, SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD,
        SDL_SCANCODE_SLASH, SDL_SCANCODE_UP, SDL_SCANCODE_RSHIFT,
        SDL_SCANCODE_LCTRL, SDL_SCANCODE_LGUI, SDL_SCANCODE_LALT, SDL_SCANCODE_F10, SDL_SCANCODE_SPACE,
        SDL_SCANCODE_RALT, SDL_SCANCODE_DELETE, SDL_SCANCODE_LEFT, SDL_SCANCODE_DOWN, SDL_SCANCODE_RIGHT,
    };
    static_assert(std::size(scans) == hp360lxKeyCount);
    for (int i = 0; i < hp360lxKeyCount; ++i) if (scans[i] == scan) return hp360lxKey(i);
    return keyInvalid;
}

struct TungstenCHostKey {
    KeyId key{keyInvalid};
    KeyId modifier{keyInvalid};
};

// The Tungsten C's keys in tungstenCKey order, with the blue symbols typed through Function. Shift and Caps Lock press
// Caps only with a letter and without Alt, as Function and Caps together open Find. Return is the keyboard's Enter, so the number pad's Enter
// presses the five-way.
inline TungstenCHostKey tungstenCHostKey(const SDL_Keysym& event) {
    constexpr int letters[]{10, 25, 23, 12, 2, 13, 14, 15, 7, 16, 17, 18, 27,
                            26, 8, 9, 0, 3, 11, 4, 6, 24, 1, 22, 5, 21};
    constexpr KeyId function = tungstenCKey(30), caps = tungstenCKey(31);
    const bool shift = event.mod & KMOD_SHIFT;
    if (event.sym >= SDLK_a && event.sym <= SDLK_z)
        return {tungstenCKey(letters[event.sym - SDLK_a]),
                !(event.mod & KMOD_ALT) && shift != bool(event.mod & KMOD_CAPS) ? caps : keyInvalid};
    const auto scan = event.scancode;
    if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_0) return {tungstenCKey(scan - SDL_SCANCODE_KP_1), function};
    switch (scan) {
        case SDL_SCANCODE_UNKNOWN: return {};  // A controller presses the device's own buttons.
        case SDL_SCANCODE_BACKSPACE: case SDL_SCANCODE_DELETE: return {tungstenCKey(19)};
        case SDL_SCANCODE_TAB: return {tungstenCKey(20)};
        case SDL_SCANCODE_KP_PERIOD: return {tungstenCKey(28)};
        case SDL_SCANCODE_KP_PLUS: return {tungstenCKey(12), function};
        case SDL_SCANCODE_KP_MINUS: return {tungstenCKey(13), function};
        case SDL_SCANCODE_KP_MULTIPLY: return {tungstenCKey(14), function};
        case SDL_SCANCODE_KP_DIVIDE: return {tungstenCKey(11), function};
        case SDL_SCANCODE_RETURN: return {tungstenCKey(29)};
        case SDL_SCANCODE_KP_ENTER: return {keyIdSelect};
        case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return {function};
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return {event.mod & KMOD_ALT ? caps : keyInvalid};
        case SDL_SCANCODE_SPACE: return {tungstenCKey(32)};
        case SDL_SCANCODE_APPLICATION: case SDL_SCANCODE_MENU: return {tungstenCKey(33)};
        default: break;
    }
    if (!shift && scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0) return {tungstenCKey(scan - SDL_SCANCODE_1), function};
    // The symbols of a US keyboard. The rest are in Palm OS's on-screen keyboard.
    struct Symbol { SDL_Keycode sym; bool shift; int key; };
    constexpr Symbol symbols[]{
        {SDLK_SLASH, false, 11}, {SDLK_MINUS, false, 13}, {SDLK_QUOTE, false, 17}, {SDLK_COMMA, false, 26},
        {SDLK_SEMICOLON, true, 10}, {SDLK_EQUALS, true, 12}, {SDLK_8, true, 14}, {SDLK_MINUS, true, 15},
        {SDLK_QUOTE, true, 16}, {SDLK_2, true, 18}, {SDLK_4, true, 21}, {SDLK_9, true, 22}, {SDLK_0, true, 23},
        {SDLK_3, true, 24}, {SDLK_1, true, 25}, {SDLK_SLASH, true, 27}};
    for (const auto& symbol : symbols)
        if (event.sym == symbol.sym && shift == symbol.shift) return {tungstenCKey(symbol.key), function};
    if (event.sym == SDLK_PERIOD && !shift) return {tungstenCKey(28)};
    return {};
}

struct TreoHostKey {
    KeyId key{keyInvalid};
    bool option{false}, shift{false};
};

// The Treo 600 has one Option and one Shift key, and types 0 with Option held. Its ROM drops symbols
// typed with Shift down, so the computer's Shift is only sent with a letter.
inline TreoHostKey treoHostKey(const SDL_Keysym& event, bool treo600 = false) {
    constexpr int letters[]{10, 25, 23, 12, 2, 13, 14, 15, 7, 16, 17, 18, 27,
                            26, 8, 9, 0, 3, 11, 4, 6, 24, 1, 22, 5, 21};
    if (event.sym >= SDLK_a && event.sym <= SDLK_z)
        return {treoKey(letters[event.sym - SDLK_a]), false,
                treo600 && bool(event.mod & KMOD_SHIFT) != bool(event.mod & KMOD_CAPS)};

    constexpr int digits[]{2, 3, 4, 12, 13, 14, 22, 23, 24};
    const auto scan = event.scancode;
    // The Treo 600's symbols, from the same keys on a US keyboard.
    if (treo600 && (event.mod & KMOD_SHIFT)) {
        switch (scan) {
            case SDL_SCANCODE_1: return {treoKey(16), true};
            case SDL_SCANCODE_2: return {treoKey(7), true};
            case SDL_SCANCODE_3: return {treoKey(25), true};
            case SDL_SCANCODE_4: return {treoKey(15), true};
            case SDL_SCANCODE_7: return {treoKey(10), true};
            case SDL_SCANCODE_8: return {treoKey(21), true};
            case SDL_SCANCODE_9: return {treoKey(5), true};
            case SDL_SCANCODE_0: return {treoKey(6), true};
            case SDL_SCANCODE_EQUALS: return {treoKey(1), true};
            case SDL_SCANCODE_SEMICOLON: return {treoKey(17), true};
            case SDL_SCANCODE_APOSTROPHE: return {treoKey(8), true};
            case SDL_SCANCODE_SLASH: return {treoKey(26), true};
            default: break;
        }
    }
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_9)
        return {treoKey(digits[scan - SDL_SCANCODE_1]), true};
    if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_9)
        return {treoKey(digits[scan - SDL_SCANCODE_KP_1]), true};
    if (treo600 && scan == SDL_SCANCODE_PAGEUP) return {keyIdVolumeUp};
    if (treo600 && scan == SDL_SCANCODE_PAGEDOWN) return {keyIdVolumeDown};
    switch (scan) {
        case SDL_SCANCODE_0: case SDL_SCANCODE_KP_0: return {treoKey(31), treo600};
        case SDL_SCANCODE_BACKSPACE: case SDL_SCANCODE_DELETE: return {treoKey(19)};
        case SDL_SCANCODE_LALT: return {treoKey(20)};
        case SDL_SCANCODE_PERIOD: case SDL_SCANCODE_KP_PERIOD: return {treoKey(28)};
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return {treoKey(29)};
        case SDL_SCANCODE_LSHIFT: return {treo600 ? keyInvalid : treoKey(30)};
        case SDL_SCANCODE_SPACE: return {treoKey(32)};
        case SDL_SCANCODE_RALT: return {treoKey(treo600 ? 20 : 33)};
        case SDL_SCANCODE_RSHIFT: return {treo600 ? keyInvalid : treoKey(34)};
        case SDL_SCANCODE_APPLICATION: case SDL_SCANCODE_MENU: return {treoKey(35)};
        default: break;
    }
    switch (event.sym) {
        case SDLK_SLASH: return {treoKey(0), true};
        case SDLK_PLUS: return {treoKey(1), true};
        case SDLK_MINUS: return {treoKey(11), true};
        case SDLK_QUOTE: return {treoKey(18), true};
        case SDLK_COMMA: return {treoKey(27), true};
        default: return {};
    }
}

inline KeyId h4350HostKey(const SDL_Keysym& event) {
    constexpr int letters[]{10, 25, 23, 12, 2, 13, 14, 15, 7, 16, 17, 18, 27,
                            26, 8, 9, 0, 3, 11, 4, 6, 24, 1, 22, 5, 21};
    if (event.sym >= SDLK_a && event.sym <= SDLK_z)
        return h4350Key(letters[event.sym - SDLK_a]);
    if (event.sym == SDLK_QUESTION || (event.scancode == SDL_SCANCODE_SLASH && (event.mod & KMOD_SHIFT)))
        return h4350Key(37);
    switch (event.scancode) {
        case SDL_SCANCODE_BACKSPACE: return h4350Key(19);
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return h4350Key(20);
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return h4350Key(29);
        case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return h4350Key(30);
        case SDL_SCANCODE_TAB: return h4350Key(31);
        case SDL_SCANCODE_APPLICATION: case SDL_SCANCODE_MENU: return h4350Key(32);
        case SDL_SCANCODE_SPACE: return h4350Key(34);
        case SDL_SCANCODE_PERIOD: case SDL_SCANCODE_KP_PERIOD: return h4350Key(35);
        case SDL_SCANCODE_COMMA: return h4350Key(36);
        case SDL_SCANCODE_APOSTROPHE: return h4350Key(38);
        default: return keyInvalid;
    }
}

// The blue legends for the host's digits and slash.
inline KeyId h4350HostFunctionKey(SDL_Scancode scan) {
    constexpr int digits[]{6, 7, 8, 16, 17, 18, 26, 27, 28, 36};
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0)
        return h4350Key(digits[scan - SDL_SCANCODE_1]);
    if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_0)
        return h4350Key(digits[scan - SDL_SCANCODE_KP_1]);
    if (scan == SDL_SCANCODE_SLASH || scan == SDL_SCANCODE_KP_DIVIDE) return h4350Key(9);
    return keyInvalid;
}

inline KeyId uxHostKey(SDL_Scancode scan) {
    constexpr int letters[]{22, 36, 34, 24, 13, 25, 26, 27, 18, 28, 29, 30, 38,
                            37, 19, 20, 11, 14, 23, 15, 17, 35, 12, 33, 16, 32};
    if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) return uxKey(letters[scan - SDL_SCANCODE_A]);
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0) return uxKey(scan - SDL_SCANCODE_1);
    switch (scan) {
        case SDL_SCANCODE_BACKSPACE: return uxKey(10);
        case SDL_SCANCODE_APOSTROPHE: return uxKey(21); // @ on the CLIÉ
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return uxKey(31);
        case SDL_SCANCODE_UP: return uxKey(39);
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return uxKey(40);
        case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return uxKey(41);
        case SDL_SCANCODE_TAB: return uxKey(42);
        case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return uxKey(43);
        case SDL_SCANCODE_SPACE: return uxKey(44);
        case SDL_SCANCODE_COMMA: return uxKey(45);
        case SDL_SCANCODE_PERIOD: return uxKey(46);
        case SDL_SCANCODE_LEFT: return uxKey(47);
        case SDL_SCANCODE_DOWN: return uxKey(48);
        case SDL_SCANCODE_RIGHT: return uxKey(49);
        default: return keyInvalid;
    }
}

inline KeyId tg50HostKey(SDL_Scancode scan) {
    switch (scan) {
        case SDL_SCANCODE_CAPSLOCK: return tg50Key(2,0);
        case SDL_SCANCODE_TAB: return tg50Key(3,0);
        case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return tg50Key(4,0);
        case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return tg50Key(5,0);
        case SDL_SCANCODE_LALT: return tg50Key(6,0);
        case SDL_SCANCODE_RALT: return tg50Key(7,0);
        case SDL_SCANCODE_Q: return tg50Key(2,1);
        case SDL_SCANCODE_W: return tg50Key(2,2);
        case SDL_SCANCODE_E: return tg50Key(2,3);
        case SDL_SCANCODE_R: return tg50Key(2,4);
        case SDL_SCANCODE_T: return tg50Key(2,5);
        case SDL_SCANCODE_Y: return tg50Key(3,1);
        case SDL_SCANCODE_U: return tg50Key(3,2);
        case SDL_SCANCODE_I: return tg50Key(3,3);
        case SDL_SCANCODE_O: return tg50Key(3,4);
        case SDL_SCANCODE_P: return tg50Key(3,5);
        case SDL_SCANCODE_A: return tg50Key(4,1);
        case SDL_SCANCODE_S: return tg50Key(4,2);
        case SDL_SCANCODE_D: return tg50Key(4,3);
        case SDL_SCANCODE_F: return tg50Key(4,4);
        case SDL_SCANCODE_G: return tg50Key(4,5);
        case SDL_SCANCODE_H: return tg50Key(2,6);
        case SDL_SCANCODE_J: return tg50Key(3,6);
        case SDL_SCANCODE_K: return tg50Key(4,6);
        case SDL_SCANCODE_L: return tg50Key(5,6);
        case SDL_SCANCODE_Z: return tg50Key(5,1);
        case SDL_SCANCODE_X: return tg50Key(5,2);
        case SDL_SCANCODE_C: return tg50Key(5,3);
        case SDL_SCANCODE_V: return tg50Key(5,4);
        case SDL_SCANCODE_B: return tg50Key(5,5);
        case SDL_SCANCODE_N: return tg50Key(6,1);
        case SDL_SCANCODE_M: return tg50Key(6,2);
        case SDL_SCANCODE_SPACE: return tg50Key(7,1);
        case SDL_SCANCODE_MINUS: return tg50Key(7,2);
        case SDL_SCANCODE_COMMA: return tg50Key(6,3);
        case SDL_SCANCODE_PERIOD: return tg50Key(6,4);
        case SDL_SCANCODE_UP: return tg50Key(6,5);
        case SDL_SCANCODE_DOWN: return tg50Key(6,6);
        case SDL_SCANCODE_LEFT: return tg50Key(7,3);
        case SDL_SCANCODE_RIGHT: return tg50Key(7,4);
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return tg50Key(7,5);
        case SDL_SCANCODE_BACKSPACE: return tg50Key(7,6);
        default: return keyInvalid;
    }
}

inline KeyId builtInKeyboardKey(const DeviceControlProfile& profile, SDL_Scancode scan) {
    if (profile.style == DeviceControlStyle::ux50 || profile.style == DeviceControlStyle::ux40) return uxHostKey(scan);
    if (profile.style == DeviceControlStyle::tg50) return tg50HostKey(scan);
    if (!deviceNxStyle(profile.style)) return keyInvalid;
    // The same matrix. The NX70V and NZ90 have ; and comma where the others have comma and minus.
    if (profile.style == DeviceControlStyle::nx70v || profile.style == DeviceControlStyle::nz90) {
        if (scan == SDL_SCANCODE_MINUS) return keyInvalid;
        if (scan == SDL_SCANCODE_SEMICOLON) return nxMatrixKey(6, 3);
        if (scan == SDL_SCANCODE_COMMA) return nxMatrixKey(7, 2);
    }
    const KeyId key = tg50HostKey(scan);
    if (key == keyInvalid) return key;
    return nxMatrixKey(2 + (key - keyIdKeyboard) / 7, (key - keyIdKeyboard) % 7);
}
#endif
