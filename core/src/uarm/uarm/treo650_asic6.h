#pragma once

#include "BatteryPower.h"

#include <array>

struct Bcm2035;
#include <cstdint>

class Treo650Asic6 {
public:
    Treo650Asic6();
    void SetTrace(bool value) { trace = value; }
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* data, uint64_t now = 0);
    bool LedOn(unsigned channel, uint64_t now) const;
    void ConnectBluetooth(Bcm2035* controller) { bluetooth = controller; }
    bool BluetoothPowered() const;
    bool UartPending() const;
    bool UartInterrupt() const;
    bool TickUart();
    void SetUsbAttached(bool value);
    bool UsbAttached() const { return usbAttached; }
    bool CpldInterrupt() const { return (registers[0x30 / 2] & usbPin) != 0; }
    void ClearLedTimers() { ledStart = {}; }

    template <typename T>
    void LedState(T& helper) { for (auto& time : ledStart) helper.Do64(time); }
    void SetBattery(const BatteryPower& battery);
    void SetBatteryCurrent(const BatteryPower& battery, bool chargerEnabled);
    void Reset();

    template <typename T>
    void State(T& helper) {
        uint8_t phase = static_cast<uint8_t>(wirePhase);
        helper.DoBuffer(uart.data(), uart.size()).DoBuffer(uartDivisor.data(), uartDivisor.size())
            .DoBuffer(batteryMemory.data(), batteryMemory.size())
            .DoBuffer16(registers.data(), registers.size()).Do32(wireIndex)
            .Do(typename T::Pack8() << phase << wireReply);
        wirePhase = static_cast<WirePhase>(phase);
    }

    template <typename T>
    void UartState(T& helper) {
        helper.DoBuffer(uartRx.data(), uartRx.size())
            .Do(typename T::Pack8() << uartRxStart << uartRxCount << uartFcr << uartEfr)
            .DoBool(uartTxIrq);
    }

    template <typename T>
    void UartTransmitState(T& helper) { helper.Do8(uartTxDelay); }
    void ResetUartTransmit() { uartTxDelay = 0; }

    void ResetUartState() {
        uartRx = {};
        uartRxStart = uartRxCount = uartFcr = uartEfr = 0;
        uartTxIrq = false;
    }

    bool StateValid() const {
        return uartRxStart < uartRx.size() && uartRxCount <= uartRx.size() && uartTxDelay <= 2 &&
               wirePhase <= WirePhase::idle && wireIndex <= batteryMemory.size() &&
               (wirePhase != WirePhase::matchRom || wireIndex < batteryId.size());
    }

private:
    enum class WirePhase { romCommand, readRom, matchRom, function, readAddress, writeAddress, read, write, idle };

    uint8_t AccessUart(uint32_t offset, bool write, uint8_t value);
    uint8_t TransferBatteryByte(uint8_t input);
    uint8_t UartInterruptId() const;

    // The DAL's companion USB cable input and event (HAL descriptor 0xb3).
    static constexpr uint8_t usbPin = 1u << 2;
    static constexpr uint32_t bluetoothSupplyReg = 0x12;
    static constexpr uint8_t bluetoothSupply = 1u << 5;
    bool usbAttached = false;
    Bcm2035* bluetooth = nullptr;
    std::array<uint8_t, 16> uartRx{};
    uint8_t uartRxStart = 0, uartRxCount = 0, uartFcr = 0, uartEfr = 0;
    bool uartTxIrq = false;
    uint8_t uartTxDelay = 0;

    std::array<uint8_t, 8> uart{};
    std::array<uint8_t, 2> uartDivisor{};
    std::array<uint8_t, 8> batteryId{0x30, 1};
    std::array<uint8_t, 256> batteryMemory{};
    WirePhase wirePhase = WirePhase::romCommand;
    unsigned wireIndex = 0;
    uint8_t wireReply = 0xff;
    bool trace = false;
    std::array<uint16_t, 0xd2 / 2> registers{};
    std::array<uint64_t, 3> ledStart{};
};
