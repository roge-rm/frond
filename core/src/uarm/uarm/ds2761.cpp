#include "ds2761.h"

#include "treo680_import.h"

Ds2761::Ds2761(unsigned capacityMah, Model model) : capacity(capacityMah), model(model) {
    if (model == Model::ds2784) id[0] = 0x32;
    // The 1-Wire ID with its Dallas CRC over the family and serial.
    uint8_t crc = 0;
    for (unsigned i = 0; i < 7; ++i) {
        crc ^= id[i];
        for (unsigned bit = 0; bit < 8; ++bit) crc = uint8_t((crc >> 1) ^ (crc & 1 ? 0x8c : 0));
    }
    id.back() = crc;

    if (model == Model::ds2784) {
        // The pack at 25 C with a 20 milliohm sense resistor, 0.3125 mAh a count, and no wear.
        memory[0x0a] = 0x19;
        memory[0x14] = 0x80;
        memory[0x16] = 0x7f;
        memory[0x17] = 0xff;
        const unsigned full = capacity * 16 / 5;
        memory[0x62] = memory[0x6a] = full >> 8;
        memory[0x63] = memory[0x6b] = full & 0xff;
        memory[0x69] = 50;  // the resistor as a conductance
        SetBattery({});
        return;
    }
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
    if (model == Model::ds2784) {
        memory[0x06] = percent;  // of the full charge, in % and in 0.3125 mAh counts
        write(0x10, uint16_t(capacity * 16 / 5 * percent / 100));
    } else {
        write(0x10, uint16_t(capacity * 4 * percent / 100));
    }
    SetCurrent(battery, false);
}

void Ds2761::SetCurrent(const BatteryPower& battery, bool chargerEnabled) {
    const bool charging = chargerEnabled && battery.ChargeInProgress();
    const int milliamp = charging ? 300 : battery.ExternalPower() ? 0 : -100;
    // The DS2784 counts 78.125 uA.
    const auto current = uint16_t(model == Model::ds2784 ? milliamp * 64 / 5 : milliamp * 8 / 5 * 8);
    memory[0x0e] = current >> 8;
    memory[0x0f] = current & 0xff;
}

bool Ds2761::Writable(uint32_t address) const {
    if (model == Model::ds2784)
        return address == 0x01 || (address >= 0x10 && address <= 0x15) || (address >= 0x20 && address < 0x30) ||
               (address >= 0x60 && address < 0x80);
    return address < 0x0c || (address >= 0x10 && address <= 0x11) || (address >= 0x20 && address < 0x40) ||
           (address >= 0x80 && address < 0x90);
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
            else if (input == 0x0c && model == Model::ds2784) phase = Phase::challenge;
            // The chip takes a byte of zeros while it works the answer out.
            else if (input == 0x36 && model == Model::ds2784) phase = Phase::answer;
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
                if (Writable(index)) memory[index] = input;
                ++index;
            }
            break;
        case Phase::challenge:
            challenge[index++] = input;
            if (index == challenge.size()) phase = Phase::idle;
            break;
        case Phase::answer: {
            const auto bytes = treo680Firmware::BatteryAnswer(challenge);
            const uint32_t at = index++;
            if (at == 0) return 0;
            if (at <= bytes.size()) return bytes[at - 1];
            index = bytes.size() + 1;
            break;
        }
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
