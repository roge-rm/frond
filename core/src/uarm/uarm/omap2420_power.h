#ifndef FROND_OMAP2420_POWER_H
#define FROND_OMAP2420_POWER_H

#include "helen_keyboard.h"
#include "omap2420_audio.h"
#include "omap2420_camera.h"
#include "omap2420_input.h"
#include "omap2420_radio.h"

#include <algorithm>
#include <array>
#include <cstdint>

// Menelaus register defaults for the N8x0 boot regulators (TI SWPS021D, table 11-2).
class NokiaN8x0Menelaus {
public:
    static constexpr unsigned address = 0x72;

    void startWrite() { expectingIndex = true; }

    bool slotPowered(unsigned slot) const {
        return (registers[0x38] & (1u << slot)) && (registers[slot == 0 ? 0x10 : 0x09] & 3);
    }

    bool cameraPowered() const { return (registers[0x0c] & 3) && (registers[0x0d] & 3); }

    void setCover(unsigned slot, bool open) {
        const auto bit = uint8_t(1u << slot);
        const uint8_t old = registers[0x39];
        registers[0x39] = (old & ~bit) | (open ? 0 : bit);
        if (old != registers[0x39]) registers[0x19] |= bit;
    }

    // The E90 routes the switch to GPIO33 and Menelaus slot 0. Its interrupt goes to GPIO60.
    void updateE90CardPins(std::array<omap2420::Gpio, 4>& gpio, bool switchHigh) {
        setCover(0, !switchHigh);
        gpio[1].set(33 - 32, switchHigh);
        gpio[1].set(60 - 32, !irq());
    }

    // The switch as it was at power on is no change.
    void startE90CardPins(std::array<omap2420::Gpio, 4>& gpio, bool switchHigh) {
        setCover(0, !switchHigh);
        registers[0x19] &= ~1;
        updateE90CardPins(gpio, switchHigh);
    }

    bool irq() const {
        return (registers[0x19] & ~registers[0x17]) || (registers[0x1a] & ~registers[0x18]);
    }

    void send(uint8_t value) {
        if (expectingIndex) {
            index = value;
            expectingIndex = false;
            return;
        }
        const unsigned reg = index++;
        switch (reg) {
            case 0x00: case 0x01: case 0x14: case 0x19: case 0x1a: case 0x1e: case 0x22: case 0x39:
                break;
            case 0x1b: registers[0x19] &= ~value; break;
            case 0x1c: registers[0x1a] &= ~value; break;
            default: if (reg < registers.size()) registers[reg] = value; break;
        }
    }

    uint8_t receive() {
        const unsigned reg = index++;
        return reg < registers.size() ? registers[reg] : 0;
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    std::array<uint8_t, 0x3b> registers = [] {
        std::array<uint8_t, 0x3b> regs{};
        regs[0x01] = 0x22;
        regs[0x02] = 0x0c;
        regs[0x03] = 0x05;
        regs[0x04] = 0x02;
        regs[0x05] = 0x0c;
        regs[0x06] = 0x03;
        regs[0x07] = 0x33;
        regs[0x08] = 0x03;
        regs[0x0a] = 0x95;
        regs[0x0b] = 0x7e;
        regs[0x0c] = 0x03;
        regs[0x0d] = 0x03;
        regs[0x15] = 0x81; // CLK32K_GOOD after start-up.
        regs[0x16] = 0x09;
        regs[0x17] = 0xff;
        regs[0x18] = 0x0f;
        regs[0x1d] = 0x07;
        regs[0x26] = regs[0x27] = regs[0x2d] = regs[0x2e] = 1;
        regs[0x28] = regs[0x29] = regs[0x2f] = 4;
        regs[0x39] = 0x0f; // Card-cover inputs are high with both covers closed.
        regs[0x3a] = 5;
        return regs;
    }();
    uint8_t index = 0;
    bool expectingIndex = false;
};

class NokiaN8x0Tmp105 {
public:
    static constexpr unsigned address = 0x48;

