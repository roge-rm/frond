#ifndef FROND_LINDA_CABLE_UART_H
#define FROND_LINDA_CABLE_UART_H

#include <cstdint>
#include <deque>
#include <functional>

#include "HostUartPort.h"

// Euart1 on the bottom connector. Register offsets are relative to the TI ASIC.
class LindaCableUart final : public HostUartPort {
   public:
    using Interrupt = std::function<void(unsigned, bool)>;
    explicit LindaCableUart(Interrupt signal);
    uint32_t read(unsigned offset);
    void write(unsigned offset, uint32_t value, uint32_t mask);
    void advance(uint64_t clocks);
    uint64_t nextEvent() const;
    uint32_t portBInputs(uint32_t value) const;

    bool Attach(Read read, Write write, Active active, Detached detached, void* context) override;
    void Detach() override;
    bool SetInputs(uint8_t asserted) override;
    bool WantsInput() const override;
    bool ReceiverEnabled() const override;
    uint32_t DisableCount() const override;
    void Kick() override;
    HostUartMode Mode() const override;

   private:
    friend class LindaMachine;
    uint64_t characterClocks() const;
    void armReceive(uint64_t from);

    Interrupt interrupt;
    Read readPeer = nullptr;
    Write writePeer = nullptr;
    Active peerPending = nullptr;
    Detached detachedPeer = nullptr;
    void* peer = nullptr;
    std::deque<uint8_t> receive;
    uint32_t divisor = 0, control = 0, trigger = 0, modem = 0, disabled = 0;
    bool transmitToPeer = false;
    uint8_t inputs = 0, transmit = 0;
    uint64_t clocks = 0, rxAt = UINT64_MAX, txAt = UINT64_MAX;
};

#endif
