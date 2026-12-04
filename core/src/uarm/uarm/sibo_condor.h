#pragma once

#include <deque>
#include <optional>

#include "HostUartPort.h"
#include "sibo_asic9.h"

namespace sibo {

class Condor final : public ExpansionIo, public HostUartPort {
public:
    Condor() : infrared(*this) {}
    void connect(Asic9& chip);
    HostInfraredPort* irPort() { return &infrared; }

    bool Attach(Read read, Write write, Active active, Detached detached, void* context) override;
    void Detach() override;
    bool SetInputs(uint8_t asserted) override;
    bool WantsInput() const override;
    bool ReceiverEnabled() const override;
    uint32_t DisableCount() const override { return disabled; }
    void Kick() override;
    HostUartMode Mode() const override;
    bool ModemSide(uint64_t& nowNs, bool& dtr) const override;
    bool DtrEdges(uint32_t& drops, uint32_t& rises) const override;

private:
    friend class MxUarts;
    void reset(Asic9& chip);
    enum class Route { condor, mxB, mxA };
    Route route = Route::condor;
    void configureMx(bool enabled, bool sir);
    bool mxEnabled = false, mxSir = false;
    bool scannerAttached = false;

    class Infrared final : public HostInfraredPort {
    public:
        explicit Infrared(Condor& chip) : chip(chip) {}
        uint64_t Time() override;
        bool SetHooks(const SerialHostHooks* hooks) override;
        bool PowerEnabled() override;
        bool ReceiveEnabled() override;
        HostUartMode Mode() override;
        void Kick() override { chip.Kick(); }
        bool HostIoPaused() override { return false; }
        bool Sleeping() override { return chip.asic->standbyArmed(); }
        bool KeyboardAttached() override { return false; }
    private:
        Condor& chip;
    };

    uint8_t read(unsigned reg) override;
    void write(unsigned reg, uint8_t value) override;
    uint64_t deadline() const override;
    void advance(uint64_t now) override;
    bool powered() const { return divisor && (route == Route::condor ? (control & 0x40) != 0 : mxEnabled); }
    bool irSelected() const { return route == Route::condor ? (control & 0xc8) == 0xc8 : mxSir; }
    bool loopback() const { return modemControl & 0x10; }
    uint64_t nowNs() const;
    uint64_t characterClocks() const;
    uint8_t interrupts() const;
    uint8_t modemStatus() const;
    uint8_t uartInterrupt() const;
    void updateInterrupt();
    void clearReceive();
    void clearTransmit();
    void enqueueTransmit(uint8_t value);
    void startTransmit(uint64_t now);
    void startReceive(uint64_t now);
    bool dtrAsserted() const;
    void countDtrEdge(bool old);
    HostUartMode mode(bool ir) const;

    Asic9* asic = nullptr;
    Infrared infrared;
    std::optional<SerialHostHooks> irHooks;
    Read hostRead = nullptr;
    Write hostWrite = nullptr;
    Active hostActive = nullptr;
    Detached hostDetached = nullptr;
    void* hostContext = nullptr;
    std::deque<uint8_t> tx, rx;
    uint_fast16_t txShift = hostUartNone, rxShift = hostUartNone;
    uint64_t txAt = 0, rxAt = 0, timeoutAt = 0, pllUntil = 0;
    uint32_t disabled = 0, dtrDrops = 0, dtrRises = 0;
    uint16_t divisor = 0;
    uint8_t control = 0, line = 0, uartMask = 0, scratch = 0;
    uint8_t modemControl = 0, inputs = 0, modemDelta = 0, irqMask = 0;
    uint8_t parallelData = 0, parallelDirection = 0, rxError = 0;
    bool txInterrupt = false, txHoldingEmpty = false, rxTimeout = false;
};

class MxUarts final : public ExpansionIo {
public:
    void connect(Asic9& chip);
    HostUartPort* serialPort(bool portA = false) { return portA ? &infrared : &wired; }
    HostUartPort* scannerPort() {
        wired.scannerAttached = true;
        return &wired;
    }
    HostInfraredPort* irPort() { return infrared.irPort(); }

private:
    uint8_t read(unsigned reg) override;
    void write(unsigned reg, uint8_t value) override;
    uint64_t deadline() const override;
    void advance(uint64_t now) override;
    void configureMx(uint16_t extra, uint8_t mode) override;

    Condor wired, infrared;
};

}
