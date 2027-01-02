#ifndef FROND_NOKIA_E90_KEYS_H
#define FROND_NOKIA_E90_KEYS_H

#include <cstdint>
#include <iterator>

#include "keys.h"

// The E90's keys. The inner keyboard has a controller of its own, which numbers its keys. The cover's
// keypad and the four keys beside the inner screen are on one matrix.
namespace NokiaE90Keys {
// Positions among the open and the closed phone's keys, in the order the art draws them.
enum Open : uint8_t {
    desk, contacts, messaging, web, notes, calendar, myOwn, applications, light, digit1, digit0 = 18, home,
    letterQ, tab = 30, letterA, semicolon = 40, apostrophe, backspace, leftShift, letterZ, comma = 51, period, slash,
    rightShift, enter, control, leftCharacter, backslash, bracket, space, minus, plus, hash, rightCharacter,
    up, left, select, right, down, call, end, leftSoft, rightSoft, openCount
};
enum Cover : uint8_t {
    coverLeftSoft, coverApplications, coverCall, coverRightSoft, coverClear, coverEnd, coverUp, coverLeft,
    coverSelect, coverRight, coverDown, coverDigit1, coverStar = 20, coverDigit0, coverHash, coverCount
};
constexpr KeyId openKey(unsigned position) { return KeyId(keyIdGeofoxKeyboard + position); }
constexpr KeyId coverKey(unsigned position) { return KeyId(keyIdKeyboard + position); }

// A number of the keyboard controller's, or matrix + row * 5 + column.
constexpr uint8_t matrix = 0x80, matrixColumns = 5, none = 0xff;
constexpr uint8_t at(unsigned row, unsigned column) { return uint8_t(matrix + row * matrixColumns + column); }

constexpr uint8_t openNumbers[openCount] = {
    31, 30, 29, 28, 24, 25, 26, 27, 39,
    38, 37, 36, 32, 33, 34, 35, 86, 82, 83, 47,
    46, 45, 44, 40, 41, 42, 43, 87, 90, 91, 55,
    54, 53, 52, 48, 49, 50, 51, 95, 74, 75, 76, 80, 13,
    62, 61, 60, 56, 57, 58, 59, 92, 77, 78, 10, 88,
    23, 19, 70, 15, 72, 8, 65, 89, 84,
    103, 96, 102, 101, 100,
    at(6, 0), at(6, 1), at(6, 2), at(6, 3)};
constexpr uint8_t coverNumbers[coverCount] = {
    at(0, 3), at(2, 3), at(1, 3), at(4, 1), at(1, 1), at(2, 0), at(0, 1), at(3, 3), at(1, 0), at(0, 2), at(1, 2),
    at(4, 3), at(2, 2), at(2, 1), at(5, 3), at(4, 2), at(3, 0), at(5, 2), at(3, 2), at(3, 1), at(5, 0), at(5, 1), at(4, 0)};

constexpr uint8_t number(KeyId key) {
    if (key >= openKey(0) && key < openKey(openCount)) return openNumbers[key - openKey(0)];
    if (key >= coverKey(0) && key < coverKey(coverCount)) return coverNumbers[key - coverKey(0)];
    return none;
}
}  // namespace NokiaE90Keys

#endif
