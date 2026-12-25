#ifndef FROND_IPAQ210_USB_H
#define FROND_IPAQ210_USB_H

#include <array>
#include <cstdint>

#include "UsbDevicePort.h"

namespace ipaq210Boot {

// The device side of the Synopsys OTG core behind the QuickLogic board's USB aperture.
class QuickLogicUsb {
public:
    void Attach(void (*irqChanged)(void*), void* context);
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* buffer);
    void SetVbus(bool present);
    bool Irq() const;
    UsbDevicePort Port();
    void Reset();

    // These fields occupy their original slots in the board chunk.
    template <typename T> void SaveLoadPower(T& state, bool legacy) {
        uint32_t oldInterruptStatus = 0;
        state.Do32(legacy ? oldInterruptStatus : usbConfig).Do32(hostPort).Do32(clockControl);
    }
    template <typename T> void SaveLoadLegacy(T& state) {
        state.Do32(ahbConfig).Do32(deviceControl);
    }
    template <typename T> void SaveLoadCable(T& state) { state.DoBool(vbus); }
    template <typename T> void SaveLoad(T& state) {
        state.Do32(otgControl).Do32(otgInterrupts).Do32(interrupts).Do32(interruptMask)
            .Do32(deviceConfig).Do32(inMask).Do32(outMask).Do32(epMask).Do32(inEmptyMask)
            .Do32(rxFifoSize).Do32(txFifoSize).Do32(deviceStatus).Do32(frame)
            .Do32(enableCount).Do32(rxStatusHead).Do32(rxStatusCount).Do32(rxRead).Do32(rxCount)
            .DoBool(resetPending).Do8(address).DoBool(addressPending);
        for (auto& value : endpointFifoSizes) state.Do32(value);
        for (auto& value : rxStatuses) state.Do32(value);
        state.DoBuffer(rxData.data(), rxData.size());
        for (auto* endpoints : {&in, &out})
            for (auto& endpoint : *endpoints)
                state.Do32(endpoint.control).Do32(endpoint.interrupts).Do32(endpoint.size)
                    .Do32(endpoint.dma);
        for (auto& fifo : tx)
            state.Do32(fifo.count).DoBuffer(fifo.data.data(), fifo.data.size());
    }
    bool StateValid() const;

private:
    static constexpr unsigned endpointCount = 16;
    static constexpr unsigned fifoBytes = 4096;
    struct Endpoint {
        uint32_t control = 0, interrupts = 0, size = 0, dma = 0;
    };
    struct TxFifo {
        std::array<uint8_t, fifoBytes> data{};
        uint32_t count = 0;
    };

    bool Listening() const;
    bool HostReset();
    bool HostFrame();
    void BusChanged();
    void UpdateIrq() const;
    uint32_t InterruptStatus() const;
    // Every IN endpoint shares the non-periodic FIFO, GNPTXFSIZ words deep.
    unsigned TxFifoWordsFree() const;
    bool TxFifoEmpty() const;
    uint32_t EndpointInterrupts(unsigned ep, bool input) const;
    uint32_t ActiveEndpoints() const;
    uint32_t Read(uint32_t offset);
    void Write(uint32_t offset, uint32_t data, uint32_t lanes);
    uint32_t ReadEndpoint(unsigned ep, bool input, unsigned offset) const;
    void WriteEndpoint(unsigned ep, bool input, unsigned offset, uint32_t data, uint32_t lanes);
    void ClearFifos();
    void PushRx(unsigned ep, unsigned status, const uint8_t* data, unsigned size);
    unsigned PacketSize(unsigned ep, bool input) const;
    UsbPacketResult Setup(const uint8_t* data);
    UsbPacketResult Out(unsigned ep, const uint8_t* data, unsigned size);
    UsbPacketResult PeekIn(unsigned ep, unsigned* size) const;
    UsbPacketResult In(unsigned ep, uint8_t* data, unsigned* size);
    void CompletePacket(unsigned ep, bool input, unsigned size);

    uint32_t ahbConfig = 0, usbConfig = 0, otgControl = 0, otgInterrupts = 0;
    uint32_t interrupts = 0, interruptMask = 0;
    uint32_t hostPort = 0, clockControl = 0;
    uint32_t deviceConfig = 0, deviceControl = 2, deviceStatus = 0, frame = 0;
    uint32_t inMask = 0, outMask = 0, epMask = 0, inEmptyMask = 0;
    uint32_t rxFifoSize = 256, txFifoSize = 256 | (256u << 16);
    std::array<uint32_t, endpointCount - 1> endpointFifoSizes{};
    std::array<Endpoint, endpointCount> in{}, out{};
    std::array<TxFifo, endpointCount> tx{};
    std::array<uint32_t, 32> rxStatuses{};
    std::array<uint8_t, fifoBytes> rxData{};
    uint32_t rxStatusHead = 0, rxStatusCount = 0, rxRead = 0, rxCount = 0;
    uint32_t enableCount = 0;
    uint8_t address = 0;
    bool vbus = false, resetPending = false, addressPending = false;
    void (*irqChanged)(void*) = nullptr;
    void* irqContext = nullptr;
    void (*notify)(void*) = nullptr;
    void* notifyContext = nullptr;
};
}

#endif