    void setTemperature(int milliCelsius) {
        const auto sample = std::clamp(milliCelsius, -55000, 125000) * 16 / 1000;
        temperature = static_cast<uint16_t>(sample * 16);
        compare();
    }
    void start(bool write) {
        selecting = write;
        highByte = true;
    }
    void send(uint8_t value) {
        if (selecting) {
            index = value & 3;
            selecting = false;
            return;
        }
        if (index == 1) config = value & 0x7f;
        if (index >= 2) {
            auto& limit = limits[index - 2];
            if (highByte) limit = (limit & 0x00ff) | (uint16_t(value) << 8);
            else limit = (limit & 0xff00) | (value & 0xf0);
            highByte = !highByte;
        }
        compare();
    }
    uint8_t receive() {
        if (index == 1) return config;
        const uint16_t word = index == 0 ? temperature : limits[index - 2];
        const uint8_t result = highByte ? word >> 8 : word;
        highByte = !highByte;
        if (index == 0 && (config & 2)) alert = false;
        return result;
    }
    bool level() const { return alert == bool(config & 4); }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    void compare() {
        if ((config & 1) == 0) {
            if (int16_t(temperature) >= int16_t(limits[1])) alert = true;
            if (int16_t(temperature) < int16_t(limits[0])) alert = false;
        }
    }
    uint16_t temperature = 25 << 8;
    std::array<uint16_t, 2> limits{75 << 8, 80 << 8};
    uint8_t config = 0, index = 0;
    bool selecting = false, highByte = true, alert = false;
};

class NokiaN810Tsl2563 {
public:
    static constexpr unsigned address = 0x39;

    void setLight(uint16_t broad, uint16_t infrared) {
        samples = {broad, infrared};
        updateAlert();
    }
    void startWrite() { selecting = true; }
    void send(uint8_t value) {
        if (selecting) {
            index = value & 15;
            if (value & 0x40) alert = false;
            selecting = false;
        } else {
            if (index <= 6) {
                registers[index++] = value;
                updateAlert();
            }
        }
    }
    uint8_t receive() {
        const unsigned reg = index++ & 15;
        if (reg == 0x0a) return 0x51;
        if (reg < 0x0c) return registers[reg];
        return powered() ? sample((reg - 0x0c) / 2) >> (8 * (reg & 1)) : 0;
    }
    bool irq() const { return alert; }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    bool powered() const { return (registers[0] & 3) == 3; }
    unsigned sample(unsigned channel) const {
        const unsigned integration = registers[1] & 3;
        const unsigned shift = (integration == 2 ? 0 : integration == 1 ? 2 : 5) +
                               ((registers[1] & 0x10) ? 0 : 4);
        return samples[channel] >> shift;
    }
    void updateAlert() {
        if (powered() && (registers[6] & 0x30) == 0x10) {
            const unsigned low = registers[2] | (registers[3] << 8);
            const unsigned high = registers[4] | (registers[5] << 8);
            const unsigned broad = sample(0);
            if (broad < low || broad > high) alert = true;
        }
    }
    std::array<uint8_t, 16> registers{0, 2, 0, 0, 0xff, 0xff};
    std::array<uint16_t, 2> samples{2048, 512};
    unsigned index = 0;
    bool selecting = false, alert = false;
};

class Omap2420I2c {
public:
    explicit Omap2420I2c(bool hasMenelaus = false) : hasMenelaus(hasMenelaus) {}
    void attachCodec(NokiaN810Aic33* device) { codec = device; }
    void attachE90Keyboard(HelenKeyboard* device) { e90Keyboard = device; }
    void attachKeyboard(NokiaN810Keyboard* device) { keyboard = device; }
    void attachTemperature(NokiaN8x0Tmp105* device) { temperature = device; }
    void attachLight(NokiaN810Tsl2563* device) { light = device; }
    void attachRadio(NokiaN800Tea5761* device) { radio = device; }
    void attachCamera(NokiaN8x0Tcm825x* device) { camera = device; }
    NokiaN8x0Menelaus& power() { return menelaus; }

    bool access(unsigned offset, unsigned size, bool write, uint32_t& value) {
        if (offset >= 0x40 || (offset & 3) || (size != 1 && size != 2 && size != 4)) return false;
        switch (offset) {
            case 0x00: if (!write) value = 0x34; break; // REV
            case 0x04: readWrite(ie, write, value); break;
            case 0x08:
                if (write) latched &= ~value;
                else value = status();
                break;
            case 0x0c: if (!write) value = 0; break; // IV is unused on this revision.
            case 0x10: if (!write) value = resetDone; break;
            case 0x18: readWrite(count, write, value); break;
            case 0x1c: transfer(write, value, size == 1 ? 1 : 2); break;
            case 0x20:
                if (write && (value & 2)) resetController();
                if (write) regs[offset / 4] = value & ~2u;
                else value = regs[offset / 4];
                break;
            case 0x24:
                if (write) controlWrite(value);
                else value = control;
                break;
            case 0x2c: readWrite(slaveAddress, write, value); break;
            default: readWrite(regs[offset / 4], write, value); break;
        }
        return true;
    }

