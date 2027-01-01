#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>

#include "HostUartPort.h"

namespace HpLx {

// The 16550-compatible UART on the emulated PC Card modem.
class PcUart final : public HostUartPort {
   public:
    PcUart(void* clock, uint64_t (*time)(void*), bool rxFifoTiming = false)
        : clock(clock), time(time), rxFifoTiming(rxFifoTiming) {}

    bool Attach(Read r, Write w, Active a, Detached d, void* c) override {
        if (peer) return false;
        read = r;
        write = w;
        active = a;
        detached = d;
        peer = c;
        return true;
    }

    void Detach() override {
        read = nullptr;
        write = nullptr;
        active = nullptr;
        detached = nullptr;
        peer = nullptr;
        SetInputs(0);
    }

    void Reset() {
        const auto notify = detached;
        void* const context = peer;
        Detach();
        lcr = ier = mcr = fcr = scratch = msr = 0;
        divisor = 1;
        txIrq = txReady = true;
        rx.clear();
        nextByte = rxActivity = 0;
        ++disables;
        if (notify) notify(context);
    }

    bool SetInputs(uint8_t pins) override {
        hostPins = pins & 0xf0;
        UpdateInputs();
        return true;
    }
    bool ReceiveEmpty() const { return rx.empty(); }
    bool WantsInput() const override { return ReceiverEnabled() && rx.size() < Capacity(); }
    bool ReceiverEnabled() const override { return !(mcr & 0x10); }
    uint32_t DisableCount() const override { return disables; }
    void Kick() override {}
    HostUartMode Mode() const override { return {115200u / std::max(1u, unsigned(divisor)), lcr, ReceiverEnabled(), true}; }
    bool ModemSide(uint64_t& now, bool& dtr) const override {
        now = time(clock);
        dtr = (mcr & 0x11) == 1;
        return true;
    }

    void Poll() {
        if (!read || !WantsInput()) return;
        const uint64_t now = time(clock);
        if (!active || !active(peer)) {
            nextByte = now;
            return;
        }
        const auto spacing = ByteTime();
        if (nextByte < now && now - nextByte > spacing * 16) nextByte = now;
        while (nextByte <= now && WantsInput()) {
            const auto byte = read(peer);
            if (byte == hostUartNone) {
                nextByte = now;
                break;
            }
            rx.push_back(uint8_t(byte));
            if (rxFifoTiming) rxActivity = nextByte;
            nextByte += spacing;
        }
    }

    uint8_t ModemControl() const { return mcr; }
    bool Irq() const { return Interrupt() != 1; }
    void SetTransmitReady(bool ready) {
        if (ready && !txReady) txIrq = true;
        txReady = ready;
    }

    template <class A> void SaveLoad(A& a, bool wireState = false) {
        a.Do16(divisor).Do8(lcr).Do8(ier).Do8(mcr).Do8(fcr).Do8(scratch).DoBool(txIrq);
        uint8_t count = uint8_t(rx.size());
        a.Do8(count);
        a.Require(ier <= 0x0f && mcr <= 0x1f && !(fcr & ~0xc1) && count <= Capacity(), "PC Card UART");
        if constexpr (A::loading) rx.clear();
        for (unsigned i = 0; i < count && i < 16; ++i) {
            uint8_t byte = A::loading ? 0 : rx[i];
            a.Do8(byte);
            if constexpr (A::loading) rx.push_back(byte);
        }
        if (wireState) {
            a.Do8(msr).Do8(hostPins).Do64(nextByte);
            if (rxFifoTiming) a.Do64(rxActivity).DoBool(txReady);
            a.Require(!(hostPins & 0x0f), "PC Card UART modem signals");
        }
    }

    // CF sessions keep the guest's modem status but reconnect the host at a fresh clock.
    template <class A> void ModemStatus(A& a) {
        a.Do8(msr).Do8(hostPins);
        a.Require(!(hostPins & 0x0f), "CF modem signals");
    }

