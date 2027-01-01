#ifndef FROND_LINDA_COVER_IO_H
#define FROND_LINDA_COVER_IO_H

#include <array>
#include <cstdint>

#include "keys.h"
#include "linda_cmt.h"

namespace lindaCover {

using Ram = std::array<uint8_t, LindaCmt::coverWidth * LindaCmt::coverHeight / 8>;

constexpr unsigned lidClosedIrq = 9;
constexpr unsigned lidOpenIrq = 10;
constexpr uint32_t lidClosedInput = 1u << 9;

struct Cell {
    uint8_t column;
    uint8_t row;
};

inline bool matrixCell(KeyId key, Cell& cell) {
    // Same host key order as the cover controls, with matrix columns and rows from the stock scanner.
    constexpr std::array<Cell, 20> cells = {{
        {0, 0}, {0, 1}, {0, 2}, {1, 0}, {1, 1}, {1, 2}, {2, 3}, {2, 4},
        {2, 0}, {2, 1}, {2, 2}, {3, 0}, {3, 1}, {3, 2}, {4, 0}, {4, 1}, {4, 2},
        {3, 4}, {4, 3}, {3, 3},
    }};
    const auto index = key == keyIdPower ? 7 : int(key) - int(keyIdKeyboard);
    if (index < 0 || unsigned(index) >= cells.size() ||
        (index == 7 && key != keyIdPower))
        return false;
    cell = cells[index];
    return true;
}

class Lid {
   public:
    bool isClosed() const { return closed; }

    uint32_t input() const { return closed ? lidClosedInput : 0; }

    template <typename Interrupt>
    void setClosed(bool value, Interrupt&& interrupt) {
        if (closed == value) return;
        closed = value;
        interrupt(lidClosedIrq, closed);
        interrupt(lidOpenIrq, !closed);
    }

   private:
    bool closed = false;
};

}  // namespace lindaCover

#endif
