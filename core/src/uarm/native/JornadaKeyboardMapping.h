#ifndef FROND_JORNADA_KEYBOARD_MAPPING_H
#define FROND_JORNADA_KEYBOARD_MAPPING_H

#include <SDL_scancode.h>

#include "DeviceControls.h"

inline bool jornada720Keyboard(DeviceType5 type) {
    return type == deviceTypeHpJornada720 || type == deviceTypeHpJornada728;
}

// Stock TSCkbdr and keybddr matrices. Each row lists 720/728, then 820.
inline unsigned jornadaScanCode(SDL_Scancode key, bool is820) {
    constexpr uint8_t letters[][26] = {
        {0x31,0x45,0x43,0x33,0x23,0x34,0x35,0x36,0x28,0x37,0x38,0x39,0x47,
         0x46,0x29,0x2a,0x21,0x24,0x32,0x25,0x27,0x44,0x22,0x42,0x26,0x41},
        {0x04,0x25,0x15,0x14,0x13,0x1c,0x24,0x2c,0x3b,0x34,0x3c,0x44,0x35,
         0x2d,0x43,0x4b,0x03,0x1b,0x0c,0x23,0x33,0x1d,0x0b,0x0d,0x2b,0x05},
    };
    constexpr uint8_t digits820[] = {0x02,0x0a,0x12,0x1a,0x22,0x2a,0x32,0x3a,0x42,0x4a};
    if (key >= SDL_SCANCODE_A && key <= SDL_SCANCODE_Z) return letters[is820][key - SDL_SCANCODE_A];
    if (key >= SDL_SCANCODE_1 && key <= SDL_SCANCODE_0)
        return is820 ? digits820[key - SDL_SCANCODE_1] : 0x11 + key - SDL_SCANCODE_1;
    if (key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F11)
        return is820 ? 1 + 8 * (key - SDL_SCANCODE_F1) : 2 + key - SDL_SCANCODE_F1;
    switch (key) {
        case SDL_SCANCODE_ESCAPE: return is820 ? 0x60 : 0x01;
        case SDL_SCANCODE_TAB: return is820 ? 0x06 : 0x51;
        case SDL_SCANCODE_BACKSPACE: return is820 ? 0x54 : 0x2c;
        case SDL_SCANCODE_RETURN: case SDL_SCANCODE_KP_ENTER: return is820 ? 0x4e : 0x4c;
        case SDL_SCANCODE_UP: return is820 ? 0x47 : 0x5a;
        case SDL_SCANCODE_DOWN: return is820 ? 0x48 : 0x6a;
        case SDL_SCANCODE_LEFT: return is820 ? 0x4f : 0x69;
        case SDL_SCANCODE_RIGHT: return is820 ? 0x50 : 0x6b;
        case SDL_SCANCODE_LSHIFT: return is820 ? 0x0e : 0x53;
        case SDL_SCANCODE_RSHIFT: return is820 ? 0x56 : 0x5c;
        case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return is820 ? 0x68 : 0x72;
        case SDL_SCANCODE_LALT: return is820 ? 0x17 : 0x65;
        case SDL_SCANCODE_RALT: return is820 ? 0x30 : 0x66;
        case SDL_SCANCODE_LGUI: case SDL_SCANCODE_RGUI: return is820 ? 0x18 : 0x71;
        case SDL_SCANCODE_SPACE: return is820 ? 0x28 : 0x74;
        case SDL_SCANCODE_DELETE: return is820 ? 0x38 : 0x79;
        case SDL_SCANCODE_MINUS: return is820 ? 0x52 : 0x1b;
        case SDL_SCANCODE_GRAVE: return is820 ? 0x1f : 0;
        case SDL_SCANCODE_EQUALS: return is820 ? 0x53 : 0x1c;
        case SDL_SCANCODE_BACKSLASH: return is820 ? 0x55 : 0x2b;
        case SDL_SCANCODE_LEFTBRACKET: return is820 ? 0x4c : 0;
        case SDL_SCANCODE_RIGHTBRACKET: return is820 ? 0x4d : 0;
        case SDL_SCANCODE_SEMICOLON: return is820 ? 0x3d : 0x3a;
        case SDL_SCANCODE_APOSTROPHE: return is820 ? 0x45 : 0x4b;
        case SDL_SCANCODE_COMMA: return is820 ? 0x36 : 0x48;
        case SDL_SCANCODE_PERIOD: return is820 ? 0x3e : 0x49;
        case SDL_SCANCODE_SLASH: return is820 ? 0x46 : 0x78;
        case SDL_SCANCODE_VOLUMEUP: return is820 ? 0 : 0x0d;
        case SDL_SCANCODE_VOLUMEDOWN: return is820 ? 0 : 0x0e;
        case SDL_SCANCODE_AUDIOPLAY: return is820 ? 0 : 0x0f;
        case SDL_SCANCODE_POWER: return is820 ? 0x70 : 0x7f;
        default: return 0;
    }
}

inline constexpr uint8_t jornada720DeckScans[] = {
    0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x7f,
    0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1a,0x1b,0x1c,0x2c,0,
    0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2a,0x2b,0x4c,0x51,
    0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3a,0x4b,
    0x53,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x48,0x49,0x5a,0x5c,
    0x72,0x71,0x65,0x66,0x74,0x78,0x79,0x69,0x6a,0x6b,
};
static_assert(std::size(jornada720DeckScans) == jornada720KeyCount);

inline unsigned jornadaScanForKey(KeyId key, bool is820) {
    if (key == keyIdPower) return is820 ? 0x70 : 0x7f;
    const unsigned index = unsigned(key) - unsigned(keyIdGeofoxKeyboard);
    if (!is820 && index < jornada720KeyCount) return jornada720DeckScans[index];
    if (!is820 && index >= jornada720KeyCount && index < jornada720KeyCount + 3)
        return 0x0d + index - jornada720KeyCount;
    return is820 && index < 0x80 ? index : 0;
}

inline KeyId jornadaHostKey(SDL_Scancode key, bool is820) {
    const unsigned scan = jornadaScanCode(key, is820);
    if (!scan) return keyInvalid;
    if (is820) return jornada820Key(scan);
    for (unsigned index = 0; index < std::size(jornada720DeckScans); ++index)
        if (jornada720DeckScans[index] == scan) return jornada720Key(index);
    return scan >= 0x0d && scan <= 0x0f ? jornada720Key(jornada720KeyCount + scan - 0x0d) : keyInvalid;
}

#endif
