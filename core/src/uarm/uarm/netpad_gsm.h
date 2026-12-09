#pragma once

#include <cstdio>
#include <memory>
#include <utility>

#include "hplx_pc_uart.h"
#include "net/SlirpIp.h"
#include "radio/GsmModem.h"
#include "soc_SA11x0.h"

class NetPadGsm {
public:
    NetPadGsm(void* clock, uint64_t (*time)(void*), std::unique_ptr<frondNet::SlirpIp> network)
        : clock(clock), time(time), uart(clock, time),
          modem(std::move(network), {}, frondRadio::GsmModem::Protocol::netPad) {}

    bool ready() const { return powered && !heldReset && !(option & 0x80); }
    bool connected() const { return modem.PacketDataConnected(); }
    uint64_t nextEvent() const { return ioEnabled() ? pollAt : UINT64_MAX; }

    bool takeInterruptEdge() {
        const bool asserted = ioEnabled() && uart.Irq();
        const bool previous = std::exchange(interrupt, asserted);
        return asserted && !previous;
    }

    void setPins(bool power, bool reset) {
        if (powered == power && heldReset == reset) return;
        powered = power;
        heldReset = reset;
        option = 0;
        resetUart();
    }

    bool service(uint64_t now) {
        pollAt = now + 100'000;
        modem.Service(now);
        uart.Poll();
        return uart.Irq();
    }

    void restoreLinks() { modem.RestoreLinks(); }

    void access(Sa11x0::CardSpace space, uint32_t offset, unsigned size, bool write, uint32_t& value) {
        if (!write) value = UINT32_MAX;
        for (unsigned lane = 0; lane < size; ++lane) {
            const uint32_t address = offset + lane;
            uint8_t byte = uint8_t(value >> (8 * lane));
            if (space == Sa11x0::CardSpace::attribute && powered && !heldReset) {
                if (address == cor) {
                    if (write) {
                        const bool changed = (option ^ byte) & 0x80;
                        option = byte;
                        if (changed) resetUart();
                    } else byte = option;
                } else if (!write && ready() && !(address & 1) && address / 2 < sizeof(cis)) {
                    byte = cis[address / 2];
                }
            } else if (space == Sa11x0::CardSpace::io && ioEnabled()) {
                const unsigned reg = address & 0x0f;
                if (reg < 8) {
                    if (write) uart.WriteRegister(reg, byte);
                    else byte = uart.ReadRegister(reg);
                }
            }
            if (!write) value = (value & ~(0xffu << (8 * lane))) | (uint32_t(byte) << (8 * lane));
        }
    }

    template <class A> void state(A& a) {
        a.DoBool(powered).DoBool(heldReset).DoBool(interrupt).Do8(option).Do64(pollAt);
        uart.SaveLoad(a, true);
        a.Require(modem.State(a) && modem.Powered() == ready(), "netPad GSM radio state");
        if constexpr (A::loading) {
            if (a.ok() && ready()) bindUart(false);
        }
    }

private:
    bool ioEnabled() const { return ready() && ((option & 0x3e) == 0x30); }
    uint64_t now() const { return time(clock); }

    void resetUart() {
        interrupt = false;
        pollAt = 0;
        uart.Reset();
        modem.SetPower(false, now());
        if (ready()) {
            bindUart();
            modem.SetPower(true, now());
        }
    }

    void bindUart(bool setInputs = true) {
        uart.Attach(
            [](void* context) {
                const int byte = static_cast<NetPadGsm*>(context)->modem.Read();
                return byte < 0 ? hostUartNone : uint_fast16_t(byte);
            },
            [](uint_fast16_t byte, void* context) {
                auto& card = *static_cast<NetPadGsm*>(context);
                card.modem.Receive(uint8_t(byte), card.now());
            },
            [](void* context) { return static_cast<NetPadGsm*>(context)->modem.Pending(); },
            nullptr, this);
        if (setInputs) uart.SetInputs(hostUartCts | hostUartDsr | hostUartDcd);
    }

    // The GlobeTrotter serial function decodes four I/O address bits.
    static constexpr uint32_t cor = 0x0400;
    static constexpr uint8_t cis[] = {
        0x01, 3, 0, 0, 0xff, 0x1c, 4, 2, 0, 0, 0xff,
        0x15, 0x13, 4, 1, 'E', '&', 'E', 0, 'E', 'E', '8', '2', '8', 0, '0', '0', '1', 0, 'A', 0, 0xff,
        0x20, 4, 0x13, 0, 0, 0, 0x21, 2, 2, 0,
        0x22, 4, 0, 2, 0, 0x18,
        0x22, 9, 5, 0x1f, 0x0f, 0, 3, 0, 0, 3, 0,
        0x22, 0x0d, 2, 6, 0, 0x2e, 4, 3, 3, 0x0f, 7, 0, 1, 0xb5, 0xff,
        0x1a, 5, 1, 0x31, 0, 4, 1,
        0x1b, 0x0a, 0xf0, 1, 0x19, 1, 0xb5, 0x1e, 0x24, 0x30, 0xff, 0xff,
        0x1b, 9, 0xf1, 1, 0x19, 1, 0x55, 0x24, 0x30, 0xff, 0xff,
        0x14, 0, 0xff,
    };
    void* clock;
    uint64_t (*time)(void*);
    HpLx::PcUart uart;
    frondRadio::GsmModem modem;
    bool powered = false, heldReset = false, interrupt = false;
    uint8_t option = 0;
    uint64_t pollAt = 0;
};