    uint8_t ReadRegister(unsigned reg) {
        if ((lcr & 0x80) && reg < 2) return divisor >> (8 * reg);
        switch (reg) {
            case 0: {
                if (rx.empty()) return 0;
                const auto value = rx.front();
                rx.pop_front();
                if (rxFifoTiming && !rx.empty()) rxActivity = time(clock);
                return value;
            }
            case 1: return ier;
            case 2: {
                const uint8_t status = Interrupt();
                if (status == 2) txIrq = false;
                return status | (fcr & 1 ? 0xc0 : 0);
            }
            case 3: return lcr;
            case 4: return mcr;
            case 5: return (txReady ? 0x60 : 0) | (rx.empty() ? 0 : 1);
            case 6: {
                const auto value = msr;
                msr &= 0xf0;
                return value;
            }
            default: return scratch;
        }
    }

    void WriteRegister(unsigned reg, uint8_t value) {
        if ((lcr & 0x80) && reg < 2) {
            const unsigned shift = 8 * reg;
            divisor = (divisor & ~(0xffu << shift)) | (uint16_t(value) << shift);
            return;
        }
        switch (reg) {
            case 0:
                if (mcr & 0x10) {
                    if (rx.size() < Capacity()) {
                        rx.push_back(value);
                        if (rxFifoTiming) rxActivity = time(clock);
                    }
                } else if (write) {
                    write(value, peer);
                }
                txIrq = true;
                break;
            case 1:
                if (!(ier & 2) && (value & 2)) txIrq = true;
                ier = value & 0x0f;
                break;
            case 2:
                if ((fcr ^ value) & 1 || (value & 2)) rx.clear();
                fcr = value & 0xc1;
                if (value & 4) txIrq = true;
                break;
            case 3: lcr = value; break;
            case 4:
                if (!(mcr & 0x10) && (value & 0x10)) ++disables;
                mcr = value & 0x1f;
                UpdateInputs();
                break;
            case 7: scratch = value; break;
            default: break;
        }
    }

   private:
    void* clock;
    uint64_t (*time)(void*);
    void* peer{};
    Read read{};
    Write write{};
    Active active{};
    Detached detached{};
    std::deque<uint8_t> rx{};
    uint64_t nextByte{};
    uint32_t disables{};
    uint16_t divisor{1};
    uint8_t msr{}, hostPins{}, lcr{}, ier{}, mcr{}, fcr{}, scratch{};
    bool txIrq{true}, txReady{true};
    const bool rxFifoTiming;
    uint64_t rxActivity{};

    uint64_t ByteTime() const {
        const auto bits = 1u + (5 + (lcr & 3)) + (lcr & 4 ? 2 : 1) + (lcr & 8 ? 1 : 0);
        return uint64_t(bits) * 1000000000 / std::max(1u, Mode().baud);
    }

    unsigned Capacity() const { return fcr & 1 ? 16 : 1; }
    uint8_t Interrupt() const {
        if ((ier & 1) && !rx.empty()) {
            if (!rxFifoTiming || !(fcr & 1)) return 4;
            constexpr unsigned threshold[]{1, 4, 8, 14};
            if (rx.size() >= threshold[fcr >> 6]) return 4;
            const auto now = time(clock);
            if (now >= rxActivity && now - rxActivity >= 4 * ByteTime()) return 0x0c;
        }
        if ((ier & 2) && txIrq && txReady) return 2;
        if ((ier & 8) && (msr & 0x0f)) return 0;
        return 1;
    }
    void UpdateInputs() {
        const uint8_t levels = mcr & 0x10
            ? ((mcr & 1) << 5) | ((mcr & 2) << 3) | ((mcr & 4) << 4) | ((mcr & 8) << 4)
            : hostPins;
        const uint8_t changed = ((msr ^ levels) >> 4) & 0x0b;
        const uint8_t ringTrailing = (msr & hostUartRi) && !(levels & hostUartRi) ? 4 : 0;
        msr = levels | (msr & 0x0f) | changed | ringTrailing;
    }
};

}