    bool irq() const { return (status() & ie & 0x1f) != 0; }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    static constexpr uint16_t receiveReady = 1u << 3, transmitReady = 1u << 4;
    static constexpr uint16_t busBusy = 1u << 12, accessReady = 1u << 2, nack = 1u << 1;
    static constexpr uint16_t enabled = 1u << 15, master = 1u << 10, transmitting = 1u << 9;
    static constexpr uint16_t start = 1u << 0, stop = 1u << 1;

    static void readWrite(uint16_t& reg, bool write, uint32_t& value) {
        if (write) reg = value;
        else value = reg;
    }

    uint16_t status() const {
        // DATA advances the transfer. The driver's status acknowledgements may precede DATA.
        const uint16_t prepared = active ? (control & transmitting ? transmitReady : receiveReady) : 0;
        return latched | prepared | (busy ? busBusy : 0);
    }

    void resetController() {
        regs.fill(0);
        control = ie = latched = count = slaveAddress = 0;
        active = busy = resetDone = false;
    }

    void controlWrite(uint16_t value) {
        control = value & ~(start | stop);
        if (!(value & enabled)) {
            active = busy = false;
            latched = 0;
            return;
        }
        resetDone = true;
        if (!(value & start)) {
            if (value & stop) active = busy = false;
            return;
        }
        if (!(value & master)) return;
        latched = 0;
        active = busy = false;
        selectedKeyboard = keyboard && slaveAddress == NokiaN810Keyboard::address;
        selectedE90Keyboard = e90Keyboard && slaveAddress == HelenKeyboard::address &&
                              !e90Keyboard->inReset && !(control & transmitting);
        selectedCodec = codec && slaveAddress == NokiaN810Aic33::address;
        selectedTemperature = temperature && slaveAddress == NokiaN8x0Tmp105::address;
        selectedLight = light && slaveAddress == NokiaN810Tsl2563::address;
        selectedRadio = radio && radio->present() && slaveAddress == NokiaN800Tea5761::address;
        selectedCamera = camera && camera->present() && slaveAddress == NokiaN8x0Tcm825x::address;
        if (!selectedKeyboard && !selectedE90Keyboard && !selectedCodec && !selectedTemperature &&
            !selectedLight && !selectedRadio && !selectedCamera &&
            !(hasMenelaus && slaveAddress == NokiaN8x0Menelaus::address)) {
            latched = nack;
            return;
        }
        stopAfterTransfer = value & stop;
        if (selectedKeyboard) {
            if (control & transmitting) keyboard->startWrite();
            else keyboard->startRead();
        } else if (selectedTemperature) {
            temperature->start(control & transmitting);
        } else if (selectedRadio) {
            radio->start();
        } else if (control & transmitting) {
            if (selectedCamera) camera->startWrite();
            else if (selectedCodec) codec->startWrite();
            else if (selectedLight) light->startWrite();
            else menelaus.startWrite();
        }
        if (!count) {
            finish();
            return;
        }
        active = busy = true;
    }

    void transfer(bool write, uint32_t& value, unsigned width) {
        if (!write) value = 0;
        if (!active || write != bool(control & transmitting)) return;
        if (selectedE90Keyboard && (write || e90Keyboard->inReset)) {
            active = busy = false;
            latched = nack;
            return;
        }
        const unsigned bytes = std::min<unsigned>(count, width);
        for (unsigned i = 0; i < bytes; ++i) {
            if (write) {
                const uint8_t byte = value >> (8 * i);
                if (selectedKeyboard) keyboard->send(byte);
                else if (selectedCodec) codec->send(byte);
                else if (selectedTemperature) temperature->send(byte);
                else if (selectedLight) light->send(byte);
                else if (selectedRadio) radio->send(byte);
                else if (selectedCamera) camera->send(byte);
                else menelaus.send(byte);
            } else {
                uint8_t byte;
                if (selectedKeyboard) byte = keyboard->receive();
                else if (selectedE90Keyboard) byte = e90Keyboard->read();
                else if (selectedCodec) byte = codec->receive();
                else if (selectedTemperature) byte = temperature->receive();
                else if (selectedLight) byte = light->receive();
                else if (selectedRadio) byte = radio->receive();
                else if (selectedCamera) byte = camera->receive();
                else byte = menelaus.receive();
                value |= uint32_t(byte) << (8 * i);
            }
        }
        count -= bytes;
        if (!count) finish();
    }

