#ifndef FROND_HELEN_COVER_H
#define FROND_HELEN_COVER_H

#include <algorithm>
#include <array>
#include <cstdint>

// The cover screen of Nokia's Series 80 phones, a 128x128 panel with its own memory. It takes 9-bit
// words, a command with the top bit clear or a parameter with it set.
class HelenCover {
   public:
    static constexpr unsigned width = 128, height = 128;

    void send(unsigned word) {
        const uint8_t byte = uint8_t(word);
        if (word & 0x100) parameter(byte);
        else start(byte);
    }

    // False while the panel sleeps or is off. The picture has a one pixel border around
    // it and the driver starts the border at 1, 1. In partial mode only some rows are lit.
    bool readFrame(uint16_t* rgb565) const {
        if (!awake || !on) return false;
        for (unsigned y = 0; y < height; ++y) {
            if (!lit(y + origin)) {
                rgb565 = std::fill_n(rgb565, width, uint16_t(0));
                continue;
            }
            for (unsigned x = 0; x < width; ++x) {
                const uint16_t pixel = memory[(y + origin) * stride + x + origin];
                *rgb565++ = inverted ? uint16_t(~pixel) : pixel;
            }
        }
        return true;
    }

    // Counts every change to the picture.
    uint32_t revision() const { return changes; }

    // Saves of version 1 don't have the partial rows. The guest sets them at its next clock change.
    static constexpr uint32_t version = 2;
    template <class A> void archive(A& a, uint32_t from = version) {
        a.Do8(command).Do8(count).Do8(format).Do8(held);
        a.Do8(firstColumn).Do8(lastColumn).Do8(firstRow).Do8(lastRow).Do8(column).Do8(row);
        a.DoBool(awake).DoBool(on).DoBool(inverted);
        a.DoBuffer(levels.data(), levels.size());
        a.DoBuffer(reinterpret_cast<uint8_t*>(memory.data()), sizeof(memory));
        if (from >= 2) a.DoBool(partial).Do8(firstLit).Do8(lastLit);
        ++changes;
    }
    bool valid() const { return column < stride && row < stride && lastColumn < stride && lastRow < stride; }

   private:
    static constexpr unsigned stride = 132, origin = 2;

    // The partial rows run on past the last one to the first when they end before they start.
    bool lit(unsigned y) const {
        if (!partial) return true;
        return firstLit <= lastLit ? y >= firstLit && y <= lastLit : y >= firstLit || y <= lastLit;
    }

    void start(uint8_t byte) {
        command = byte;
        count = held = 0;
        switch (byte) {
            case 0x01:
                *this = HelenCover(changes);
                break;
            case 0x10: awake = false; break;
            case 0x11: awake = true; break;
            case 0x12: partial = true; break;
            case 0x13: partial = false; break;
            case 0x20: inverted = false; break;
            case 0x21: inverted = true; break;
            case 0x28: on = false; break;
            case 0x29: on = true; break;
            case 0x2c:
                column = firstColumn;
                row = firstRow;
                return;
            default: return;
        }
        ++changes;
    }

    void parameter(uint8_t byte) {
        const auto place = [&](uint8_t& first, uint8_t& last) {
            if (count < 2) (count ? last : first) = std::min<uint8_t>(byte, stride - 1);
        };
        switch (command) {
            case 0x2a: place(firstColumn, lastColumn); break;
            case 0x2b: place(firstRow, lastRow); break;
            case 0x2c: data(byte); return;
            case 0x30:
                place(firstLit, lastLit);
                ++changes;
                break;
            // 16 levels each for red, green and blue.
            case 0x2d:
                if (count < levels.size()) levels[count] = byte;
                break;
            case 0x3a: format = byte & 7; break;
        }
        if (count < 255) ++count;
    }

    // A pixel takes 8, 12 or 16 bits, the high bits first.
    void data(uint8_t byte) {
        if (format == 5) {
            if (count ^= 1) held = byte;
            else put(uint16_t(held << 8 | byte));
        } else if (format == 3) {
            if (count == 1) put(level(held >> 4, held & 15, byte >> 4));
            if (count == 2) put(level(held & 15, byte >> 4, byte & 15));
            held = byte;
            count = (count + 1) % 3;
        } else {
            put(level(byte >> 5, byte >> 2 & 7, byte & 3));
        }
    }

    uint16_t level(unsigned red, unsigned green, unsigned blue) const {
        return uint16_t((levels[red] & 31) << 11 | (levels[16 + green] & 63) << 5 | (levels[32 + blue] & 31));
    }

    void put(uint16_t pixel) {
        auto& at = memory[row * stride + column];
        if (at != pixel) {
            at = pixel;
            ++changes;
        }
        if (column != lastColumn) {
            column = (column + 1) % stride;
            return;
        }
        column = firstColumn;
        row = row == lastRow ? firstRow : (row + 1) % stride;
    }

    explicit HelenCover(uint32_t changes) : changes(changes) {}

   public:
    HelenCover() = default;

   private:
    uint8_t command = 0, count = 0, format = 3, held = 0;
    uint8_t firstColumn = 0, lastColumn = stride - 1, firstRow = 0, lastRow = stride - 1, column = 0, row = 0;
    bool awake = false, on = false, inverted = false, partial = false;
    uint8_t firstLit = 0, lastLit = stride - 1;
    std::array<uint8_t, 48> levels{};
    std::array<uint16_t, stride * stride> memory{};
    uint32_t changes = 0;
};

#endif
