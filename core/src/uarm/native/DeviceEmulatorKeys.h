#pragma once

#include <SDL.h>

#include "keys.h"

namespace deviceEmulator {

inline KeyId windowKey(SDL_Keycode code, bool smartphone) {
    if (smartphone && code >= SDLK_1 && code <= SDLK_9) return deviceEmulatorKey(4 + code - SDLK_1);
    if (smartphone && code >= SDLK_KP_1 && code <= SDLK_KP_9) return deviceEmulatorKey(4 + code - SDLK_KP_1);
    switch (code) {
        case SDLK_F1: return keyIdHard1;
        case SDLK_F2: return keyIdHard2;
        case SDLK_F3: return deviceEmulatorKey(0);
        case SDLK_F4: return deviceEmulatorKey(1);
        case SDLK_F5: return deviceEmulatorKey(2);
        case SDLK_F6: return deviceEmulatorKey(3);
        case SDLK_UP: return keyIdUp;
        case SDLK_DOWN: return keyIdDown;
        case SDLK_LEFT: return keyIdLeft;
        case SDLK_RIGHT: return keyIdRight;
        case SDLK_SELECT:
        case SDLK_RETURN:
        case SDLK_KP_ENTER: return keyIdSelect;
        case SDLK_HOME: return keyIdHome;
        case SDLK_BACKSPACE: return smartphone ? keyIdBack : keyInvalid;
        case SDLK_VOLUMEUP:
        case SDLK_PAGEUP: return smartphone ? keyIdVolumeUp : keyInvalid;
        case SDLK_VOLUMEDOWN:
        case SDLK_PAGEDOWN: return smartphone ? keyIdVolumeDown : keyInvalid;
        case SDLK_ESCAPE: return keyIdPower;
        case SDLK_0:
        case SDLK_KP_0: return smartphone ? deviceEmulatorKey(14) : keyInvalid;
        case SDLK_ASTERISK:
        case SDLK_KP_MULTIPLY: return smartphone ? deviceEmulatorKey(13) : keyInvalid;
        case SDLK_HASH: return smartphone ? deviceEmulatorKey(15) : keyInvalid;
        default: return keyInvalid;
    }
}

inline uint8_t typingScan(SDL_Keycode code) {
    constexpr uint8_t letters[] = {
        0x0d, 0x3e, 0x2e, 0x35, 0x3b, 0x3d, 0x45, 0x4d, 0x52, 0x55, 0x44, 0x4c, 0x4e,
        0x46, 0x4b, 0x53, 0x2b, 0x43, 0x2d, 0x3a, 0x4a, 0x36, 0x33, 0x0e, 0x42, 0x0c,
    };
    constexpr uint8_t digits[] = {0x49, 0x31, 0x39, 0x2f, 0x37, 0x3f, 0x47, 0x4f, 0x57, 0x41};
    if (code >= SDLK_a && code <= SDLK_z) return letters[code - SDLK_a];
    if (code >= SDLK_0 && code <= SDLK_9) return digits[code - SDLK_0];
    switch (code) {
        case SDLK_BACKSPACE: return 0x69;
        case SDLK_TAB: return 0x0b;
        case SDLK_SPACE: return 0x6e;
        case SDLK_DELETE: return 0x2a;
        case SDLK_LSHIFT: return 0x12;
        case SDLK_RSHIFT: return 0x62;
        case SDLK_LCTRL:
        case SDLK_RCTRL: return 0x19;
        case SDLK_LALT:
        case SDLK_RALT: return 0x01;
        case SDLK_CAPSLOCK: return 0x2c;
        case SDLK_SEMICOLON: return 0x54;
        case SDLK_EQUALS: return 0x59;
        case SDLK_COMMA: return 0x56;
        case SDLK_MINUS: return 0x51;
        case SDLK_PERIOD: return 0x5e;
        case SDLK_SLASH: return 0x5d;
        case SDLK_BACKQUOTE: return 0x63;
        case SDLK_LEFTBRACKET: return 0x5b;
        case SDLK_BACKSLASH: return 0x0a;
        case SDLK_RIGHTBRACKET: return 0x6b;
        case SDLK_QUOTE: return 0x5c;
        default: return 0;
    }
}

}  // namespace deviceEmulator
