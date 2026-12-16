#ifndef FROND_OMAP3430_I2C_H
#define FROND_OMAP3430_I2C_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <ctime>

struct Omap3430SnapshotCodec;

namespace omap3430 {

class I2cTarget {
public:
    virtual ~I2cTarget() = default;
    virtual bool select(unsigned address, bool write) = 0;
    virtual bool send(uint8_t value, uint64_t now) = 0;
    virtual uint8_t receive(uint64_t now) = 0;
};

class Twl4030 final : public I2cTarget {
public:
    explicit Twl4030(uint32_t coreHz) : hz(coreHz) {
        banks[0][0x00] = 0x51;  // USB vendor ID 0x0451.
        banks[0][0x01] = 0x04;
        banks[0][0x02] = 0x30;
        banks[0][0x03] = 0x40;
        banks[2][0x62] = banks[2][0x64] = 0xff;
        banks[2][keypadMask] = banks[2][keypadMask + 2] = 0xff;
        banks[3][0x2f] = banks[3][0x31] = 0xff;
        banks[3][0x29] = 1;
        banks[3][0x2a] = 2;
        latchTime(0);
    }

    bool camerasPowered() const { return (banks[3][0x76] & banks[3][0x7e] & 0xe0) != 0; }
    bool microSdPowered() const { return (banks[3][0x82] & 15) != 0; }

    bool select(unsigned address, bool write) override {
        if (address < 0x48 || address > 0x4b) return false;
        slave = address - 0x48;
        firstByte = write;
        return true;
    }

    bool send(uint8_t value, uint64_t now) override {
        auto& pointer = pointers[slave];
        if (firstByte) {
            pointer = value;
            firstByte = false;
            return true;
        }
        const uint8_t reg = pointer++;
        auto& regs = banks[slave];
        if (slave == 0) {
            switch (reg) {
                case 0x05: case 0x08: case 0x0b: case 0x0e: case 0x11: case 0x1a: case 0x23:
                case 0x81: case 0x84: case 0xad: case 0xb0: case 0xb3:
                    regs[reg - 1] |= value;
                    return true;
                case 0x06: case 0x09: case 0x0c: case 0x0f: case 0x12: case 0x1b: case 0x24:
                case 0x82: case 0x85: case 0xae: case 0xb1: case 0xb4:
                    regs[reg - 2] &= ~value;
                    return true;
                case 0xfe: regs[0xff] = value & 1; break;  // USB PHY DPLL clock locked.
            }
        } else if (slave == 1 && reg >= 0xa1 && reg <= 0xa6) {
            if (reg < 0xa4) regs[reg - 3] &= ~value;
            else regs[reg - 6] |= value;
            return true;
        } else if (slave == 2) {
            if (reg == keypadControl && !(value & 1)) {
                std::fill(regs.begin() + keypadControl, regs.begin() + keypadSih + 1, 0);
                regs[keypadMask] = regs[keypadMask + 2] = 0xff;
            }
            if (reg == keypadStatus || reg == keypadStatus + 2) { regs[reg] &= ~value; return true; }
            if (reg >= keypadMatrix && reg < keypadMatrix + 8) return true;
            if (reg == 0x61 || reg == 0x63) { regs[reg] &= ~value; return true; }
            if ((reg == 0x12 || reg == 0x13) && (value & 0x20) && (regs[0] & 1)) {
                adcFinish = now + hz / 1000;
                adcChannel = reg - 0x12;
                value = 1;
            }
        } else if (slave == 3) {
            if (reg == 0x2a || reg == 0x2e || reg == 0x30) {
                regs[reg] &= ~(reg == 0x2a ? value & 0xfc : value);
                return true;
            }
            if (reg == 0x29) {
                if ((value & 1) && !(regs[reg] & 1)) loadTime(now);
                if (!(value & 1) && (regs[reg] & 1)) latchTime(now);
                if ((value & 0x41) == 0x41) latchTime(now);
                regs[0x2a] = (regs[0x2a] & ~2u) | ((value & 1) << 1);
            }
            if (reg == 0x46 && (value & 1)) powered = false;
            if (reg == 0x5e) watchdog = value ? now + uint64_t(value - 1) * hz : UINT64_MAX;
            if (reg == 0x5a) script[regs[0x59]] = value;
            if (reg == 0x82) value = (value & 0xe0) | ((value & 0xe0) ? 0x0e : 0);  // VMMC1 DEV_GRP.
        }
        regs[reg] = value;
        return true;
    }