    void finish() {
        active = false;
        busy = !stopAfterTransfer;
        latched |= accessReady;
    }

    const bool hasMenelaus;
    NokiaN8x0Menelaus menelaus;
    NokiaN810Keyboard* keyboard = nullptr;
    HelenKeyboard* e90Keyboard = nullptr;
    bool selectedE90Keyboard = false;
    NokiaN810Aic33* codec = nullptr;
    NokiaN8x0Tmp105* temperature = nullptr;
    NokiaN810Tsl2563* light = nullptr;
    NokiaN800Tea5761* radio = nullptr;
    NokiaN8x0Tcm825x* camera = nullptr;
    bool selectedRadio = false, selectedCamera = false;
    bool selectedKeyboard = false, selectedCodec = false;
    bool selectedTemperature = false, selectedLight = false;
    std::array<uint16_t, 16> regs{};
    uint16_t control = 0, ie = 0, latched = 0, count = 0, slaveAddress = 0;
    bool active = false, busy = false, resetDone = true, stopAfterTransfer = false;
};

class NokiaN8x0Cbus {
public:
    explicit NokiaN8x0Cbus(unsigned cpuHz = 330000000) : cpuHz(cpuHz) {
        retu[0] = 0x0095; // Avilma 1.05C.
        tahvo[0] = 0x0b22; // Betty 2.2.
        retu[2] = tahvo[3] = 0xffff;
        retu[0x16] = 1 | (1u << 5) | (1u << 8); // Power button released, headset absent, battery present.
    }

    void pins(bool clock, bool select, bool hostData, uint64_t now = 0) {
        const bool rising = clock && !previousClock;
        previousClock = clock;
        if (select) {
            bits = header = 0;
            word = 0;
            output = true;
            return;
        }
        if (!rising || bits == 25) return;
        if (++bits <= 9) {
            header = (header << 1) | unsigned(hostData);
            return;
        }

        const unsigned chip = header >> 6, index = header & 31;
        if (chip != 1 && chip != 2) return;
        if (header & 32) {
            if (bits == 10) word = read(chip, index);
            output = (word >> (25 - bits)) & 1;
        } else {
            word = (word << 1) | unsigned(hostData);
            if (bits == 25) write(chip, index, word, now);
        }
    }

    void setBatteryLevel(unsigned percent) {
        batteryAdc = 267 + (std::min(percent, 100u) * (577 - 267) + 50) / 100;
    }
    void setChargerConnected(bool connected) {
        if (charger == connected) return;
        charger = connected;
        retu[0x16] = (retu[0x16] & ~(1u << 12)) | (connected ? 1u << 12 : 0);
        retu[1] |= 1u << 1;
    }
    void setPowerButton(bool held) {
        if (held == !(retu[0x16] & 1)) return;
        retu[0x16] = (retu[0x16] & ~1u) | unsigned(!held);
        retu[1] |= 1;
    }
    bool cameraPowered() const { return retuRegulators & 0x0080; }
    bool batteryCharging() const { return charger && (tahvo[8] & 1) && (tahvo[4] & 0xff); }
    bool data() const { return output; }
    bool retuIrq() const { return (retu[1] & ~retu[2]) != 0; }
    bool tahvoIrq() const { return (tahvo[1] & ~tahvo[3]) != 0; }

    uint64_t adcDeadline() const { return std::min(nextAdcSample, nextCurrentSample); }
    void advanceAdc(uint64_t now) {
        if (nextCurrentSample != UINT64_MAX && now >= nextCurrentSample) {
            nextCurrentSample = UINT64_MAX;
            const int periods = std::max<int>(1, tahvo[0x0c] & 0xff);
            const int pwm = tahvo[4] & 0xff;
            currentSample = batteryCharging() ? -std::min(32767, periods * pwm / 2) : 0;
            tahvo[1] |= 1u << 7;
        }
        if (now < nextAdcSample || nextAdcSample == UINT64_MAX) return;
        const auto period = adcPeriod();
        nextAdcSample += ((now - nextAdcSample) / period + 1) * period;
        sampleAdc((retu[8] >> 10) & 15);
        retu[1] |= 1u << 8;
    }

