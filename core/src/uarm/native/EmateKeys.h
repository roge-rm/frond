#ifndef FROND_EMATE_KEYS_H
#define FROND_EMATE_KEYS_H

#include <SDL_scancode.h>

inline int emateKeyCode(SDL_Scancode key) {
    // The eMate's built-in keyboard uses Macintosh codes with a Newton function row.
    constexpr int letters[] = {0x00, 0x0b, 0x08, 0x02, 0x0e, 0x03, 0x05, 0x04, 0x22, 0x26, 0x28, 0x25,
                               0x2e, 0x2d, 0x1f, 0x23, 0x0c, 0x0f, 0x01, 0x11, 0x20, 0x09, 0x0d, 0x07,
                               0x10, 0x06};
    constexpr int numbers[] = {0x12, 0x13, 0x14, 0x15, 0x17, 0x16, 0x1a, 0x1c, 0x19, 0x1d};
    // F1 through F12 follow the keys from Close to Light.
    constexpr int functions[] = {0x35, 0x7a, 0x78, 0x63, 0x76, 0x60, 0x61, 0x62, 0x64, 0x65, 0x6d, 0x67};
    if (key >= SDL_SCANCODE_A && key <= SDL_SCANCODE_Z) return letters[key - SDL_SCANCODE_A];
    if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_0) return numbers[key - SDL_SCANCODE_1];
    if (key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F12) return functions[key - SDL_SCANCODE_F1];
    switch (key) {
        case SDL_SCANCODE_MINUS: return 0x1b;
        case SDL_SCANCODE_EQUALS: return 0x18;
        case SDL_SCANCODE_LEFTBRACKET: return 0x21;
        case SDL_SCANCODE_RIGHTBRACKET: return 0x1e;
        case SDL_SCANCODE_BACKSLASH: return 0x2a;
        case SDL_SCANCODE_SEMICOLON: return 0x29;
        case SDL_SCANCODE_APOSTROPHE: return 0x27;
        case SDL_SCANCODE_GRAVE: return 0x32;
        case SDL_SCANCODE_COMMA: return 0x2b;
        case SDL_SCANCODE_PERIOD: return 0x2f;
        case SDL_SCANCODE_SLASH: return 0x2c;
        case SDL_SCANCODE_RETURN: return 0x24;
        case SDL_SCANCODE_KP_ENTER: return 0x4c;
        case SDL_SCANCODE_TAB: return 0x30;
        case SDL_SCANCODE_SPACE: return 0x31;
        case SDL_SCANCODE_BACKSPACE: return 0x33;
        case SDL_SCANCODE_ESCAPE: return 0x35;
        case SDL_SCANCODE_POWER:
        case SDL_SCANCODE_SLEEP: return 0x7f;
        case SDL_SCANCODE_LGUI:
        case SDL_SCANCODE_RGUI: return 0x37;
        case SDL_SCANCODE_LSHIFT: return 0x38;
        case SDL_SCANCODE_RSHIFT: return 0x3c;
        case SDL_SCANCODE_CAPSLOCK: return 0x39;
        case SDL_SCANCODE_LALT: return 0x3a;
        case SDL_SCANCODE_RALT: return 0x3d;
        case SDL_SCANCODE_LCTRL:
        case SDL_SCANCODE_RCTRL: return 0x3b;
        case SDL_SCANCODE_LEFT: return 0x7b;
        case SDL_SCANCODE_RIGHT: return 0x7c;
        case SDL_SCANCODE_DOWN: return 0x7d;
        case SDL_SCANCODE_UP: return 0x7e;
        default: return -1;
    }
}

inline int emateArtKeyCode(int index) {
    // The deck lists the Newton row first, then each typing row from left to right.
    constexpr SDL_Scancode keys[] = {
        SDL_SCANCODE_F1, SDL_SCANCODE_F2, SDL_SCANCODE_F3, SDL_SCANCODE_F4, SDL_SCANCODE_F5,
        SDL_SCANCODE_F6, SDL_SCANCODE_F7, SDL_SCANCODE_F8, SDL_SCANCODE_F9, SDL_SCANCODE_F10,
        SDL_SCANCODE_F11, SDL_SCANCODE_F12, SDL_SCANCODE_POWER,
        SDL_SCANCODE_1, SDL_SCANCODE_2, SDL_SCANCODE_3, SDL_SCANCODE_4, SDL_SCANCODE_5,
        SDL_SCANCODE_6, SDL_SCANCODE_7, SDL_SCANCODE_8, SDL_SCANCODE_9, SDL_SCANCODE_0,
        SDL_SCANCODE_MINUS, SDL_SCANCODE_EQUALS, SDL_SCANCODE_BACKSPACE,
        SDL_SCANCODE_TAB, SDL_SCANCODE_Q, SDL_SCANCODE_W, SDL_SCANCODE_E, SDL_SCANCODE_R,
        SDL_SCANCODE_T, SDL_SCANCODE_Y, SDL_SCANCODE_U, SDL_SCANCODE_I, SDL_SCANCODE_O, SDL_SCANCODE_P,
        SDL_SCANCODE_LEFTBRACKET, SDL_SCANCODE_RIGHTBRACKET, SDL_SCANCODE_BACKSLASH,
        SDL_SCANCODE_CAPSLOCK, SDL_SCANCODE_A, SDL_SCANCODE_S, SDL_SCANCODE_D, SDL_SCANCODE_F,
        SDL_SCANCODE_G, SDL_SCANCODE_H, SDL_SCANCODE_J, SDL_SCANCODE_K, SDL_SCANCODE_L,
        SDL_SCANCODE_SEMICOLON, SDL_SCANCODE_APOSTROPHE, SDL_SCANCODE_RETURN,
        SDL_SCANCODE_LSHIFT, SDL_SCANCODE_Z, SDL_SCANCODE_X, SDL_SCANCODE_C, SDL_SCANCODE_V,
        SDL_SCANCODE_B, SDL_SCANCODE_N, SDL_SCANCODE_M, SDL_SCANCODE_COMMA, SDL_SCANCODE_PERIOD,
        SDL_SCANCODE_SLASH, SDL_SCANCODE_RSHIFT, SDL_SCANCODE_UP,
        SDL_SCANCODE_LCTRL, SDL_SCANCODE_GRAVE, SDL_SCANCODE_LALT, SDL_SCANCODE_LGUI,
        SDL_SCANCODE_SPACE, SDL_SCANCODE_RGUI, SDL_SCANCODE_RALT, SDL_SCANCODE_KP_ENTER,
        SDL_SCANCODE_LEFT, SDL_SCANCODE_DOWN, SDL_SCANCODE_RIGHT,
    };
    return index >= 0 && index < int(sizeof keys / sizeof keys[0]) ? emateKeyCode(keys[index]) : -1;
}

#endif
