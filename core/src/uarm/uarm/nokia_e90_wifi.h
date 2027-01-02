#ifndef FROND_NOKIA_E90_WIFI_H
#define FROND_NOKIA_E90_WIFI_H

#include "omap1710_wifi.h"
#include "omap2420_mcspi.h"
#include "omap2420_peripherals.h"
#include "soc_OMAP2420.h"

struct Omap2420SnapshotCodec;

class NokiaE90Wifi {
   public:
    static constexpr uint32_t base = 0x4809a000, aperture = 0x100;

    NokiaE90Wifi() {
        spi.attach(0, {this,
                       [](void* context, bool selected) {
                           auto& self = *static_cast<NokiaE90Wifi*>(context);
                           self.selected = selected;
                           self.updateRadio();
                       },
                       [](void* context, uint32_t word, unsigned bits, bool) -> uint32_t {
                           auto& self = *static_cast<NokiaE90Wifi*>(context);
                           return bits == 16 ? self.radio.transfer(word) : 0;
                       }});
    }

    NokiaE90Wifi(const NokiaE90Wifi&) = delete;
    NokiaE90Wifi& operator=(const NokiaE90Wifi&) = delete;

    bool access(uint32_t address, unsigned size, bool write, uint32_t& value) {
        return address - base < aperture && spi.access(address - base, size, write, value);
    }

    bool irq() const { return spi.irq(); }

    uint64_t deadline() const {
        const uint64_t event = radio.deadlineNs();
        if (event == UINT64_MAX) return powerReady;
        return std::min(powerReady, omap2420::scaleCeil(event, 1000000000, Omap2420::cpuHz));
    }

    void update(std::array<omap2420::Gpio, 4>& gpio, uint64_t now) {
        nowNs = omap2420::scale(now, Omap2420::cpuHz, 1000000000);
        const uint32_t powerBit = 1u << 31;
        const bool power = (gpio[0].output & ~gpio[0].oe & powerBit) != 0;
        if (!power) {
            powerReady = UINT64_MAX;
            settled = false;
        } else if (!settled && powerReady == UINT64_MAX) {
            powerReady = now + Omap2420::cpuHz / 1000 * 240;
        } else if (!settled && now >= powerReady) {
            powerReady = UINT64_MAX;
            settled = true;
        }

        // Assume GPIO91 drives active-low select when configured as an output.
        manualSelect = !(gpio[2].oe & (1u << (91 - 64)));
        selectLow = !gpio[2].out(91 - 64);
        updateRadio();
        if (nowNs >= radio.deadlineNs()) radio.tick(nowNs);
        gpio[2].set(87 - 64, !radio.irq());
    }

   private:
    friend struct Omap2420SnapshotCodec;
    void updateRadio() { radio.setPins(settled, manualSelect ? selectLow : selected, nowNs); }

    omap2420::McSpi spi{2};
    Cx3110x radio{true};
    uint64_t powerReady = UINT64_MAX, nowNs = 0;
    bool settled = false, selected = false, manualSelect = false, selectLow = false;
};

#endif
