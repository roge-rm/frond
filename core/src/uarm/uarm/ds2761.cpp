#include "ds2761.h"

Ds2761::Ds2761(unsigned capacityMah) : capacity(capacityMah) {
    // The 1-Wire ID with its Dallas CRC over the family and serial.
    uint8_t crc = 0;
    for (unsigned i = 0; i < 7; ++i) {
        crc ^= id[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = uint8_t((crc >> 1) ^ (crc & 1 ? 0x8c : 0));
    }
    id.back() = crc;

    // The pack at 25 C, with its capacity in units of 10 mAh.
    memory[0x00] = 3;
    memory[0x18] = 0x19;
    memory[0x30] = 3;
    memory[0x32] = capacity / 10;
    memory[0x39] = capacity / 10;
    SetBattery({});
}

void Ds2761::SetBattery(const BatteryPower& battery) {
    // Approximate the Li-ion discharge curve in centivolts. Keep 4.10 V at full.
    static constexpr uint16_t volts[] = {330, 355, 365, 370, 374, 378, 382, 387, 393, 402, 410};
    const unsigned percent = battery.Percent();
    const auto write = [this](unsigned address, uint16_t value) {
        memory[address] = value >> 8;
        memory[address + 1] = value & 0xff;
    };
    const unsigned voltage = BatteryPower::CurveCentivolts(volts, percent);
    // Voltage: 4.88 mV/count. Current: 0.625 mA/count. Charge: 0.25 mAh/count.
    write(0x0c, uint16_t(((voltage * 10000 + 2440) / 4880) << 5));
    write(0x10, uint16_t(capacity * 4 * percent / 100));
    SetCurrent(battery, false);
}

void Ds2761::SetCurrent(const BatteryPower& battery, bool chargerEnabled) {
    const bool charging = chargerEnabled && battery.ChargeInProgress();
    const int milliamp = charging ? 300 : battery.ExternalPower() ? 0 : -100;
    const auto current = uint16_t(milliamp * 8 / 5 * 8);
    memory[0x0e] = current >> 8;
    memory[0x0f] = current & 0xff;
}

uint8_t Ds2761::Transfer(uint8_t input) {
    switch (phase) {
        case Phase::romCommand:
            index = 0;
            if (input == 0x33 || input == 0x39) phase = Phase::readRom;
            else if (input == 0x55) phase = Phase::matchRom;
            else if (input == 0xcc) phase = Phase::function;
            break;
        case Phase::readRom:
            if (index < id.size()) return id[index++];
            break;
        case Phase::matchRom:
            if (input != id[index++]) phase = Phase::idle;
            else if (index == id.size()) phase = Phase::function;
            break;
        case Phase::function:
            if (input == 0x69) phase = Phase::readAddress;
            else if (input == 0x6c) phase = Phase::writeAddress;
            break;
        case Phase::readAddress:
        case Phase::writeAddress:
            index = input;
            phase = phase == Phase::readAddress ? Phase::read : Phase::write;
            break;
        case Phase::read:
            if (index < memory.size()) return memory[index++];
            break;
        case Phase::write:
            if (index < memory.size()) {
                if (index < 0x0c || (index >= 0x10 && index <= 0x11) || (index >= 0x20 && index < 0x40) ||
                    (index >= 0x80 && index < 0x90))
                    memory[index] = input;
                ++index;
            }
            break;
        case Phase::idle:
            break;
    }
    return 0xff;
}

void Ds2761Wire::SetHost(Ds2761& chip, bool low, uint64_t now) {
    // A reset pulse is at least 480 us, a written 0 at least 60 us and a written 1 or a read slot under 15 us.
    constexpr uint64_t us = 1000, resetPulse = 300 * us, onePulse = 15 * us;
    constexpr uint64_t presenceDelay = 30 * us, presence = 120 * us, zeroHold = 30 * us;
    if (low == hostLow) return;
    hostLow = low;
    if (low) {
        lowSince = now;
        if (bits == 0) {
            replying = chip.Replying();
            output = replying ? chip.Transfer(0xff) : 0xff;
        }
        // The chip holds the line for a 0 bit past the point where the host samples it.
        if (!(output >> bits & 1)) {
            chipLowFrom = now;
            chipLowUntil = now + zeroHold;
        }
        return;
    }
    const uint64_t length = now - lowSince;
    if (length >= resetPulse) {
        chip.BusReset();
        input = bits = 0;
        output = 0xff;
        chipLowFrom = now + presenceDelay;
        chipLowUntil = chipLowFrom + presence;
        return;
    }
    if (length < onePulse) input |= 1u << bits;
    if (++bits < 8) return;
    // A reply byte already moved the chip on at its first bit.
    if (!replying) chip.Transfer(input);
    input = bits = 0;
}
