#pragma once

#include <SDL_scancode.h>

#include "tosa_controls.h"

inline KeyId tosaKeyboardKey(SDL_Scancode scan) {
    using tosa::MatrixKey;
    switch (scan) {
        case SDL_SCANCODE_A: return MatrixKey(2, 0);
        case SDL_SCANCODE_B: return MatrixKey(4, 2);
        case SDL_SCANCODE_C: return MatrixKey(3, 1);
        case SDL_SCANCODE_D: return MatrixKey(2, 1);
        case SDL_SCANCODE_E: return MatrixKey(1, 1);
        case SDL_SCANCODE_F: return MatrixKey(6, 1);
        case SDL_SCANCODE_G: return MatrixKey(2, 2);
        case SDL_SCANCODE_H: return MatrixKey(5, 2);
        case SDL_SCANCODE_I: return MatrixKey(1, 6);
        case SDL_SCANCODE_J: return MatrixKey(3, 3);
        case SDL_SCANCODE_K: return MatrixKey(0, 5);
        case SDL_SCANCODE_L: return MatrixKey(2, 5);
        case SDL_SCANCODE_M: return MatrixKey(5, 3);
        case SDL_SCANCODE_N: return MatrixKey(4, 3);
        case SDL_SCANCODE_O: return MatrixKey(1, 5);
        case SDL_SCANCODE_P: return MatrixKey(0, 7);
        case SDL_SCANCODE_Q: return MatrixKey(1, 0);
        case SDL_SCANCODE_R: return MatrixKey(4, 1);
        case SDL_SCANCODE_S: return MatrixKey(4, 0);
        case SDL_SCANCODE_T: return MatrixKey(1, 2);
        case SDL_SCANCODE_U: return MatrixKey(2, 3);
        case SDL_SCANCODE_V: return MatrixKey(3, 2);
        case SDL_SCANCODE_W: return MatrixKey(0, 1);
        case SDL_SCANCODE_X: return MatrixKey(6, 0);
        case SDL_SCANCODE_Y: return MatrixKey(1, 3);
        case SDL_SCANCODE_Z: return MatrixKey(3, 0);
        case SDL_SCANCODE_TAB: return MatrixKey(5, 0);
        case SDL_SCANCODE_BACKSPACE: return MatrixKey(0, 6);
        case SDL_SCANCODE_SLASH: return MatrixKey(5, 1);
        case SDL_SCANCODE_SPACE: return MatrixKey(6, 2);
        case SDL_SCANCODE_APOSTROPHE: return MatrixKey(6, 3);
        case SDL_SCANCODE_COMMA: return MatrixKey(1, 7);
        case SDL_SCANCODE_PERIOD: return MatrixKey(2, 7);
        case SDL_SCANCODE_RETURN:
        case SDL_SCANCODE_KP_ENTER: return MatrixKey(2, 6);
        case SDL_SCANCODE_LSHIFT: return MatrixKey(3, 8);
        case SDL_SCANCODE_RSHIFT: return MatrixKey(4, 9);
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL: return MatrixKey(4, 6);
        case SDL_SCANCODE_LALT:
        case SDL_SCANCODE_RALT: return MatrixKey(5, 10);
        case SDL_SCANCODE_F5: return MatrixKey(4, 7);
        case SDL_SCANCODE_INSERT: return MatrixKey(3, 7);
        case SDL_SCANCODE_F1: return keyIdHard1;
        case SDL_SCANCODE_F2: return keyIdHard2;
        case SDL_SCANCODE_APPLICATION:
        case SDL_SCANCODE_F3: return keyIdHard3;
        case SDL_SCANCODE_F4: return keyIdHard4;
        case SDL_SCANCODE_HOME: return keyIdHome;
        case SDL_SCANCODE_ESCAPE: return keyIdBack;
        case SDL_SCANCODE_UP: return keyIdUp;
        case SDL_SCANCODE_LEFT: return keyIdLeft;
        case SDL_SCANCODE_DOWN: return keyIdDown;
        case SDL_SCANCODE_RIGHT: return keyIdRight;
        case SDL_SCANCODE_F8: return keyIdVoice;
        case SDL_SCANCODE_F9: return keyIdHotSync;
        case SDL_SCANCODE_F10: return keyIdPower;
        default: return keyInvalid;
    }
}
