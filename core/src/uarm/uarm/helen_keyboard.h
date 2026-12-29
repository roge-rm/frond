#ifndef FROND_HELEN_KEYBOARD_H
#define FROND_HELEN_KEYBOARD_H

#include <array>
#include <cstdint>

// The inner keyboard's microcontroller. Each read gives one byte: a key number in bits 7-1 with bit 0
// set on release. The Series 80 boards also receive lid events here.
struct HelenKeyboard {
    enum class LidSignal { controller, gpio };

    explicit HelenKeyboard(LidSignal signal = LidSignal::controller) : lidSignal(signal) {}

    static constexpr unsigned address = 0x56;
    static constexpr uint8_t lidOpen = 0xe0, lidClosed = 0xe1;
    std::array<uint8_t, 16> bytes{};
    uint8_t head = 0, count = 0;
    bool inReset = false, open = true;

    bool ready() const { return count != 0; }

    void push(uint8_t byte) {
        if (inReset || count == bytes.size()) return;
        bytes[(head + count++) % bytes.size()] = byte;
    }

    uint8_t read() {
        if (!count) return 0xff;
        const uint8_t byte = bytes[head];
        head = (head + 1) % bytes.size();
        --count;
        return byte;
    }

    void setLid(bool nowOpen) {
        if (nowOpen == open) return;
        open = nowOpen;
        if (lidSignal == LidSignal::controller) push(open ? lidOpen : lidClosed);
    }

    // It reports the lid when it starts.
    void setReset(bool on) {
        if (on == inReset) return;
        inReset = on;
        head = count = 0;
        if (!on && lidSignal == LidSignal::controller) push(open ? lidOpen : lidClosed);
    }

    template <typename Helper> void state(Helper& h) {
        h.DoBuffer(bytes.data(), bytes.size());
        h.Do8(head).Do8(count).DoBool(inReset).DoBool(open);
    }
    bool valid() const { return head < bytes.size() && count <= bytes.size(); }

   private:
    const LidSignal lidSignal;
};

#endif