    uint8_t receive(uint64_t now) override {
        advance(now);
        const uint8_t reg = pointers[slave]++;
        auto& regs = banks[slave];
        if (slave == 1 && (reg == 0x81 || reg == 0x82)) return primary(reg == 0x82);
        if (slave == 3 && reg == 0x5a) return script[regs[0x59]];
        if (slave == 2 && reg >= keypadMatrix && reg < keypadMatrix + 8) {
            const unsigned row = reg - keypadMatrix;
            return groundedRows & (1u << row) ? 0xff : matrix[row];
        }
        if (slave == 2 && (reg == keypadStatus || reg == keypadStatus + 2) && (regs[keypadSih] & 4)) {
            const uint8_t result = regs[reg];
            regs[reg] = 0;
            return result;
        }
        const uint8_t value = regs[reg];
        if (slave == 2 && (reg == 0x61 || reg == 0x63) && (regs[0x67] & 4)) regs[reg] = 0;
        if (slave == 3 && (reg == 0x2e || reg == 0x30) && (regs[0x35] & 4)) regs[reg] = 0;
        return value;
    }

    void advance(uint64_t now) {
        if (adcFinish <= now) {
            adcFinish = UINT64_MAX;
            auto& adc = banks[2];
            const unsigned select = adc[6 + adcChannel * 4] | (adc[7 + adcChannel * 4] << 8);
            // ADCIN0, ADCIN4 and ADCIN12 give 25 C, 1320 mAh and 3.86 V.
            constexpr std::array<unsigned, 16> readings{68, 0, 0, 0, 473, 0, 0, 0, 0, 0, 0, 0, 658, 0, 0, 0};
            for (unsigned channel = 0; channel < readings.size(); ++channel) {
                if (!(select & (1u << channel))) continue;
                const unsigned result = (channel == 2 ? jackAdc : channel == 12 ? batteryAdc : readings[channel]) << 6;
                adc[0x37 + channel * 2] = result;
                adc[0x38 + channel * 2] = result >> 8;
            }
            adc[0x12 + adcChannel] = 2;
            adc[0x61] |= 1u << (adcChannel + 1);
            adc[0x63] |= 1u << (adcChannel + 1);
        }
        if (watchdog <= now) {
            watchdog = UINT64_MAX;
            powered = false;
        }
    }

    void setPowerButton(bool pressed) {
        auto& power = banks[3];
        const uint8_t edge = pressed ? 2 : 1;
        if (bool(power[0x45] & 1) == pressed) return;
        power[0x45] = (power[0x45] & ~1u) | pressed;
        if (power[0x33] & edge) {
            power[0x2e] |= 1;
            power[0x30] |= 1;
        }
    }

