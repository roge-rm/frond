#ifndef FROND_DS2762_H
#define FROND_DS2762_H

// A Dallas DS2762 battery monitor on 1-Wire, driven by a UART as uartow.dll does it: every byte sent is one bus reset
// (0xF0 at 9600 baud) or one time slot (0x00 or 0xFF at 115200) and gets one byte back, so it answers at once and the
// same in any engine. The measurements follow the battery setting; the EEPROM, SRAM and special feature bits are the
// guest's. Not modelled: the protection circuit, current accumulation over time and the EEPROM lock.

#include <array>
#include <cstdint>
#include <cstring>

class Ds2762 {
   public:
    // ASSUMPTION "rx5915 battery": a 1440 mAh cell at 25 C, the sense resistor inside the chip.
    static constexpr unsigned capacityMah = 1440;
    static constexpr int temperature125 = 25 * 8;  // in 0.125 C
    static constexpr int chargeMa = 500, dischargeMa = 150;

    // Family 0x30 and a made-up serial number, with its CRC.
    static std::array<uint8_t, 8> romId() {
        std::array<uint8_t, 8> id{0x30, 'F', 'r', 'o', 'n', 'd', 0, 0};
        id[7] = crc8(id.data(), 7);
        return id;
    }
    static uint8_t crc8(const uint8_t* data, size_t n) {
        uint8_t crc = 0;
        for (size_t i = 0; i < n; ++i) {
            crc ^= data[i];
            for (unsigned b = 0; b < 8; ++b) crc = uint8_t(crc & 1 ? (crc >> 1) ^ 0x8c : crc >> 1);
        }
        return crc;
    }

    Ds2762() { factory(); }

    // percent 0-100; external is the charger or the USB cable.
    void setBattery(unsigned percent, bool external) {
        level = percent > 100 ? 100 : percent;
        powered = external;
    }
    unsigned millivolts() const {
        const unsigned mv = 3600 + 6 * level + (powered && level < 100 ? 80 : 0);
        return mv > 4200 ? 4200 : mv;
    }
    // Positive into the cell.
    int milliamps() const { return !powered ? -dischargeMa : level < 100 ? chargeMa : 0; }
    // In 0.25 mAh. The driver keeps its standby reserve in mAh at SRAM 0x8e and shows the rest of the capacity as
    // (charge - reserve) / (capacity - reserve) * 101.01 + 0.9, rounded down (battdrvr.dll 0x14f2878), so this gives
    // the set level. Within 10 mAh of the capacity DS2762Controller.dll (0x1c825f4) latches "full", which lights the
    // green LED and shows 100 until it next updates its thresholds, so only a full battery on the charger gets there.
    unsigned charge() const {
        if (powered && level == 100) return capacityMah * 4;
        unsigned reserve = sram[0x0e] << 8 | sram[0x0f];
        if (reserve > capacityMah / 2) reserve = 0;
        return reserve * 4 + (level ? (level * 1000 - 400) * (capacityMah - reserve) * 4 / 101010 : 0);
    }

    uint8_t exchange(uint8_t sent) {
        if (sent == 0xf0) {
            phase = Phase::romCommand;
            bits = 0;
            shift = 0;
            return 0xe0;  // presence
        }
        const bool master = sent == 0xff;
        bool device = true;
        switch (phase) {
            case Phase::idle: break;
            case Phase::romCommand:
                if (!collect(master)) break;
                bits = 0;
                phase = shift == 0x33 ? Phase::readRom : shift == 0x55 ? Phase::matchRom : shift == 0xf0 ? Phase::searchRom
                        : shift == 0xcc ? Phase::command : Phase::idle;
                shift = 0;
                break;
            case Phase::readRom:
                device = romBit(bits);
                if (++bits == 64) next(Phase::command);
                break;
            case Phase::matchRom:
                if (master != romBit(bits)) phase = Phase::idle;
                else if (++bits == 64) next(Phase::command);
                break;
            case Phase::searchRom: {
                // Each ROM bit is read, read complemented, then the master writes which way it goes.
                const bool bit = romBit(bits / 3);
                if (bits % 3 == 0) device = bit;
                else if (bits % 3 == 1) device = !bit;
                else if (master != bit) {
                    phase = Phase::idle;
                    break;
                }
                if (++bits == 64 * 3) next(Phase::command);
                break;
            }
            case Phase::command:
                if (!collect(master)) break;
                command = uint8_t(shift);
                next(command == 0x69 || command == 0x6c || command == 0x48 || command == 0xb8 || command == 0x6a
                         ? Phase::address : Phase::idle);
                break;
            case Phase::address:
                if (!collect(master)) break;
                address = uint8_t(shift);
                if (command == 0x48) copy(address);
                if (command == 0xb8) recall(address);
                next(command == 0x69 ? Phase::reading : command == 0x6c ? Phase::writing : Phase::idle);
                break;
            case Phase::reading:
                device = read(address) >> bits & 1;
                if (++bits == 8) {
                    bits = 0;
                    ++address;
                }
                break;
            case Phase::writing:
                if (!collect(master)) break;
                write(address++, uint8_t(shift));
                bits = 0;
                shift = 0;
                break;
        }
        return master && !device ? 0xfc : sent;
    }

