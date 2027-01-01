#ifndef FROND_NOKIA_E90_COVER_PANEL_H
#define FROND_NOKIA_E90_COVER_PANEL_H

#include <cstdint>

#include "omap2420_display.h"

struct Omap2420SnapshotCodec;

// The E90's 240x320 cover panel, on the second RFBI chip select. The frames themselves go straight to the
// display model, this only answers the commands the driver reads back.
class NokiaE90CoverPanel {
   public:
    // The low byte picks the driver's 2.0 inch 240x320 module. The maker and version bytes are made up.
    static constexpr uint32_t id = 0x450144;

    static uint16_t cycle(void* context, Omap2420Display::RfbiCycle cycle, uint16_t value, unsigned) {
        return static_cast<NokiaE90CoverPanel*>(context)->exchange(cycle, uint8_t(value));
    }

    bool visible() const { return awake && on; }

   private:
    friend struct Omap2420SnapshotCodec;
    uint16_t exchange(Omap2420Display::RfbiCycle cycle, uint8_t value) {
        using Cycle = Omap2420Display::RfbiCycle;
        if (cycle == Cycle::command) {
            command = value;
            index = 0;
            switch (command) {
                case 0x01: awake = on = tearing = false; format = 0x70; gamma = 1; access = 0; break;
                case 0x10: awake = false; break;
                case 0x11: awake = true; break;
                case 0x28: on = false; break;
                case 0x29: on = true; break;
                case 0x34: tearing = false; break;
                case 0x35: tearing = true; break;
            }
            return 0;
        }
        if (cycle != Cycle::read) {
            if (command == 0x26) gamma = value;
            if (command == 0x36) access = value;
            if (command == 0x3a) format = value;
            return 0;
        }
        // One dummy byte, then the answer with its high byte first.
        const unsigned at = index++;
        if (command == 0x04) return at >= 1 && at <= 3 ? (id >> (8 * (3 - at))) & 0xff : 0;
        if (command == 0x09) {
            const uint32_t status = nokiaE90PanelStatus(awake, on, format, gamma, access) | (tearing ? 1u << 9 : 0);
            return at >= 1 && at <= 4 ? (status >> (8 * (4 - at))) & 0xff : 0;
        }
        return 0;
    }

    uint8_t command = 0;
    uint8_t format = 0x70;
    uint8_t gamma = 1;
    uint8_t access = 0;
    unsigned index = 0;
    bool awake = false;
    bool on = false;
    bool tearing = false;
};

#endif
