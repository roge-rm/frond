#ifndef _KEYBOARD_EVENT_H_
#define _KEYBOARD_EVENT_H_

#include "EmCommon.h"

class KeyboardEvent {
   public:
    KeyboardEvent(uint16 key, uint16 modifiers = 0) : key(key), modifiers(modifiers) {}

    uint16 GetKey() const { return key; }
    uint16 GetModifiers() const { return modifiers; }

   private:
    uint16 key;
    uint16 modifiers;
};

#endif  // _KEYBOARD_EVENT_H_
