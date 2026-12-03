#ifndef FROND_GEOFOX_POINTER_H
#define FROND_GEOFOX_POINTER_H

#include <algorithm>
#include <cstdint>
#include <deque>

class GeofoxPointer {
   public:
    void moveTo(int x, int y) {
        target.x = std::clamp(x, 0, 639);
        target.y = std::clamp(y, 0, 319);
    }

    // A touchpad stroke: the guest cursor moves by dx, dy screen pixels, kept on the screen as Exyin does.
    void moveBy(int dx, int dy) { moveTo(target.x + dx, target.y + dy); }

    bool menuDown() const { return target.status & 2; }
    void setTouch(bool down) { setButton(1, down); }
    void setMenu(bool down) { setButton(2, down); }

    bool hasPacket() const {
        return secondWord || !buttons.empty() || sent.x != target.x || sent.y != target.y;
    }

    template <class A> void state(A& a) {
        auto sample = [&](Sample& s) {
            uint16_t x = s.x, y = s.y;
            a.Do16(x).Do16(y).Do8(s.status);
            a.Require(x < 640 && y < 320 && s.status < 4, "Geofox pointer sample");
            s.x = x;
            s.y = y;
        };
        sample(target);
        sample(sent);
        uint8_t count = buttons.size();
        a.Do8(count);
        a.Require(count <= maxEdges, "Geofox pointer queue");
        if (count > maxEdges) return;
        buttons.resize(count);
        for (auto& s : buttons) sample(s);
        a.Do16(yWord).DoBool(secondWord);
        a.Require((yWord & 0xff) == 0, "Geofox pointer packet");
    }

    uint16_t transfer() {
        if (secondWord) {
            secondWord = false;
            return yWord;
        }

        const auto& next = buttons.empty() ? target : buttons.front();
        const int dx = std::clamp(next.x - sent.x, -127, 127);
        const int dy = std::clamp(sent.y - next.y, -127, 127);
        sent.x += dx;
        sent.y -= dy;
        if (sent.x == next.x && sent.y == next.y) {
            sent.status = next.status;
            if (!buttons.empty()) buttons.pop_front();
        }

        // Exyin adds X to the cursor and subtracts Y.
        const uint8_t flags = sent.status | (dx < 0 ? 0x10 : 0) | (dy < 0 ? 0x20 : 0);
        yWord = uint16_t(uint8_t(dy)) << 8;
        secondWord = true;
        return (uint16_t(flags) << 8) | uint8_t(dx);
    }

   private:
    struct Sample {
        int x = 320, y = 160;
        uint8_t status = 0;
    };

    static constexpr unsigned maxEdges = 16;
    Sample target, sent;
    std::deque<Sample> buttons;
    uint16_t yWord = 0;
    bool secondWord = false;

    void setButton(uint8_t mask, bool down) {
        const uint8_t status = down ? target.status | mask : target.status & ~mask;
        if (target.status == status) return;
        target.status = status;
        // Keep short clicks between guest polls and bound the queued input.
        if (buttons.size() == maxEdges) buttons.pop_back();
        buttons.push_back(target);
    }
};

#endif