    uint8_t read(uint8_t at) const {
        const unsigned voltage = (millivolts() * 1000 / 4880) << 5;
        const unsigned current = unsigned(milliamps() * 8 / 5) << 3 & 0xffff;  // 0.625 mA
        const unsigned accumulated = charge(), degrees = unsigned(temperature125) << 5;
        switch (at) {
            case 0x00: return 0x03;  // charge and discharge enabled
            case 0x01: return eeprom[0x11];
            case 0x08: return special;
            case 0x0c: return uint8_t(voltage >> 8);
            case 0x0d: return uint8_t(voltage);
            case 0x0e: return uint8_t(current >> 8);
            case 0x0f: return uint8_t(current);
            case 0x10: return uint8_t(accumulated >> 8);
            case 0x11: return uint8_t(accumulated);
            case 0x18: return uint8_t(degrees >> 8);
            case 0x19: return uint8_t(degrees);
        }
        if (at >= 0x20 && at < 0x40) return shadow[at - 0x20];
        if (at >= 0x80 && at < 0x90) return sram[at - 0x80];
        return 0xff;
    }

    // Saved with the machine, a transfer under way included.
    template <class A> void state(A& a) {
        uint8_t p = uint8_t(phase);
        a.DoBuffer(shadow.data(), shadow.size()).DoBuffer(eeprom.data(), eeprom.size()).DoBuffer(sram.data(), sram.size());
        a.Do8(special).Do8(p).Do8(command).Do8(address).Do32(bits).Do32(shift);
        phase = Phase(p);
    }
    bool stateValid() const {
        // A search that fails leaves its count behind in idle, where nothing uses it.
        const bool rom = phase == Phase::readRom || phase == Phase::matchRom;
        return phase <= Phase::writing && bits < (phase == Phase::idle || phase == Phase::searchRom ? 64 * 3 : rom ? 64 : 8);
    }

   private:
    enum class Phase : uint8_t { idle, romCommand, readRom, matchRom, searchRom, command, address, reading, writing };

    // ASSUMPTION "rx5915 battery EEPROM": as DS2762Controller.dll reads it (0x1c83570), the full capacity in mAh at
    // 0x20 with no temperature steps, the rated capacity in bytes 2 and 9 of block 1, empty at 0 mAh.
    void factory() {
        eeprom.fill(0);
        eeprom[0x00] = capacityMah >> 8;
        eeprom[0x01] = capacityMah & 0xff;
        eeprom[0x12] = capacityMah >> 8;
        eeprom[0x19] = capacityMah & 0xff;
        shadow = eeprom;
        sram.fill(0);
    }
    static bool romBit(unsigned n) { return romId()[n / 8] >> (n % 8) & 1; }
    // Least significant bit first. True with the eighth.
    bool collect(bool bit) {
        shift |= unsigned(bit) << bits;
        return ++bits == 8;
    }
    void next(Phase to) {
        phase = to;
        bits = 0;
        shift = 0;
    }
    // EEPROM blocks of 16 bytes at 0x20 and 0x30, through their shadow.
    void copy(uint8_t at) {
        if (at >= 0x20 && at < 0x40) std::memcpy(&eeprom[(at - 0x20) & 0x10], &shadow[(at - 0x20) & 0x10], 16);
    }
    void recall(uint8_t at) {
        if (at >= 0x20 && at < 0x40) std::memcpy(&shadow[(at - 0x20) & 0x10], &eeprom[(at - 0x20) & 0x10], 16);
    }
    void write(uint8_t at, uint8_t value) {
        // ACR writes are dropped: the level is the user's setting.
        if (at == 0x08) special = value;
        if (at >= 0x20 && at < 0x40) shadow[at - 0x20] = value;
        if (at >= 0x80 && at < 0x90) sram[at - 0x80] = value;
    }

    std::array<uint8_t, 32> eeprom{}, shadow{};
    std::array<uint8_t, 16> sram{};
    uint8_t special{0xc0};
    Phase phase{Phase::idle};
    uint8_t command{0}, address{0};
    uint32_t bits{0}, shift{0};
    // The battery setting, not saved.
    unsigned level{100};
    bool powered{true};
};

#endif
