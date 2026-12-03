#include "treo650_asic6.h"
#include "uartdev_bcm2035.h"

#include <cstdio>

Treo650Asic6::Treo650Asic6() {
    // DS2761 1-Wire ID, with its Dallas CRC over the family and serial.
    uint8_t crc = 0;
    for (unsigned i = 0; i < 7; ++i) {
        crc ^= batteryId[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = uint8_t((crc >> 1) ^ (crc & 1 ? 0x8c : 0));
    }
    batteryId.back() = crc;

    // Dynapack 1750 mAh pack at 25 C.
    batteryMemory[0x00] = 3;
    batteryMemory[0x18] = 0x19;
    batteryMemory[0x30] = 3;
    batteryMemory[0x32] = 175;
    batteryMemory[0x39] = 175;
    SetBattery({});
}

void Treo650Asic6::Reset() {
    const bool tracing = trace;
    auto* controller = bluetooth;
    const bool plugged = usbAttached;
    *this = Treo650Asic6{};
    trace = tracing;
    bluetooth = controller;
    usbAttached = plugged;
    bcm2035PowerChanged(bluetooth);
}

void Treo650Asic6::SetBattery(const BatteryPower& battery) {
    // Approximate the Li-ion discharge curve in centivolts. Keep 4.10 V at full.
    static constexpr uint16_t volts[] = {330, 355, 365, 370, 374, 378, 382, 387, 393, 402, 410};
    const unsigned percent = battery.Percent();
    const auto write = [this](unsigned address, uint16_t value) {
        batteryMemory[address] = value >> 8;
        batteryMemory[address + 1] = value & 0xff;
    };
    const unsigned voltage = BatteryPower::CurveCentivolts(volts, percent);
    // DS2761 voltage: 4.88 mV/count. Current: 0.625 mA/count. Charge: 0.25 mAh/count.
    write(0x0c, uint16_t(((voltage * 10000 + 2440) / 4880) << 5));
    write(0x10, uint16_t(1750 * 4 * percent / 100));
    SetBatteryCurrent(battery, false);
}

void Treo650Asic6::SetBatteryCurrent(const BatteryPower& battery, bool chargerEnabled) {
    const bool charging = chargerEnabled && battery.ChargeInProgress();
    const int milliamp = charging ? 300 : battery.ExternalPower() ? 0 : -100;
    const auto current = uint16_t(milliamp * 8 / 5 * 8);
    batteryMemory[0x0e] = current >> 8;
    batteryMemory[0x0f] = current & 0xff;
}

uint8_t Treo650Asic6::TransferBatteryByte(uint8_t input) {
    switch (wirePhase) {
        case WirePhase::romCommand:
            wireIndex = 0;
            if (input == 0x33 || input == 0x39) wirePhase = WirePhase::readRom;
            else if (input == 0x55) wirePhase = WirePhase::matchRom;
            else if (input == 0xcc) wirePhase = WirePhase::function;
            break;
        case WirePhase::readRom:
            if (wireIndex < batteryId.size()) return batteryId[wireIndex++];
            break;
        case WirePhase::matchRom:
            if (input != batteryId[wireIndex++]) wirePhase = WirePhase::idle;
            else if (wireIndex == batteryId.size()) wirePhase = WirePhase::function;
            break;
        case WirePhase::function:
            if (input == 0x69) wirePhase = WirePhase::readAddress;
            else if (input == 0x6c) wirePhase = WirePhase::writeAddress;
            break;
        case WirePhase::readAddress:
        case WirePhase::writeAddress:
            wireIndex = input;
            wirePhase = wirePhase == WirePhase::readAddress ? WirePhase::read : WirePhase::write;
            break;
        case WirePhase::read:
            if (wireIndex < batteryMemory.size()) return batteryMemory[wireIndex++];
            break;
        case WirePhase::write:
            if (wireIndex < batteryMemory.size()) {
                if (wireIndex < 0x0c || (wireIndex >= 0x10 && wireIndex <= 0x11) ||
                    (wireIndex >= 0x20 && wireIndex < 0x40) || (wireIndex >= 0x80 && wireIndex < 0x90))
                    batteryMemory[wireIndex] = input;
                ++wireIndex;
            }
            break;
        case WirePhase::idle:
            break;
    }
    return 0xff;
}

void Treo650Asic6::SetUsbAttached(bool value) {
    if (usbAttached == value) return;
    usbAttached = value;
    registers[0x30 / 2] |= usbPin;
}

bool Treo650Asic6::BluetoothPowered() const {
    return (registers[bluetoothSupplyReg / 2] & bluetoothSupply) != 0;
}

bool Treo650Asic6::UartPending() const {
    return uartTxDelay || bcm2035AsicActive(bluetooth);
}

bool Treo650Asic6::TickUart() {
    if (uartTxDelay && !--uartTxDelay) uartTxIrq = uart[1] & 2;
    if (!(uart[4] & 2)) return false;
    const auto limit = uartFcr & 1 ? uartRx.size() : 1;
    bool wake = false;
    while (uartRxCount < limit) {
        bool wakeByte;
        const auto value = bcm2035AsicRead(bluetooth, wakeByte);
        if (value == UART_CHAR_NONE) break;
        uartRx[(uartRxStart + uartRxCount++) % uartRx.size()] = value;
        wake |= wakeByte;
    }
    return wake;
}

uint8_t Treo650Asic6::UartInterruptId() const {
    if ((uart[1] & 1) && uartRxCount) return uartRxCount >= 4 || !(uartFcr & 1) ? 4 : 0xc;
    if ((uart[1] & 2) && uartTxIrq) return 2;
    return 1;
}

bool Treo650Asic6::UartInterrupt() const {
    return UartInterruptId() != 1;
}

uint8_t Treo650Asic6::AccessUart(uint32_t offset, bool write, uint8_t value) {
    const auto reg = offset / 2;
    if (reg == 2 && uart[3] == 0xbf) {
        if (write) uartEfr = value;
        return uartEfr;
    }
    if (reg < uartDivisor.size() && (uart[3] & 0x80)) {
        if (write) {
            uartDivisor[reg] = value;
        }
        return uartDivisor[reg];
    }

    switch (reg) {
        case 0:
            if (write) {
                bcm2035AsicWrite(bluetooth, value);
                uartTxIrq = false;
                // Raise transmit-empty after the current GPIO interrupt can finish.
                uartTxDelay = uart[1] & 2 ? 2 : 0;
                return 0;
            }
            if (uartRxCount) {
                const auto received = uartRx[uartRxStart];
                uartRx[uartRxStart] = 0;
                uartRxStart = (uartRxStart + 1) % uartRx.size();
                --uartRxCount;
                return received;
            }
            return 0;
        case 1:
            if (write) {
                if (!(value & 2)) {
                    uartTxIrq = false;
                    uartTxDelay = 0;
                } else if (!(uart[1] & 2)) {
                    uartTxDelay = 2;
                }
                uart[1] = value;
            }
            return uart[1];
        case 2:
            if (write) {
                if ((value & 2) || ((uartFcr ^ value) & 1)) {
                    uartRx = {};
                    uartRxStart = uartRxCount = 0;
                }
                uartFcr = value & ~6;
                return 0;
            } else {
                const auto reason = UartInterruptId();
                if (reason == 2) uartTxIrq = false;
                return reason | (uartFcr & 1 ? 0xc0 : 0);
            }
        case 5: return 0x60 | (uartRxCount ? 1 : 0);
        case 6: return BluetoothPowered() ? 0x10 : 0;
        default:
            if (write) uart[reg] = value;
            return uart[reg];
    }
}

bool Treo650Asic6::LedOn(unsigned channel, uint64_t now) const {
    const auto reg = [this, channel](unsigned offset) {
        return registers[(0x80 + 0x10 * channel + offset) / 2] & 0xff;
    };
    const unsigned on = reg(6) | (reg(8) << 8), off = reg(2) | (reg(4) << 8);
    const unsigned repeats = reg(10) | (reg(12) << 8);
    if (!(reg(0) & 0x10) || !on || ledStart[channel] == UINT64_MAX) return false;
    // The DAL uses 32/16 or 0x399a/0x2000 timer ticks per millisecond.
    const unsigned rate = (registers[0x16 / 2] & 0xf) == 0xd ? 1800 : 2000;
    constexpr uint64_t second = 1'000'000'000;
    const uint64_t elapsed = now >= ledStart[channel] ? now - ledStart[channel] : 0;
    const uint64_t ticks = elapsed / second * rate + elapsed % second * rate / second;
    const unsigned period = on + off;
    return (!(reg(0) & 0x20) || ticks / period < repeats) && ticks % period < on;
}

bool Treo650Asic6::Access(uint32_t offset, uint_fast8_t size, bool write, void* data, uint64_t now) {
    auto* bytes = static_cast<uint8_t*>(data);
    // The DAL reads the GPIO register bank with word loads on the 16-bit bus.
    if (!write && size == 4 && !(offset & 3))
        return Access(offset, 2, false, bytes, now) && Access(offset + 2, 2, false, bytes + 2, now);
    if ((size != 1 && size != 2) || (size == 2 && (offset & 1))) return false;
    if (offset < 0x10) {
        if (offset & 1) {
            if (!write) bytes[0] = 0;
        } else if (write) {
            AccessUart(offset, true, bytes[0]);
        } else {
            bytes[0] = AccessUart(offset, false, 0);
            if (size == 2) bytes[1] = 0;
        }
        return true;
    }
    const auto aligned = offset & ~1u;
    if (aligned == 0xd2) {
        if (!write) {
            bytes[0] = !(offset & 1) && CpldInterrupt();
            if (size == 2) bytes[1] = 0;
        }
        return true;
    }
    switch (aligned) {
        case 0x10: case 0x12: case 0x14: case 0x16:
        case 0x20: case 0x22: case 0x24: case 0x26: case 0x28: case 0x2a: case 0x2c:
        case 0x2e: case 0x30: case 0x32: case 0x34: case 0x36:
        case 0x40: case 0x42: case 0x44: case 0x46: case 0x48: case 0x4a: case 0x4c: case 0x4e:
        case 0x50: case 0x52: case 0x54: case 0x56: case 0x58: case 0x5a: case 0x5c: case 0x5e:
        case 0x60: case 0x62: case 0x64: case 0x66: case 0x68: case 0x6a: case 0x6c: case 0x70:
        case 0x80: case 0x82: case 0x84: case 0x86: case 0x88: case 0x8a: case 0x8c:
        case 0x90: case 0x92: case 0x94: case 0x96: case 0x98: case 0x9a: case 0x9c:
        case 0xa0: case 0xa2: case 0xa4: case 0xa6: case 0xa8: case 0xaa: case 0xac:
        case 0xb0: case 0xb2: case 0xb4: case 0xb8:
        case 0xc0: case 0xc2: case 0xc4:
        case 0xd0:
            break;
        default: return false;
    }
    auto& value = registers[aligned / 2];
    const auto shift = (offset & 1) * 8;
    if (write && size == 2) value = bytes[0] | (uint16_t(bytes[1]) << 8);
    else if (write) value = (value & ~(0xff << shift)) | (uint16_t(bytes[0]) << shift);
    else {
        uint16_t read = value;
        if (aligned == 0x36) read = (read & ~usbPin) | (usbAttached ? usbPin : 0);
        if (aligned == 0xb2) read = wireReply;
        // The synchronous reset clears the control bit before polling. The DAL's
        // periodic sampler waits to see it set before advancing its reset phase.
        if (aligned == 0xb4) read = 0x1c | (registers[0xb0 / 2] & 1);
        bytes[0] = read >> shift;
        if (size == 2) bytes[1] = read >> 8;
    }
    if (write && aligned == bluetoothSupplyReg) bcm2035PowerChanged(bluetooth);
    if (write && (offset == 0x80 || offset == 0x90 || offset == 0xa0))
        ledStart[(offset - 0x80) / 0x10] = now;
    if (write && offset == 0x70) {
        // Pulse a channel's reset input to stop the timer.
        for (unsigned channel = 0; channel < ledStart.size(); ++channel)
            if (value & (4u << channel)) ledStart[channel] = UINT64_MAX;
    }
    if (write && (offset == 0xb0) && (value & 1)) {
        wirePhase = WirePhase::romCommand;
        wireReply = 0xff;
    }
    if (write && (offset == 0xb2)) wireReply = TransferBatteryByte(bytes[0]);
    if (trace && ((write && aligned >= 0xb0 && aligned <= 0xb8) || (!write && aligned == 0xb2)))
        std::fprintf(stderr, "asic6 %c offset=%02x value=%02x\n", write ? 'W' : 'R', offset, bytes[0]);
    return true;
}