    void retainClock(const NokiaN8x0Cbus& previous) {
        day = previous.day;
        hour = previous.hour;
        minute = previous.minute;
        second = previous.second;
        retu[3] = previous.retu[3];
        retu[5] = previous.retu[5];
    }

    void forwardClock(uint64_t seconds) {
        if (!seconds) return;
        const uint64_t today = hour * 3600 + minute * 60 + second;
        const unsigned alarmMinute = retu[5] & 0x3f;
        const unsigned alarmHour = (retu[5] >> 8) & 0x1f;
        if (alarmHour < 24 && alarmMinute < 60) {
            const auto alarm = alarmHour * 3600 + alarmMinute * 60;
            const auto distance = alarm > today ? alarm - today : 86400 + alarm - today;
            if (seconds >= distance) retu[1] |= 1u << 5;
        }
        const auto total = today + seconds % (86400ull * 256);
        day = (day + total / 86400) & 255;
        hour = total / 3600 % 24;
        minute = total / 60 % 60;
        second = total % 60;
    }

    // Whole guest seconds since board reset.
    void advance(uint64_t seconds) {
        while (elapsedSeconds < seconds) {
            ++elapsedSeconds;
            retu[1] |= 1u << 2;
            if (++second < 60) continue;
            second = 0;
            retu[1] |= 1u << 3;
            if (++minute == 60) {
                minute = 0;
                if (++hour == 24) {
                    hour = 0;
                    day = (day + 1) & 255;
                    retu[1] |= 1u << 4;
                }
            }
            if (((hour << 8) | minute) == (retu[5] & 0x1f3f)) retu[1] |= 1u << 5;
        }
    }

private:
    friend struct Omap2420SnapshotCodec;
    friend struct Omap3430SnapshotCodec;
    uint16_t read(unsigned chip, unsigned index) const {
        if (chip == 2 && index == 0x0d) return currentSample;
        if (chip == 1 && index == 3) return (day << 8) | (retu[3] & 0x40) | second;
        if (chip == 1 && index == 4) return (hour << 8) | minute;
        return (chip == 1 ? retu : tahvo)[index];
    }

    uint64_t adcPeriod() const { return (uint64_t(retu[9] & 0xff) * cpuHz + 32767) / 32768; }

    void sampleAdc(unsigned channel) {
        const std::array<unsigned, 16> adc{0, 620, 326, charger ? 290u : 0u, 0, 0, 0, 0,
                                           batteryAdc, 0, 0, 0, 750};
        retu[8] = (channel << 10) | adc[channel];
    }

    void write(unsigned chip, unsigned index, uint16_t value, uint64_t now) {
        auto& regs = chip == 1 ? retu : tahvo;
        if (index == 1) {
            regs[1] &= ~value;
            return;
        }
        if (index == 0 || (chip == 1 && (index == 4 || index == 0x16)) || (chip == 2 && index == 2)) return;
        if (chip == 1) {
            if (index == 0x0f) retuRegulators &= ~value;
            else if (index == 0x10) retuRegulators |= value;
            if (index == 3) {
                day = 0;
                value &= 0x40;
            } else if (index == 8) {
                sampleAdc((value >> 10) & 15);
                return;
            } else if (index == 9) {
                retu[9] = value;
                const auto period = adcPeriod();
                nextAdcSample = period ? now + period : UINT64_MAX;
                return;
            } else if (index == 0x0d && (value & 1) && !(regs[index] & 1)) {
                day = hour = minute = second = 0;
            }
        }
        if (chip == 2 && index == 8 && (value & 0x80) && !(regs[index] & 0x80)) {
            const unsigned periods = std::max<unsigned>(1, tahvo[0x0c] & 0xff);
            // Model each current accumulation period as 32 ticks of the 32 kHz clock.
            nextCurrentSample = now + (uint64_t(periods) * cpuHz + 1023) / 1024;
        }
        regs[index] = value;
    }

    std::array<uint16_t, 32> retu{}, tahvo{};
    const unsigned cpuHz;
    uint64_t nextAdcSample = UINT64_MAX, nextCurrentSample = UINT64_MAX;
    uint16_t currentSample = 0, retuRegulators = 0;
    unsigned batteryAdc = 577;
    bool charger = false;
    uint64_t elapsedSeconds = 0;
    unsigned day = 0, hour = 0, minute = 0, second = 0;
    unsigned bits = 0, header = 0;
    uint16_t word = 0;
    bool previousClock = false, output = true;
};

#endif