    bool setKey(unsigned code, bool pressed) {
        // Each entry is a column, with the eight TWL4030 row positions in order.
        static constexpr uint16_t keyCodes[8][8] = {
            {16, 17, 18, 19, 20, 21, 22, 23}, {24, 32, 52, 47, 108, 0, 0, 65},
            {25, 33, 103, 48, 106, 0, 0, 66}, {51, 34, 28, 49, 0, 0, 0, 0},
            {14, 35, 0, 50, 29, 0, 0, 0}, {0, 36, 44, 57, 100, 0, 0, 0},
            {30, 37, 45, 0, 42, 0, 0, 0}, {31, 38, 46, 105, 0, 0, 0, 0},
        };
        if (!code) return false;
        // The two Space switches share a Linux code. Use the first for host input.
        for (unsigned col = 0; col < 8; ++col)
            for (unsigned row = 0; row < 8; ++row)
                if (code == keyCodes[col][row]) {
                    driveKey(matrix[row], 1u << col, pressed);
                    return true;
                }

        unsigned row;
        switch (code) {
            case 67: row = 2; break;
            case 68: row = 4; break;
            case 87: row = 5; break;
            default: return false;
        }
        driveKey(groundedRows, 1u << row, pressed);
        return true;
    }

    void setVoltage(unsigned slaveAddress, unsigned reg, uint8_t selector) {
        if (slaveAddress == 0x12 && reg < voltage.size()) voltage[reg] = selector & 0x7f;
    }

    uint64_t deadline() const { return std::min(adcFinish, watchdog); }
    bool irq() const { return primary(false) != 0; }
    bool powerOn() const { return powered; }
    void setJackAdc(unsigned value) { jackAdc = value; }
    void setUsbVbus(bool present) {
        auto& power = banks[3];
        if (bool(power[0x45] & 0x80) == present) return;
        power[0x45] = (power[0x45] & 0x7f) | (present ? 0x80 : 0);
        if (power[0x33] & (present ? 0x20 : 0x10)) {
            power[0x2e] |= 1u << 2;
            power[0x30] |= 1u << 2;
        }
    }

    void setBatteryAdc(unsigned reading) { batteryAdc = reading; }

    int vibrationPwm() const {
        const auto& audio = banks[1];
        if (!(audio[1] & 2) || !(audio[0x3a] & 0x10) || (audio[0x45] & 0x11) != 1) return 0;
        const unsigned pwm = (256 - audio[0x46]) & 0xff;
        return audio[0x45] & 2 ? -int(pwm) : int(pwm);
    }

    bool speakerEnabled() const { return (banks[1][0x9b] & banks[1][0x9e]) & 0x80; }

private:
    friend struct ::Omap3430SnapshotCodec;
    static constexpr unsigned keypadControl = 0xd2, keypadMatrix = 0xdb, keypadStatus = 0xe3;
    static constexpr unsigned keypadMask = 0xe4, keypadEdges = 0xe8, keypadSih = 0xe9;

    void driveKey(uint8_t& bits, unsigned mask, bool pressed) {
        if (bool(bits & mask) == pressed) return;
        if (pressed) bits |= mask;
        else bits &= ~mask;
        auto& keypad = banks[2];
        if ((keypad[keypadControl] & 0x41) != 0x41 ||
            !(keypad[keypadEdges] & (pressed ? 2 : 1))) return;
        for (unsigned status : {keypadStatus, keypadStatus + 2})
            if (!(keypad[keypadSih] & 2) || !(keypad[status + 1] & 1)) keypad[status] |= 1;
    }

    uint8_t primary(bool second) const {
        uint8_t sources = 0;
        const unsigned adcOffset = second ? 0x63 : 0x61, powerOffset = second ? 0x30 : 0x2e;
        const unsigned kpOffset = keypadStatus + (second ? 2 : 0);
        if (banks[2][kpOffset] & ~banks[2][kpOffset + 1]) sources |= 1u << 1;
        if (banks[2][adcOffset] & ~banks[2][adcOffset + 1]) sources |= 1u << 3;
        if (banks[3][powerOffset] & ~banks[3][powerOffset + 1]) sources |= 1u << 5;
        return sources;
    }

    static uint8_t bcd(unsigned value) { return ((value / 10) << 4) | (value % 10); }
    static int fromBcd(uint8_t value) { return 10 * (value >> 4) + (value & 15); }

