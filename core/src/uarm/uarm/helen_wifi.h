#pragma once

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>

#include "acx100.h"
#include "net/WifiRouter.h"
#include "wifi_access_point.h"

class HelenWifi {
   public:
    static constexpr uint32_t base = 0x08000000, bytes = 0x400;
    static constexpr unsigned irqPin = 1, resetPin = 6, powerPins = (1u << 7) | (1u << 11);

    HelenWifi() {
        chip.airSend = [this](const uint8_t* frame, size_t size, unsigned channel, uint64_t now) {
            ap.stationFrame(frame, size, channel, now);
        };
        chip.airTuned = [this](unsigned channel, uint64_t now) { ap.tuned(channel, now); };
        ap.toStation = [this](const uint8_t* frame, size_t size, unsigned channel, uint64_t now) {
            return chip.airReceive(frame, size, channel, now);
        };
        ap.ethernetOut = [this](const uint8_t* frame, size_t size) {
            if (hostPaused) return;
            if (!router) router = std::make_unique<frondNet::WifiRouter>();
            router->Wireless();
            router->Input(frame, size, clockNs);
            pollAt = clockNs;
        };
        if (const char* trace = std::getenv("FROND_ACX_TRACE"); trace && *trace != '0') {
            traceBus = *trace >= '2';
            chip.trace = [](const auto& line) { std::fprintf(stderr, "9500 ACX100 %s\n", line.c_str()); };
        }
    }

    void setPins(uint16_t high) {
        const bool live = (high & (powerPins | (1u << resetPin))) == (powerPins | (1u << resetPin));
        if (live == enabled) return;
        enabled = live;
        chip.reset();
        ap.reset();
        if (!hostPaused) router.reset();
        else dropOnThaw = true;
        pollAt = UINT64_MAX;
    }

    void pauseHost(bool paused) {
        hostPaused = paused;
        if (!paused && dropOnThaw) {
            router.reset();
            dropOnThaw = false;
        }
    }

    void access(uint32_t offset, unsigned size, bool write, uint32_t& value, uint64_t clocks) {
        clockNs = toNs(clocks);
        if (!enabled) {
            if (!write) value = UINT32_MAX;
        } else if (write) {
            chip.write(offset, size, value, clockNs);
        } else {
            value = chip.read(offset, size, clockNs);
        }
        if (traceBus && (offset & ~3u) != 0x18)
            std::fprintf(stderr, "9500 WLAN %c%u %03x %08x\n", write ? 'W' : 'R', size, offset, value);
    }

    bool irq() const { return enabled && chip.irq(); }

    uint64_t deadline() const {
        if (!enabled) return UINT64_MAX;
        const auto next = std::min({chip.nextEvent(), ap.nextEvent(listening()), hostPaused ? UINT64_MAX : pollAt});
        return next == UINT64_MAX ? next : next / 20 * 3 + (next % 20 * 3 + 19) / 20;
    }

    void tick(uint64_t clocks) {
        clockNs = toNs(clocks);
        chip.advance(clockNs);
        if (router && !hostPaused && clockNs >= pollAt) {
            pollAt = clockNs + 1'000'000;
            router->Poll(clockNs);
            std::vector<uint8_t> frame;
            for (unsigned i = 0; i < 64 && router->Receive(frame); ++i)
                ap.ethernetIn(frame.data(), frame.size(), clockNs);
        }
        ap.advance(clockNs, listening());
    }

    template <class Archive> void state(Archive& a) {
        a.DoBool(enabled);
        if (enabled) {
            chip.state(a);
            ap.state(a);
        }
    }

   private:
    // Three guest clocks in 20 ns on Helen.
    static uint64_t toNs(uint64_t clocks) { return clocks / 3 * 20 + clocks % 3 * 20 / 3; }
    bool listening() const { return chip.listening() == WifiAccessPoint::channelNumber(); }

    Acx100 chip{Acx100::Board::nokia9500};
    WifiAccessPoint ap;
    std::unique_ptr<frondNet::WifiRouter> router;
    uint64_t clockNs = 0, pollAt = UINT64_MAX;
    bool enabled = false, traceBus = false, hostPaused = false, dropOnThaw = false;
};
