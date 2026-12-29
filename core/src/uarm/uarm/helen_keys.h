#ifndef FROND_HELEN_KEYS_H
#define FROND_HELEN_KEYS_H

#include <cstdint>

// Keys on Nokia's Series 80 phones. Below 0x70 they are the inner keyboard controller's numbers, from
// the ROM's scan table.
namespace HelenKeys {
enum Key : uint8_t {
    rightShift = 8, leftShift = 15, menu = 16, control = 23,
    escape = 39, tab = 47, caps = 55, select = 64, stickLeft = 84, stickRight = 85, stickUp = 93, stickDown = 94, down = 65, up = 66, left = 67, right = 68, character = 70,
    space = 72, apostrophe = 73, semicolon = 75, period = 76, comma = 77, backspace = 80, equals = 81,
    enter = 88, hash = 89, slash = 92
};
// The lid's keys are on a matrix of their own, five to a row from here.
constexpr uint8_t matrix = 0x70, matrixEnd = matrix + 25;
constexpr bool inLid(unsigned key) { return key >= matrix && key < matrixEnd; }
// The four buttons beside the screen, from the top.
constexpr uint8_t command[] = {matrix + 3, matrix + 4, matrix + 8, matrix + 9};
// The cover's keypad. Its select key is the middle of the ring.
constexpr uint8_t coverUp = matrix, coverLeftSoft = matrix + 1, coverRightSoft = matrix + 2, coverSelect = matrix + 5,
                  coverCall = matrix + 6, coverEnd = matrix + 7, coverDown = matrix + 10, coverStar = matrix + 14,
                  coverLeft = matrix + 15, coverRight = matrix + 20, coverHash = matrix + 24;
constexpr uint8_t coverDigits[] = {matrix + 19, matrix + 11, matrix + 12, matrix + 13, matrix + 16,
                                   matrix + 17, matrix + 18, matrix + 21, matrix + 22, matrix + 23};
// Desk, Telephone, Messaging, Web, Contacts, Documents, Calendar and My own.
constexpr uint8_t application[] = {31, 29, 28, 25, 27, 30, 26, 24};
constexpr uint8_t digits[] = {83, 38, 37, 36, 32, 33, 34, 35, 86, 82};
constexpr uint8_t letters[] = {54, 57, 60, 52, 44, 48, 49, 50, 87, 51, 95, 74, 59,
                               58, 90, 91, 46, 40, 53, 41, 43, 56, 45, 61, 42, 62};
constexpr unsigned count = 96;

// The key that prints a character by itself, or 0.
constexpr uint8_t printing(char c) {
    if (c >= 'a' && c <= 'z') return letters[c - 'a'];
    if (c >= '0' && c <= '9') return digits[c - '0'];
    switch (c) {
        case ' ': return space;
        case '\'': return apostrophe;
        case ';': return semicolon;
        case '.': return period;
        case ',': return comma;
        case '=': return equals;
        case '#': return hash;
        case '/': return slash;
        default: return 0;
    }
}
}  // namespace HelenKeys

#endif
