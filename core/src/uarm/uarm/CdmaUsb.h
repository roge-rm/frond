#pragma once

#include "pxa270_OHCI.h"
#include "radio/CdmaModem.h"

#include <algorithm>
#include <array>
#include <functional>
#include <utility>

// The Palm USB radio driver opens two byte streams. USR0 carries the framed
// control protocol and USR1 carries dial commands and PPP.
class CdmaUsb final : public Pxa270Ohci::Device {
   public:
    CdmaUsb(frondRadio::CdmaModem& modem, std::function<uint64_t()> now)
        : modem(modem), now(std::move(now)) {}

    void Reset() override { bus = {}; }

    int Packet(unsigned address, unsigned endpoint, unsigned pid, uint8_t* data, unsigned length) override {
        if (!modem.Powered() || address != bus.address) return noResponse;
        if (modem.IoPaused()) return nak;
        if (length > 64 || (length && !data)) return stall;
        if (!endpoint) return Control(pid, data, length);
        if (!bus.configuration || endpoint > 2) return stall;
        if (pid == 1) {
            const uint64_t time = now();
            for (unsigned i = 0; i < length; ++i) {
                if (endpoint == 1) modem.Receive(data[i], time);
                else modem.ReceiveData(data[i], time);
            }
            return int(length);
        }
        if (pid != 2) return stall;
        const auto pending = [&] { return endpoint == 1 ? modem.BytesPending() : modem.DataBytesPending(); };
        auto& terminate = bus.terminate[endpoint - 1];
        if (!pending() && !terminate) return nak;
        unsigned n = 0;
        while (n < length && pending())
            data[n++] = uint8_t(endpoint == 1 ? modem.Read() : modem.ReadData());
        // A short packet completes the driver's 4096-byte read.
        terminate = n == 64 && !pending();
        return int(n);
    }

    template <typename Helper>
    bool State(Helper& h) {
        h.Do8(bus.address).Do8(bus.configuration).Do8(bus.nextAddress).Do8(bus.nextConfiguration);
        h.Do8(bus.phase).Do8(bus.size).Do8(bus.offset);
        h.DoBool(bus.terminate[0]).DoBool(bus.terminate[1]);
        h.DoBuffer(bus.reply.data(), bus.reply.size());
        return bus.address < 128 && bus.nextAddress < 128 && bus.configuration <= 1 &&
               bus.nextConfiguration <= 1 && bus.phase <= statusOut && bus.offset <= bus.size &&
               bus.size <= bus.reply.size();
    }

   private:
    frondRadio::CdmaModem& modem;
    std::function<uint64_t()> now;
    enum : uint8_t { idle, dataIn, statusIn, statusOut };
    struct Bus {
        uint8_t address = 0, configuration = 0, nextAddress = 0, nextConfiguration = 0;
        uint8_t phase = idle, size = 0, offset = 0;
        bool terminate[2]{};
        std::array<uint8_t, 64> reply{};
    } bus;

    int Setup(const uint8_t* p, unsigned length) {
        static constexpr uint8_t device[] = {
            18, 1, 0x10, 1, 0, 0, 0, 64, 0xc6, 5, 0x97, 0x31, 0, 1, 0, 0, 0, 1,
        };
        static constexpr uint8_t config[] = {
            9, 2, 55, 0, 2, 1, 0, 0x80, 50,
            9, 4, 0, 0, 2, 0xff, 0xff, 0xff, 0,
            7, 5, 0x81, 2, 64, 0, 0, 7, 5, 1, 2, 64, 0, 0,
            9, 4, 1, 0, 2, 0xff, 0xff, 0xff, 0,
            7, 5, 0x82, 2, 64, 0, 0, 7, 5, 2, 2, 64, 0, 0,
        };
        bus.phase = idle;
        if (length != 8) return stall;
        const unsigned value = p[2] | p[3] << 8, index = p[4] | p[5] << 8, want = p[6] | p[7] << 8;
        bus.nextAddress = bus.address;
        bus.nextConfiguration = bus.configuration;
        bus.offset = bus.size = 0;
        auto reply = [&](const uint8_t* src, unsigned size) {
            bus.size = uint8_t(std::min(size, want));
            std::copy_n(src, bus.size, bus.reply.begin());
            bus.phase = dataIn;
            return 8;
        };
        static constexpr uint8_t zeros[2]{};
        if (p[0] == 0x80 && p[1] == 6 && !index && want) {
            if (value == 0x100) return reply(device, sizeof device);
            if (value == 0x200) return reply(config, sizeof config);
        }
        if (p[0] == 0x80 && p[1] == 8 && !value && !index && want == 1)
            return reply(&bus.configuration, 1);
        if (p[0] == 0x81 && p[1] == 10 && !value && index < 2 && want == 1 && bus.configuration)
            return reply(zeros, 1);
        if (p[0] >= 0x80 && p[0] <= 0x82 && !p[1] && !value && want == 2)
            return reply(zeros, 2);
        if (want) return stall;
        if (!p[0] && p[1] == 5 && !index && value < 128) bus.nextAddress = uint8_t(value);
        else if (!p[0] && p[1] == 9 && !index && value <= 1) bus.nextConfiguration = uint8_t(value);
        else if (!(p[0] == 1 && p[1] == 11 && !value && index < 2 && bus.configuration) &&
                 !(p[0] == 2 && p[1] == 1 && !value && (index & ~0x80u) >= 1 && (index & ~0x80u) <= 2))
            return stall;
        bus.phase = statusIn;
        return 8;
    }

    int Control(unsigned pid, uint8_t* data, unsigned length) {
        if (!pid) return Setup(data, length);
        if (pid == 2 && bus.phase == dataIn) {
            const unsigned n = std::min<unsigned>(length, bus.size - bus.offset);
            std::copy_n(bus.reply.data() + bus.offset, n, data);
            bus.offset += n;
            if (bus.offset == bus.size) bus.phase = statusOut;
            return int(n);
        }
        if (pid == 2 && bus.phase == statusIn && !length) {
            bus.address = bus.nextAddress;
            if (bus.configuration != bus.nextConfiguration) bus.terminate[0] = bus.terminate[1] = false;
            bus.configuration = bus.nextConfiguration;
        } else if (!(pid == 1 && !length && bus.phase == statusOut)) return stall;
        bus.phase = idle;
        return 0;
    }
};