    void latchTime(uint64_t now) {
        auto& rtc = banks[3];
        const time_t seconds = rtcEpoch + (now - rtcAnchor) / hz;
        std::tm broken{};
        if (!gmtime_r(&seconds, &broken)) return;
        rtc[0x1c] = bcd(broken.tm_sec);
        rtc[0x1d] = bcd(broken.tm_min);
        rtc[0x1e] = bcd(broken.tm_hour);
        rtc[0x1f] = bcd(broken.tm_mday);
        rtc[0x20] = bcd(broken.tm_mon + 1);
        rtc[0x21] = bcd(broken.tm_year % 100);
        rtc[0x22] = bcd(broken.tm_wday);
    }

    void loadTime(uint64_t now) {
        auto& rtc = banks[3];
        std::tm broken{};
        broken.tm_sec = fromBcd(rtc[0x1c]);
        broken.tm_min = fromBcd(rtc[0x1d]);
        broken.tm_hour = fromBcd(rtc[0x1e]);
        broken.tm_mday = fromBcd(rtc[0x1f]);
        broken.tm_mon = fromBcd(rtc[0x20]) - 1;
        broken.tm_year = fromBcd(rtc[0x21]) + 100;
        rtcEpoch = timegm(&broken);
        rtcAnchor = now;
    }

    const uint32_t hz;
    std::array<std::array<uint8_t, 256>, 4> banks{};
    std::array<uint8_t, 4> pointers{};
    std::array<uint8_t, 8> matrix{};
    uint8_t groundedRows = 0;
    std::array<uint8_t, 2> voltage{};
    std::array<uint8_t, 256> script{};
    time_t rtcEpoch = 1293840000;  // 2011-01-01 00:00 UTC.
    uint64_t rtcAnchor = 0, adcFinish = UINT64_MAX, watchdog = UINT64_MAX;
    unsigned slave = 0, adcChannel = 0, jackAdc = 0, batteryAdc = 658;
    bool firstByte = false, powered = true;
};

class Tpa6130a2 final : public I2cTarget {
public:
    void setPower(bool enabled) {
        if (enabled && !powered) regs = {0, 0, 0xc0, 0, 1};
        powered = enabled;
    }

    bool select(unsigned address, bool write) override {
        if (!powered || address != 0x60) return false;
        firstByte = write;
        return true;
    }

    bool send(uint8_t value, uint64_t) override {
        if (firstByte) {
            pointer = value;
            firstByte = false;
            return true;
        }
        const unsigned reg = pointer++;
        if (reg == 1) regs[1] = value & (value & 1 ? 0x31 : 0xf1);
        if (reg == 2) regs[2] = value;
        if (reg == 3) regs[3] = value & 3;
        return true;
    }

    uint8_t receive(uint64_t) override {
        const unsigned reg = pointer++;
        return reg < regs.size() ? regs[reg] : 0;
    }

    int16_t output(unsigned channel, int16_t sample) const {
        const unsigned enable = 0x80 >> channel;
        const unsigned highZ = 2 >> channel;
        if (!powered || (regs[1] & 1) || !(regs[1] & enable) ||
            (regs[2] & enable) || (regs[3] & highZ)) return 0;
        static const auto gain = [] {
            struct Range { unsigned first; int level, step; };
            constexpr Range ranges[]{{0, -5950, 600}, {2, -5000, 250}, {4, -4550, 160},
                {6, -4140, 190}, {8, -3650, 120}, {10, -3330, 160}, {12, -3040, 180},
                {14, -2710, 110}, {21, -1960, 74}, {38, -720, 45}, {64, 0, 0}};
            std::array<int, 64> result{};
            for (unsigned i = 0; i + 1 < std::size(ranges); ++i)
                for (unsigned j = ranges[i].first; j < ranges[i + 1].first; ++j) {
                    const int level = ranges[i].level + int(j - ranges[i].first) * ranges[i].step;
                    result[j] = std::lround(32768 * std::pow(10.0, level / 2000.0));
                }
            return result;
        }();
        return std::clamp(sample * gain[regs[2] & 0x3f] / 32768, -32768, 32767);
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    std::array<uint8_t, 5> regs{};
    uint8_t pointer = 0;
    bool powered = false, firstByte = false;
};

// BQ24150A charge controller.
class Bq24150a final : public I2cTarget {
public:
    bool select(unsigned address, bool write) override {
        if (address != 0x6b) return false;
        first = write;
        return true;
    }

