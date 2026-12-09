#include "netpad_pic.h"

#include <algorithm>
#include <string_view>

namespace {
constexpr uint8_t applicationAddress = 0x5a, bootloaderAddress = 0x38;
constexpr std::string_view reprogram = "REPRO";

// ECust 0x500a58ac compares these eight bytes before refreshing the pack properties.
// Family 0xff uses the PIC's ordinary pack records.
constexpr std::array<uint8_t, 8> liIonId{0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
// Build 247 treats an all-ones ID as an absent pack.
constexpr std::array<uint8_t, 8> smartLiIonId{0x1e, 1, 0, 0, 0, 0, 0, 0xb3};
constexpr std::array<uint8_t, 8> niMhId{0xff, 2, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
}

unsigned NetPadPic::capacityMah() const {
    return powerIn.pack == Pack::liIon ? 850 : 1600;
}

void NetPadPic::setPower(const Power& power) {
    const bool newPack = powerIn.pack != power.pack;
    const bool oldMains = powerIn.mains, oldCharging = powerIn.charging;
    powerIn = power;
    powerIn.remainingMah = std::min(powerIn.remainingMah, capacityMah());
    powerIn.temperatureC = std::clamp(powerIn.temperatureC, -40, 85);
    powerIn.charging = powerIn.charging && powerIn.mains && powerIn.remainingMah < capacityMah() &&
                       powerIn.temperatureC >= 0 && powerIn.temperatureC <= 45;
    batteryChanged |= newPack;
    irq |= newPack || powerIn.mains != oldMains || powerIn.charging != oldCharging;
}

void NetPadPic::setBoardOptions(bool transflective, bool scanner) {
    // ECust checks the EEPROM XOR before reading the panel, scanner and modem bits.
    uint8_t checksum = 0;
    for (unsigned i = 0; i <= 0x89; ++i) checksum ^= eeprom[i];
    const uint8_t gsmOption = version247 ? 8 : 0;
    const uint8_t enabled = (transflective ? 0x20 : 0) | (scanner ? 4 : 0) | gsmOption;
    const uint8_t options = (eeprom[0x3e] & ~(0x24 | gsmOption)) | enabled;
    if (enabled || checksum == 0x42) eeprom[0x89] ^= checksum ^ 0x42 ^ eeprom[0x3e] ^ options;
    eeprom[0x3e] = options;
}

uint16_t NetPadPic::adc(unsigned channel) const {
    const auto voltage = [](unsigned mv) { return uint16_t(std::min(mv, 9999u) * 4096 / 10000); };
    switch (channel) {
        case 0: return 1050;
        case 2: return voltage(powerIn.backupMv);
        case 6: return voltage(powerIn.mainMv);
        // The ADS7846 temperature estimate uses the difference between TEMP1 and TEMP0.
        case 7: return uint16_t(1300 + 2 * (powerIn.temperatureC - 25));
        default: return 0;
    }
}

void NetPadPic::drive(bool clockReleased, bool dataReleased) {
    const bool changedData = sda != dataReleased;
    const bool changedClock = scl != clockReleased;
    const bool startOrStop = scl && clockReleased && changedData && !pullDown;
    scl = clockReleased;
    sda = dataReleased;
    if (startOrStop) {
        if (sda) stop();
        else start();
    } else if (changedClock) {
        if (scl) rise();
        else fall();
    }
}

void NetPadPic::start() {
    bus = Bus::receive;
    addressByte = true;
    addressed = false;
    reading = false;
    ackClock = false;
    bits = shift = 0;
    bootloaderBytes = 0;
    resetVector = true;
}

void NetPadPic::stop() {
    if (bootloader && bootloaderBytes == 2 && resetVector) bootloader = false;
    bus = Bus::idle;
    pullDown = false;
}

void NetPadPic::receive(uint8_t byte) {
    if (addressByte) {
        addressed = (byte >> 1) == (bootloader ? bootloaderAddress : applicationAddress);
        reading = byte & 1;
        addressByte = false;
        return;
    }
    if (!addressed) return;
    if (bootloader) {
        resetVector &= byte == 0 && bootloaderBytes < 2;
        if (bootloaderBytes < 3) ++bootloaderBytes;
        return;
    }
    if (waitingForData) {
        writeData(byte);
        waitingForData = false;
        return;
    }
    command = byte;
    waitingForData = (command & 0xc0) == 0x80;
    if (byte == 0x00 || byte == 0x01) control[byte] = 0;
    if (byte == 0x02) batteryChanged = false;
    if (byte == 0x12) batteryIndex = 0;
    if (byte == 0x15) batterySample = batteryRequest;
    if (byte == 0x1a && reprogramBytes == reprogram.size()) {
        eeprom[0xfd] = 0x50;
        bootloader = true;
        reprogramBytes = 0;
    }
}

uint8_t NetPadPic::reply() {
    if (bootloader) return 0xff;
    switch (command) {
        case 0x40: return readBattery();
        case 0x50: return eeprom[cursor++];
        case 0x51: return control[0];
        case 0x52: return control[1];
        case 0x53: irq = false; return 0;
        case 0x54: {
            const uint8_t changed = batteryChanged ? 0x20 : 0;
            irq = false;
            return changed;
        }
        case 0x60: return version247 ? 0xca : 0xb2;
        case 0x61: return 0x12;
        case 0x63: irq = false; return batteryChanged ? 1 : 0;
        case 0x65: return reprogramBytes == reprogram.size();
        default: return 0;
    }
}

uint8_t NetPadPic::readBattery() {
    if (batteryIndex >= 9) return 0xff;
    const uint8_t index = batteryIndex++;
    if (batteryBank == 2) {
        const auto& id = powerIn.pack == Pack::niMh ? niMhId : version247 ? smartLiIonId : liIonId;
        return index < id.size() ? id[index] : 0xff;
    }
    const unsigned voltage = std::min(powerIn.mainMv / 10, 1023u);
    const unsigned capacity = powerIn.remainingMah / 10;
    // ECust 0x500a4e8c converts the signed byte for its temperature readout.
    const uint8_t temperature = uint8_t(powerIn.temperatureC);
    // Current is a signed 11-bit measurement. Charge current is lower near full.
    const unsigned current = powerIn.charging ? (capacity * 1000 >= capacityMah() * 95 ? 10 : 100) : 0;
    const uint8_t telemetry[] = {0, 0, temperature, uint8_t(voltage), uint8_t(voltage >> 8),
                                 uint8_t(current), uint8_t(current >> 8), 0, uint8_t(capacity)};
    if (batteryBank == 1) {
        // Stock 1.40(174) faults when it refreshes chemistry 4. Leave the NiMH label
        // unspecified while supplying its pack identity, capacity and measured inputs.
        if (batterySample == 3 && index == 1) return powerIn.pack == Pack::liIon ? 2 : 0xff;
        if (batterySample == 5 && index < 2) return uint8_t(capacityMah() >> (index * 8));
        // Two wear counters for a new pack, read by ECust at 0x500a544c.
        if (batterySample == 7 && index >= 4 && index <= 7) return 0;
        if (batterySample == 1 && index == 4) return uint8_t(capacity);
    }
    return telemetry[index];
}

void NetPadPic::writeData(uint8_t byte) {
    switch (command) {
        case 0x83: eeprom[cursor] = byte; break;
        case 0x84: cursor = byte; break;
        case 0x85: control[0] = byte; break;
        case 0x86: control[1] = byte; break;
        case 0x88:
            if (reprogramBytes < reprogram.size())
                reprogramBytes = byte == uint8_t(reprogram[reprogramBytes]) ? reprogramBytes + 1 : 0;
            break;
        case 0x91:
            if (byte < 3) {
                batteryBank = byte;
                batteryIndex = 0;
            }
            break;
        case 0x92: if (byte < 9) batteryIndex = byte; break;
        case 0x96: batteryRequest = byte; break;
        default: break;
    }
}

void NetPadPic::rise() {
    switch (bus) {
        case Bus::receive:
            shift = (shift << 1) | sda;
            if (++bits == 8) {
                receive(shift);
                bus = Bus::slaveAck;
                ackClock = false;
            }
            break;
        case Bus::slaveAck: ackClock = true; break;
        case Bus::send: ++bits; break;
        case Bus::masterAck:
            masterAck = !sda;
            ackClock = true;
            break;
        case Bus::idle: break;
    }
}

void NetPadPic::fall() {
    switch (bus) {
        case Bus::slaveAck:
            if (!ackClock) {
                pullDown = addressed;
                break;
            }
            bits = 0;
            shift = addressed && reading ? reply() : 0;
            bus = !addressed ? Bus::idle : reading ? Bus::send : Bus::receive;
            pullDown = bus == Bus::send && !(shift & 0x80);
            break;
        case Bus::send:
            if (bits == 8) {
                bus = Bus::masterAck;
                ackClock = false;
                pullDown = false;
            } else {
                pullDown = !(shift & (0x80 >> bits));
            }
            break;
        case Bus::masterAck:
            if (!ackClock) break;
            bus = masterAck ? Bus::send : Bus::idle;
            bits = 0;
            shift = bus == Bus::send ? reply() : 0;
            pullDown = bus == Bus::send && !(shift & 0x80);
            break;
        case Bus::receive: case Bus::idle: break;
    }
}
