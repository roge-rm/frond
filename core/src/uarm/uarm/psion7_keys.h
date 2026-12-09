#ifndef FROND_PSION7_KEYS_H
#define FROND_PSION7_KEYS_H

#include <string_view>

namespace psion7Keys {
// Matrix order from ECust. Fn is a physical key. EKeyb applies the guest layout.
inline constexpr std::string_view names[8][8] = {
    {"enter", "right", "tab", "y", "left", "down", "n", "shift"},
    {"delete", "", "-", "=", "0", "p", ";", "right-shift"},
    {"power", "k", "i", "8", "9", "o", "l", "ctrl"},
    {"", ",", "'", "m", "j", "u", "7", "fn"},
    {"space", "r", "4", "5", "t", "g", "b", "\\"},
    {"menu", "f", "v", "c", "d", "e", "3", "/"},
    {"notify", "q", "a", "z", "s", "w", "x", ""},
    {"esc", "1", "2", "6", ".", "up", "h", ""},
};

inline constexpr unsigned powerColumn = 2, powerRow = 0;

inline bool valid(unsigned column, unsigned row) {
    return column < 8 && row < 8 && !names[column][row].empty();
}
}

#endif
