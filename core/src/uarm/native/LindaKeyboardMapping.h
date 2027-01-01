#pragma once

#include <SDL.h>

#include "keys.h"

// The two key ranges follow the 9210 control panels. F11 changes the panel in the event handler.
inline KeyId lindaHostKey(SDL_Scancode scan, bool open) {
    if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_0)
        scan = SDL_Scancode(SDL_SCANCODE_1 + scan - SDL_SCANCODE_KP_1);

    if (!open) {
        const auto phone = [](int index) { return KeyId(keyIdKeyboard + index); };
        if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_9) return phone(8 + scan - SDL_SCANCODE_1);
        switch (scan) {
            case SDL_SCANCODE_F1: return phone(0);
            case SDL_SCANCODE_UP: return phone(1);
            case SDL_SCANCODE_F2:
            case SDL_SCANCODE_BACKSPACE: return phone(2);
            case SDL_SCANCODE_F3:
            case SDL_SCANCODE_HOME: return phone(3);
            case SDL_SCANCODE_DOWN: return phone(4);
            case SDL_SCANCODE_F4:
            case SDL_SCANCODE_END: return phone(5);
            case SDL_SCANCODE_F5: return phone(6);
            case SDL_SCANCODE_F10: return keyIdPower;
            case SDL_SCANCODE_MINUS:
            case SDL_SCANCODE_KP_MULTIPLY: return phone(17);
            case SDL_SCANCODE_0: return phone(18);
            case SDL_SCANCODE_EQUALS:
            case SDL_SCANCODE_KP_DIVIDE:
            case SDL_SCANCODE_NONUSHASH: return phone(19);
            default: return keyInvalid;
        }
    }

    const auto keyboard = [](int index) { return KeyId(keyIdGeofoxKeyboard + index); };
    if (scan >= SDL_SCANCODE_F1 && scan <= SDL_SCANCODE_F8) return keyboard(scan - SDL_SCANCODE_F1);
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0) return keyboard(9 + scan - SDL_SCANCODE_1);
    if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) {
        static constexpr int letters[] = {33, 48, 46, 35, 23, 36, 37, 38, 28, 39, 40, 41, 50,
                                          49, 29, 30, 21, 24, 34, 25, 27, 47, 22, 45, 26, 44};
        return keyboard(letters[scan - SDL_SCANCODE_A]);
    }
    switch (scan) {
        case SDL_SCANCODE_ESCAPE: return keyboard(8);
        case SDL_SCANCODE_BACKSPACE: return keyboard(19);
        case SDL_SCANCODE_TAB: return keyboard(20);
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return keyboard(31);
        case SDL_SCANCODE_CAPSLOCK: return keyboard(32);
        case SDL_SCANCODE_SEMICOLON: return keyboard(42);
        case SDL_SCANCODE_LSHIFT:
        case SDL_SCANCODE_RSHIFT: return keyboard(43);
        case SDL_SCANCODE_COMMA: return keyboard(51);
        case SDL_SCANCODE_PERIOD: return keyboard(52);
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL: return keyboard(53);
        case SDL_SCANCODE_RALT: return keyboard(54);
        case SDL_SCANCODE_F9:
        case SDL_SCANCODE_HELP: return keyboard(55);
        case SDL_SCANCODE_SLASH:
        case SDL_SCANCODE_KP_DIVIDE: return keyboard(56);
        case SDL_SCANCODE_EQUALS:
        case SDL_SCANCODE_KP_PLUS: return keyboard(57);
        case SDL_SCANCODE_SPACE: return keyboard(58);
        case SDL_SCANCODE_LALT:
        case SDL_SCANCODE_APPLICATION: return keyboard(59);
        case SDL_SCANCODE_UP: return keyboard(60);
        case SDL_SCANCODE_LEFT: return keyboard(61);
        case SDL_SCANCODE_RIGHT: return keyboard(62);
        case SDL_SCANCODE_DOWN: return keyboard(63);
        case SDL_SCANCODE_HOME: return keyboard(64);
        case SDL_SCANCODE_PAGEUP: return keyboard(65);
        case SDL_SCANCODE_PAGEDOWN: return keyboard(66);
        case SDL_SCANCODE_END: return keyboard(67);
        default: return keyInvalid;
    }
}