    bool send(uint8_t value, uint64_t) override {
        if (first) {
            pointer = value & 7;
            first = false;
            return true;
        }
        const auto reg = pointer;
        first = true;
        switch (reg) {
            case 0: regs[0] = value & 0x40; break;
            case 1: case 2: regs[reg] = value; break;
            case 4:
                if (value & 0x80) regs = defaults;
                else regs[reg] = value | 0x80;
                break;
        }
        return true;
    }

    uint8_t receive(uint64_t) override {
        const auto reg = pointer++;
        if (!reg) return regs[0] | (currentLimit() ? (full ? 0x20 : 0x10) : 0);
        return reg < regs.size() ? regs[reg] : 0xff;
    }

    void setInputLimit(unsigned mA) { inputLimit = mA; }
    void setFull(bool value) { full = value; }

    unsigned currentLimit() const {
        constexpr std::array<unsigned, 4> current{100, 500, 800, 1500};
        return (regs[1] & 7) ? 0 : std::min(inputLimit, current[regs[1] >> 6]);
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    // Status, control, voltage, TI part/revision, charge and termination current.
    static constexpr std::array<uint8_t, 5> defaults{0x40, 0x30, 0x0a, 0x49, 0x89};
    std::array<uint8_t, 5> regs = defaults;
    unsigned inputLimit = 0;
    bool full = false;
    uint8_t pointer = 0;
    bool first = false;
};

// A learned 1320 mAh BL-5J pack.
class Bq27200 final : public I2cTarget {
public:
    Bq27200() { setPack(80, 3860, -120); }

    void setPack(unsigned percent, unsigned millivolts, int milliamps) {
        constexpr unsigned capacity = 1320 * 20000 / 3570;
        const unsigned remaining = capacity * std::min(percent, 100u) / 100;
        const unsigned current = unsigned(milliamps < 0 ? -milliamps : milliamps) * 20000 / 3570;
        const unsigned minutesRemaining = milliamps < 0 ? 60 * remaining / current : 0xffff;
        const unsigned minutesToFull = milliamps > 0 ? 60 * (capacity - remaining) / current : 0xffff;
        setWord(0x06, 1193);
        setWord(0x08, millivolts);
        registers[0x0a] = (milliamps > 0 ? 0x80 : 0) | (percent >= 100 ? 0x20 : 0);
        registers[0x0b] = registers[0x2c] = std::min(percent, 100u);
        setWord(0x0c, remaining);
        setWord(0x0e, remaining);
        setWord(0x10, remaining);
        setWord(0x12, capacity);
        setWord(0x14, current);
        setWord(0x16, minutesRemaining);
        setWord(0x18, minutesToFull);
        setWord(0x1a, current);
        setWord(0x1c, minutesRemaining);
        setWord(0x1e, current);
        setWord(0x20, minutesRemaining);
        setWord(0x26, minutesRemaining);
        registers[0x76] = capacity >> 8;
    }

    bool select(unsigned address, bool write) override {
        if (address != 0x55) return false;
        firstByte = write;
        dataWritten = false;
        highByteReady = false;
        return true;
    }

    bool send(uint8_t value, uint64_t) override {
        if (firstByte) {
            if (value >= registers.size()) return false;
            pointer = value;
            firstByte = false;
            return true;
        }
        if (dataWritten || (pointer != 2 && pointer != 3)) return false;
        registers[pointer++] = value;
        dataWritten = true;
        return true;
    }

