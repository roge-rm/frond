#ifndef FROND_JORNADA820_BATTERY_H
#define FROND_JORNADA820_BATTERY_H

#include <array>
#include <cstdint>

#include "BatteryPower.h"
#include "soc_SA11x0.h"

class Jornada820Battery {
   public:
    void reset() {
        if (nextByte) packet.fill(0);
        nextByte = 0;
        remainingNs = reportIntervalNs;
    }

    uint64_t nsToEvent(const Sa11x0& soc) const {
        return receivesTelemetry(soc) ? remainingNs : UINT64_MAX;
    }

    void advance(uint64_t ns, Sa11x0& soc, const BatteryPower& power) {
        if (!receivesTelemetry(soc)) {
            reset();
            return;
        }
        while (receivesTelemetry(soc) && ns >= remainingNs) {
            ns -= remainingNs;
            if (!nextByte) {
                packet.fill(0);
                packet.front() = 0xe0;
                packet[2] = uint8_t(power.Percent());
                packet[12] = power.ChargeInProgress() ? 4 : 0;
                packet.back() = 0xe1;
            }
            if (!soc.uartRxRoom(port)) {
                reset();
                return;
            }
            soc.receive(port, packet[nextByte++]);
            if (nextByte == packet.size()) reset();
            else remainingNs = serialByteNs;
        }
        if (receivesTelemetry(soc)) remainingNs -= ns;
    }

    template <class A> void state(A& a) {
        a.Do8(nextByte).Do64(remainingNs).DoBuffer(packet.data(), packet.size());
        a.Require(nextByte < packet.size() && remainingNs && remainingNs <= reportIntervalNs &&
                  (!nextByte || (remainingNs <= serialByteNs && packet.front() == 0xe0 && packet.back() == 0xe1)),
                  "Jornada battery telemetry");
    }

   private:
    static constexpr unsigned port = 1, baud = 1200;
    static constexpr uint64_t serialByteNs = (11 * 1'000'000'000ull + baud - 1) / baud;
    static constexpr uint64_t reportIntervalNs = 1'000'000'000; // Approximate pack report interval.

    bool receivesTelemetry(const Sa11x0& soc) const {
        // Wait for the OS receiver before starting a packet. It masks the interrupt while reading.
        if (!nextByte && !soc.uartRxInterruptEnabled(port)) return false;
        // The stock firmware uses UART1 with 8 data bits, no parity and two stop bits.
        return soc.uartRxEnabled(port) && soc.uartBaud(port) == baud && (soc.uartFormat(port) & 0x0d) == 0x0c;
    }

    std::array<uint8_t, 14> packet{};
    uint64_t remainingNs = reportIntervalNs;
    uint8_t nextByte = 0;
};

#endif
