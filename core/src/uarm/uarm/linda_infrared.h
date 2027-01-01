#ifndef FROND_LINDA_INFRARED_H
#define FROND_LINDA_INFRARED_H

#include <algorithm>
#include <deque>
#include <functional>

#include "HostUartPort.h"

// Euart2 in serial infrared mode. Time is the board clock in CPU cycles.
class LindaInfrared final : public HostInfraredPort {
   public:
    LindaInfrared(const uint64_t& clocks, std::function<void(unsigned, bool)> signal);
    void pins(uint32_t portB, uint32_t portC);
    uint32_t read(unsigned offset);
    void write(unsigned offset, uint32_t value, uint32_t mask);
    uint64_t nextEvent() const { return std::min(rxAt, txAt); }
    void advance();

    uint64_t Time() override;
    bool SetHooks(const SerialHostHooks* hooks) override;
    bool PowerEnabled() override { return powered; }
    bool ReceiveEnabled() override;
    HostUartMode Mode() override;
    void Kick() override;
    bool HostIoPaused() override { return false; }
    bool Sleeping() override { return false; }
    bool KeyboardAttached() override { return false; }

   private:
    friend class LindaMachine;
    bool enabled() const { return powered && divisor && (control & 1); }
    void update();
    std::reference_wrapper<const uint64_t> clocks;
    std::function<void(unsigned, bool)> interrupt;
    SerialHostHooks peer{};
    std::deque<uint8_t> received;
    uint64_t rxAt = UINT64_MAX, txAt = UINT64_MAX;
    uint32_t divisor = 0, control = 0;
    uint8_t transmit = 0;
    bool powered = false, listening = false;
    bool transmitToPeer = false;
};

#endif
