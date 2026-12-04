#pragma once

#include "HostUartPort.h"
#include "sibo_asic9.h"

namespace sibo {

class ThreeLink final : public SerialSlave, public HostUartPort {
public:
    void connect(Asic9& board, unsigned serialChannel = 4);

    static constexpr size_t romBytes = 0x20000;
    void reserveConnector() { reserved = true; }
    void setRom(std::vector<uint8_t> image);
    void setScannerAttached() { scannerAttached = true; }

    void transmit(Frame frame, uint8_t value) override;
    uint8_t receive() override;
    uint64_t serialEvent() const override;
    void advanceSerial(uint64_t now) override;
    void setSerialClock(bool enabled, uint64_t now) override;

    bool Attach(Read read, Write write, Active active, Detached detached, void* context) override;
    void Detach() override;
    bool SetInputs(uint8_t asserted) override;
    bool WantsInput() const override;
    bool WantsScannerInput() const { return scannerHandshake() && WantsInput(); }
    bool ReceiverEnabled() const override { return portMode & 1; }
    uint32_t DisableCount() const override { return disabled; }
    void Kick() override;
    HostUartMode Mode() const override;
    bool ModemSide(uint64_t& nowNs, bool& dtr) const override;
    bool DtrEdges(uint32_t& drops, uint32_t& rises) const override;

private:
    Asic9* asic = nullptr;
    unsigned channel = 4;
    uint8_t peripheralControl = 0;
    uint8_t romCounter = 0, romLatch = 0, romMiddle = 0, romHigh = 0;
    std::vector<uint8_t> rom;
    bool writePortC = false;
    bool counterMode() const { return (portMode & 6) == 0; }
    bool latchMode() const { return (portMode & 6) == 2; }
    bool scannerAttached = false;
    bool scannerHandshake() const {
        return scannerAttached && (portMode & 2) && (peripheralControl & 0x81) == 0x81;
    }
    bool expansion() const { return channel == 2 || channel == 3; }
    Read hostRead = nullptr;
    Write hostWrite = nullptr;
    Active hostActive = nullptr;
    Detached hostDetached = nullptr;
    void* hostContext = nullptr;

    uint8_t command = 0, portMode = 0, uartControl = 0, outputs = 0, inputs = 0;
    uint8_t interruptMask = 0, rxByte = 0, rxError = 0;
    uint16_t divisor = 0xffff;
    uint_fast16_t txByte = hostUartNone, txHolding = hostUartNone, rxShift = hostUartNone;
    uint64_t txAt = 0, rxAt = 0;
    uint32_t disabled = 0, dtrDrops = 0, dtrRises = 0;
    bool reserved = false;
    bool rxFull = false, lineChanged = false, clockEnabled = false;

    void reset();
    void setOutputs(uint8_t value);
    void setPortMode(uint8_t value);
    void clearTransfer();
    void updateInterrupt();
    uint8_t interrupts() const;
    uint8_t dataMask() const;
    uint64_t characterClocks() const;
    void startReceive(uint64_t now);
};

}
