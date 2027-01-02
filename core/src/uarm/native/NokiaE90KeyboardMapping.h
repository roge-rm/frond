#pragma once

#include <SDL.h>

#include "keys.h"
#include "nokia_e90_keys.h"

// The computer's keyboard on a closed E90, as on the other Communicators: the digits and the number pad are
// its keypad, F1 and F2 the soft keys, F3 or Home Call, F4 or End End. F5 is Applications.
inline KeyId nokiaE90CoverHostKey(SDL_Scancode scan) {
    namespace K = NokiaE90Keys;
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_9) return K::coverKey(K::coverDigit1 + scan - SDL_SCANCODE_1);
    if (scan >= SDL_SCANCODE_KP_1 && scan <= SDL_SCANCODE_KP_9) return K::coverKey(K::coverDigit1 + scan - SDL_SCANCODE_KP_1);
    switch (scan) {
        case SDL_SCANCODE_0:
        case SDL_SCANCODE_KP_0: return K::coverKey(K::coverDigit0);
        case SDL_SCANCODE_KP_MULTIPLY:
        case SDL_SCANCODE_MINUS: return K::coverKey(K::coverStar);
        case SDL_SCANCODE_KP_DIVIDE:
        case SDL_SCANCODE_EQUALS:
        case SDL_SCANCODE_NONUSHASH: return K::coverKey(K::coverHash);
        case SDL_SCANCODE_F1: return K::coverKey(K::coverLeftSoft);
        case SDL_SCANCODE_F2: return K::coverKey(K::coverRightSoft);
        case SDL_SCANCODE_F3:
        case SDL_SCANCODE_HOME: return K::coverKey(K::coverCall);
        case SDL_SCANCODE_F4:
        case SDL_SCANCODE_END:
        case SDL_SCANCODE_ESCAPE: return K::coverKey(K::coverEnd);
        case SDL_SCANCODE_F5:
        case SDL_SCANCODE_APPLICATION: return K::coverKey(K::coverApplications);
        case SDL_SCANCODE_BACKSPACE:
        case SDL_SCANCODE_DELETE: return K::coverKey(K::coverClear);
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return K::coverKey(K::coverSelect);
        case SDL_SCANCODE_UP: return K::coverKey(K::coverUp);
        case SDL_SCANCODE_DOWN: return K::coverKey(K::coverDown);
        case SDL_SCANCODE_LEFT: return K::coverKey(K::coverLeft);
        case SDL_SCANCODE_RIGHT: return K::coverKey(K::coverRight);
        case SDL_SCANCODE_F10: return keyIdPower;
        default: return keyInvalid;
    }
}

// The computer's keyboard on an open one. F1 to F8 are the application keys. Page Up and Page Down are
// the soft keys beside the screen, Home Call and End End. Insert is the middle of the ring.
inline KeyId nokiaE90HostKey(SDL_Scancode scan, bool open) {
    if (!open) return nokiaE90CoverHostKey(scan);
    namespace K = NokiaE90Keys;
    if (scan >= SDL_SCANCODE_A && scan <= SDL_SCANCODE_Z) {
        constexpr uint8_t letters[] = {
            K::letterA, K::letterZ + 4, K::letterZ + 2, K::letterA + 2, K::letterQ + 2, K::letterA + 3, K::letterA + 4,
            K::letterA + 5, K::letterQ + 7, K::letterA + 6, K::letterA + 7, K::letterA + 8, K::letterZ + 6, K::letterZ + 5,
            K::letterQ + 8, K::letterQ + 9, K::letterQ, K::letterQ + 3, K::letterA + 1, K::letterQ + 4, K::letterQ + 6,
            K::letterZ + 3, K::letterQ + 1, K::letterZ + 1, K::letterQ + 5, K::letterZ};
        return K::openKey(letters[scan - SDL_SCANCODE_A]);
    }
    if (scan >= SDL_SCANCODE_1 && scan <= SDL_SCANCODE_0) return K::openKey(K::digit1 + scan - SDL_SCANCODE_1);
    if (scan >= SDL_SCANCODE_F1 && scan <= SDL_SCANCODE_F8) return K::openKey(K::desk + scan - SDL_SCANCODE_F1);
    switch (scan) {
        case SDL_SCANCODE_F10: return keyIdPower;
        case SDL_SCANCODE_F9: return K::openKey(K::light);
        case SDL_SCANCODE_GRAVE: return K::openKey(K::home);
        case SDL_SCANCODE_TAB: return K::openKey(K::tab);
        case SDL_SCANCODE_LSHIFT: return K::openKey(K::leftShift);
        case SDL_SCANCODE_RSHIFT: return K::openKey(K::rightShift);
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL: return K::openKey(K::control);
        case SDL_SCANCODE_LALT: return K::openKey(K::leftCharacter);
        case SDL_SCANCODE_RALT: return K::openKey(K::rightCharacter);
        case SDL_SCANCODE_SPACE: return K::openKey(K::space);
        case SDL_SCANCODE_RETURN: return K::openKey(K::enter);
        case SDL_SCANCODE_BACKSPACE:
        case SDL_SCANCODE_DELETE: return K::openKey(K::backspace);
        case SDL_SCANCODE_UP: return K::openKey(K::up);
        case SDL_SCANCODE_DOWN: return K::openKey(K::down);
        case SDL_SCANCODE_LEFT: return K::openKey(K::left);
        case SDL_SCANCODE_RIGHT: return K::openKey(K::right);
        case SDL_SCANCODE_INSERT:
        case SDL_SCANCODE_KP_ENTER: return K::openKey(K::select);
        case SDL_SCANCODE_HOME: return K::openKey(K::call);
        case SDL_SCANCODE_END:
        case SDL_SCANCODE_ESCAPE: return K::openKey(K::end);
        case SDL_SCANCODE_PAGEUP: return K::openKey(K::leftSoft);
        case SDL_SCANCODE_PAGEDOWN: return K::openKey(K::rightSoft);
        case SDL_SCANCODE_SEMICOLON: return K::openKey(K::semicolon);
        case SDL_SCANCODE_APOSTROPHE: return K::openKey(K::apostrophe);
        case SDL_SCANCODE_COMMA: return K::openKey(K::comma);
        case SDL_SCANCODE_PERIOD: return K::openKey(K::period);
        case SDL_SCANCODE_SLASH: return K::openKey(K::slash);
        case SDL_SCANCODE_BACKSLASH: return K::openKey(K::backslash);
        case SDL_SCANCODE_NONUSHASH: return K::openKey(K::hash);
        case SDL_SCANCODE_LEFTBRACKET: return K::openKey(K::bracket);
        case SDL_SCANCODE_MINUS: return K::openKey(K::minus);
        case SDL_SCANCODE_EQUALS: return K::openKey(K::plus);
        default: return keyInvalid;
    }
}
