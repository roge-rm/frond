#pragma once

#include <SDL.h>

#include "helen_keys.h"
#include "keys.h"

// The computer's keyboard on a Series 80 phone. F1 to F8 are the application keys. Home, Page Up,
// Page Down and End are the four buttons beside the screen, from the top. The number pad is the stick.
inline KeyId nokiaS80HostKey(SDL_Scancode scan) {
    namespace K = HelenKeys;
    if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) return nokiaS80Key(K::letters[scan - SDL_SCANCODE_A]);
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_9) return nokiaS80Key(K::digits[scan - SDL_SCANCODE_1 + 1]);
    if (scan >= SDL_SCANCODE_F1 && scan <= SDL_SCANCODE_F8) return nokiaS80Key(K::application + scan - SDL_SCANCODE_F1);
    switch (scan) {
        case SDL_SCANCODE_0: return nokiaS80Key(K::digits[0]);
        case SDL_SCANCODE_HOME: return nokiaS80Key(K::command[0]);
        case SDL_SCANCODE_PAGEUP: return nokiaS80Key(K::command[1]);
        case SDL_SCANCODE_PAGEDOWN: return nokiaS80Key(K::command[2]);
        case SDL_SCANCODE_END: return nokiaS80Key(K::command[3]);
        case SDL_SCANCODE_ESCAPE: return nokiaS80Key(K::escape);
        case SDL_SCANCODE_TAB: return nokiaS80Key(K::tab);
        case SDL_SCANCODE_CAPSLOCK: return nokiaS80Key(K::caps);
        case SDL_SCANCODE_LSHIFT: return nokiaS80Key(K::leftShift);
        case SDL_SCANCODE_RSHIFT: return nokiaS80Key(K::rightShift);
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL: return nokiaS80Key(K::control);
        case SDL_SCANCODE_LALT:
        case SDL_SCANCODE_APPLICATION: return nokiaS80Key(K::menu);
        case SDL_SCANCODE_RALT: return nokiaS80Key(K::character);
        case SDL_SCANCODE_SPACE: return nokiaS80Key(K::space);
        case SDL_SCANCODE_RETURN: return nokiaS80Key(K::enter);
        case SDL_SCANCODE_BACKSPACE: return nokiaS80Key(K::backspace);
        case SDL_SCANCODE_KP_4: return nokiaS80Key(K::stickLeft);
        case SDL_SCANCODE_KP_6: return nokiaS80Key(K::stickRight);
        case SDL_SCANCODE_KP_8: return nokiaS80Key(K::stickUp);
        case SDL_SCANCODE_KP_2: return nokiaS80Key(K::stickDown);
        case SDL_SCANCODE_KP_5:
        case SDL_SCANCODE_KP_ENTER:
        case SDL_SCANCODE_INSERT: return nokiaS80Key(K::select);
        case SDL_SCANCODE_UP: return nokiaS80Key(K::up);
        case SDL_SCANCODE_DOWN: return nokiaS80Key(K::down);
        case SDL_SCANCODE_LEFT: return nokiaS80Key(K::left);
        case SDL_SCANCODE_RIGHT: return nokiaS80Key(K::right);
        case SDL_SCANCODE_APOSTROPHE: return nokiaS80Key(K::apostrophe);
        case SDL_SCANCODE_SEMICOLON: return nokiaS80Key(K::semicolon);
        case SDL_SCANCODE_COMMA: return nokiaS80Key(K::comma);
        case SDL_SCANCODE_PERIOD: return nokiaS80Key(K::period);
        case SDL_SCANCODE_SLASH: return nokiaS80Key(K::slash);
        case SDL_SCANCODE_EQUALS: return nokiaS80Key(K::equals);
        case SDL_SCANCODE_BACKSLASH:
        case SDL_SCANCODE_NONUSHASH: return nokiaS80Key(K::hash);
        default: return keyInvalid;
    }
}
