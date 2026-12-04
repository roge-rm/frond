#pragma once

#include <string_view>

#include "keys.h"

struct WorkaboutKey {
    KeyId key = keyInvalid;
    bool shift = false;
};

inline WorkaboutKey workaboutCharacter(char ch, DeviceType5 type, bool laser = false) {
    constexpr struct { char ch; unsigned column, row; } keys[] = {
        {'s', 0, 0}, {'u', 0, 1}, {'q', 0, 2}, {'a', 0, 3}, {'/', 0, 4}, {'6', 0, 5},
        {'t', 1, 0}, {'v', 1, 1}, {'r', 1, 2}, {'b', 1, 3}, {'\n', 1, 4}, {'-', 1, 5},
        {'w', 2, 1}, {'g', 2, 2}, {'c', 2, 3}, {'1', 2, 4}, {'7', 2, 5}, {'\b', 2, 6},
        {'x', 3, 1}, {'h', 3, 2}, {'d', 3, 3}, {'2', 3, 4}, {'8', 3, 5}, {'\t', 3, 6},
        {'y', 4, 0}, {'m', 4, 1}, {'i', 4, 2}, {'e', 4, 3}, {'3', 4, 4}, {'9', 4, 5},
        {'z', 5, 0}, {'n', 5, 1}, {'j', 5, 2}, {'f', 5, 3}, {'+', 5, 4}, {'*', 5, 5},
        {'o', 6, 1}, {'k', 6, 2}, {'0', 6, 3}, {'4', 6, 4}, {' ', 7, 0}, {'p', 7, 1},
        {'l', 7, 2}, {'.', 7, 3}, {'5', 7, 4},
    };
    constexpr struct { char ch; unsigned column, row; } laserPad[] = {
        {'0',1,5},{'1',6,3},{'2',7,3},{'3',0,4},{'4',2,4},{'5',3,4},
        {'6',4,4},{'7',6,4},{'8',7,4},{'9',0,5},{'-',2,5},{'/',5,5},{'.',5,4},
    };
    bool shift = false;
    if (ch >= 'A' && ch <= 'Z') {
        ch += 'a' - 'A';
        shift = true;
    } else {
        constexpr std::string_view shifted = ";!\"\xA3$%^&()_,?=:";
        constexpr std::string_view plain   = "0123456789-./+*";
        if (laser && (ch == '_' || ch == '?' || ch == '=' || ch == ':')) return {};
        if (laser && (ch == '+' || ch == '*')) {
            ch = ch == '+' ? '-' : '/';
            shift = true;
        } else if (const auto index = shifted.find(ch); index != shifted.npos) {
            ch = plain[index];
            shift = true;
        }
    }
    if (laser)
        for (const auto& key : laserPad)
            if (key.ch == ch) return {siboKey(key.column, key.row, type), shift};
    for (const auto& key : keys)
        if (key.ch == ch) return {siboKey(key.column, key.row, type), shift};
    return {};
}