    uint8_t receive(uint64_t) override {
        if (highByteReady) {
            highByteReady = false;
            return highByte;
        }
        const uint8_t value = registers[pointer];
        highByteReady = (pointer & 1) == 0;
        if (highByteReady) highByte = registers[pointer + 1];
        pointer = (pointer + (highByteReady ? 2 : 1)) & 0x7f;
        return value;
    }

private:
    friend struct ::Omap3430SnapshotCodec;
    void setWord(unsigned reg, unsigned value) {
        registers[reg] = value;
        registers[reg + 1] = value >> 8;
    }

    std::array<uint8_t, 128> registers{};
    uint8_t pointer = 0, highByte = 0;
    bool firstByte = false, dataWritten = false, highByteReady = false;
};

class I2c {
public:
    bool connect(I2cTarget& target) {
        auto slot = std::find(targets.begin(), targets.end(), nullptr);
        if (slot == targets.end()) return false;
        *slot = &target;
        return true;
    }

    bool access(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        if (offset >= sizeof(regs) || (offset & 3)) return false;
        switch (offset) {
            case 0x00: if (!write) value = 0x3c; return true;
            case 0x08: if (write) latched &= ~value; else value = status(); return true;
            case 0x10: if (!write) value = 1; return true;
            case 0x18:
                if (write) count = value;
                else value = count;
                return true;
            case 0x1c:
                if (!active || write != output()) { if (!write) value = 0; return true; }
                if (write) {
                    if (!peer->send(value, now)) {
                        active = false;
                        busy = !stop;
                        latched |= 2;
                        return true;
                    }
                } else value = peer->receive(now);
                if (!--count) finish();
                return true;
            case 0x20:
                if (write && (value & 2)) {
                    regs.fill(0);
                    latched = count = 0;
                    active = busy = false;
                    value &= ~2u;
                }
                break;
            case 0x24:
                if (write) {
                    regs[0x24 / 4] = value & ~3u;
                    if (!(value & (1u << 15))) {
                        active = busy = false;
                        latched = 0;
                    } else if (value & 1) {
                        latched = 0;
                        peer = nullptr;
                        for (auto* target : targets) {
                            if (!target || !target->select(regs[0x2c / 4] & 0x3ff, output())) continue;
                            peer = target;
                            break;
                        }
                        active = peer != nullptr;
                        busy = active;
                        stop = value & 2;
                        if (!active) latched = 2;
                        else if (!count) finish();
                    } else if (value & 2) {
                        stop = true;
                        if (!active) busy = false;
                    }
                } else value = regs[0x24 / 4];
                return true;
            case 0x40:
                if (!write) {
                    const unsigned available = std::min<unsigned>(count, 8);
                    value = active ? available << (output() ? 0 : 8) : 0;
                }
                return true;
        }
        if (write) regs[offset / 4] = value;
        else value = regs[offset / 4];
        return true;
    }

    bool irq() const { return (status() & regs[1]) != 0; }

private:
    friend struct ::Omap3430SnapshotCodec;
    bool output() const { return regs[0x24 / 4] & (1u << 9); }
    unsigned status() const {
        unsigned ready = 0;
        if (active) {
            const unsigned threshold = (((regs[0x14 / 4] >> (output() ? 0 : 8)) & 0x3f) + 1);
            if (output()) ready = count >= threshold ? 1u << 4 : 1u << 14;
            else ready = count >= threshold ? 1u << 3 : 1u << 13;
        }
        return latched | ready | (busy ? 1u << 12 : 0);
    }

    void finish() {
        active = false;
        busy = !stop;
        latched |= 1u << 2;
    }

    std::array<I2cTarget*, 10> targets{};
    I2cTarget* peer = nullptr;
    std::array<uint32_t, 17> regs{};
    uint16_t count = 0, latched = 0;
    bool active = false, busy = false, stop = false;
};

}  // namespace omap3430

#endif
