#ifndef UARM_CLIE_GAUGE_H
#define UARM_CLIE_GAUGE_H

#include <algorithm>
#include <array>
#include <cstdint>

// The NZ90's battery gauge, a chip in the battery pack on a one-wire bus (SonyDAL 'amdc'). The uc runs the bus:
// address at +8, write data at +0xc, read data at +0x10, and a command at +4 with 0x15 to read, 0x19 to write.
// 0x00 to 0x5f is the pack's data, 0x60 up the live readings. The capacity and the tables are typical values,
// not read from a real pack.
class ClieBatteryGauge {
   public:
    ClieBatteryGauge() {
        put(0x00, fullCharge, 3);
        put(0x03, fullCharge, 3);
        put(0x0d, fullCharge, 3);
        put(0x1c, fullCharge, 3);
        // Charge in mAh that can't be used at a high, middle and low load, for five temperatures from cold to warm.
        const uint16_t reserve[] = {60, 45, 30, 20, 15, 40, 30, 20, 12, 8, 20, 15, 10, 6, 4};
        for (unsigned i = 0; i < 15; ++i) put(0x20 + 2 * i, reserve[i], 2);
        put(0x3e, 0x10, 1);  // A valid pack.
        put(0x3f, sum(0x20, 0x3f), 1);
        // Percent of capacity left after each 100 cycles, then the charge out of 255 at 3.1 to 4.2 V.
        const uint8_t wear[] = {95, 90, 85, 80, 75}, curve[] = {1, 3, 5, 8, 13, 23, 64, 128, 166, 199, 230, 255};
        std::copy(std::begin(wear), std::end(wear), registers.begin() + 0x40);
        std::copy(std::begin(curve), std::end(curve), registers.begin() + 0x45);
        const uint8_t coldLoss[] = {120, 70, 35, 15, 0};
        std::copy(std::begin(coldLoss), std::end(coldLoss), registers.begin() + 0x51);
        put(0x56, capacity, 2);
        put(0x58, 1, 3);
        put(0x5b, capacity, 2);
        put(0x5d, 0x500, 2);  // Shown as PEGA-BP500.
        put(0x5f, sum(0x40, 0x5f), 1);
        put(0x60, 298 * 4, 2);  // Quarter kelvins.
        put(0x64, 0x40, 1);
    }

    uint8_t read(uint32_t address) const { return registers[address & 0x7f]; }
    void write(uint32_t address, uint8_t value) {
        address &= 0x7f;
        if (address == 0x63) {
            if (value & 1) put(discharged, 0, 2);
            if (value & 2) put(charged, 0, 2);
            if (value & 4) put(dischargeTime, 0, 2);
            if (value & 8) put(chargeTime, 0, 2);
            return;
        }
        registers[address] = value;
    }

    // Runs the counter of time spent charging or discharging, 4096 counts an hour. The driver divides by it to get
    // the current.
    void advance(uint32_t address, uint64_t nowNs, bool charging, bool discharging) {
        // Only before the low byte is read, so the two bytes belong together.
        if ((address & 0x7f) != chargeTime && (address & 0x7f) != dischargeTime) return;
        if (nowNs < lastNs || !(charging || discharging)) {
            lastNs = nowNs;
            return;
        }
        const uint64_t counts = (nowNs - lastNs) / countNs;
        const unsigned counter = charging ? chargeTime : dischargeTime;
        put(counter, uint32_t(get(counter, 2) + counts), 2);
        lastNs += counts * countNs;
    }

    // The driver reads the stored charge once, then follows the two counters.
    void setBattery(unsigned percent, unsigned millivolts) {
        const int target = int(fullCharge / 100 * std::min(percent, 100u) / countCharge);
        const int now = int(get(0x00, 3) / countCharge) + int(get(charged, 2)) - int(get(discharged, 2));
        if (target > now) put(charged, get(charged, 2) + target - now, 2);
        else put(discharged, get(discharged, 2) + now - target, 2);
        put(0x71, millivolts * 100 / 244, 2);
    }

    template <typename H> void state(H &h) {
        for (auto &value : registers) h.Do8(value);
        h.Do64(lastNs);
    }

   private:
    // Charge is in mAh * 3600. One count of the counters is 439 of those.
    static constexpr uint32_t capacity = 1200, fullCharge = capacity * 3600, countCharge = 439;
    static constexpr unsigned chargeTime = 0x65, dischargeTime = 0x67, charged = 0x6b, discharged = 0x6d;
    static constexpr uint64_t countNs = 3600000000000ull / 4096;

    void put(unsigned address, uint32_t value, unsigned bytes) {
        for (; bytes--; value >>= 8) registers[address++] = uint8_t(value);
    }
    uint32_t get(unsigned address, unsigned bytes) const {
        uint32_t value = 0;
        while (bytes--) value = value << 8 | registers[address + bytes];
        return value;
    }
    uint32_t sum(unsigned from, unsigned to) const {
        uint32_t total = 0;
        while (from < to) total += registers[from++];
        return total;
    }

    std::array<uint8_t, 128> registers{};
    uint64_t lastNs{};
};

#endif
