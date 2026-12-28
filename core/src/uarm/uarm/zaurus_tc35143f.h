#ifndef FROND_ZAURUS_TC35143F_H
#define FROND_ZAURUS_TC35143F_H

#include <algorithm>
#include <array>
#include <cstdint>

#include "ucb1200_audio.h"

namespace zaurus {

class Tc35143f {
   public:
    void reset() {
        regs = {};
        adcRemaining = 0;
        waitingForSync = false;
    }

    uint16_t access(unsigned index, bool write, uint16_t value) {
        if (index >= regs.size()) return 0;
        if (index == id) return 0x9712;
        if (!write) {
            if (index == gpio) return gpioLevels();
            if (index == touch) return regs[touch] | (penDown ? penInterrupt : 0);
            return regs[index];
        }
        switch (index) {
            case gpio:
            case direction: {
                const auto before = gpioLevels();
                regs[index] = value & gpioMask;
                gpioEdges(before);
                break;
            }
            case status: regs[status] &= ~value; break;
            case audioB:
                regs[audioB] = (value & ~ucb1200Audio::clip) | (regs[audioB] & ~value & ucb1200Audio::clip);
                break;
            case touch: regs[touch] = value & touchConfig; break;
            case adcControl: setAdcControl(value); break;
            case adcData: break;
            default: regs[index] = value; break;
        }
        return regs[index];
    }

    bool irq() const { return regs[status] != 0; }

    bool gpioOutput(unsigned pin) const {
        return pin < 10 && ((regs[gpio] & regs[direction]) & (1u << pin));
    }

    bool gpioDrivingLow(unsigned pin) const {
        return pin < 10 && ((~regs[gpio] & regs[direction]) & (1u << pin));
    }

    void setGpioInput(unsigned pin, bool high) {
        if (pin >= 10) return;
        const auto before = gpioLevels();
        const uint16_t mask = 1u << pin;
        gpioInputs = (gpioInputs & ~mask) | (high ? mask : 0);
        gpioEdges(before);
    }

    // The board maps pixels and factory calibration to the panel's raw ADC coordinates.
    void setTouch(bool down, uint16_t rawX, uint16_t rawY) {
        penX = std::min(rawX, adcMaximum);
        penY = std::min(rawY, adcMaximum);
        const bool changed = down != penDown;
        penDown = down;
        if (changed && (regs[touch] & touchMode) == 0) latchEdge(penInterrupt, down);
    }

    // AD1 is switched between the two cells by the codec GPIOs.
    void setBatteryAdc(uint16_t main, uint16_t backup, uint16_t temperature) {
        mainBattery = std::min(main, adcMaximum);
        backupBattery = std::min(backup, adcMaximum);
        batteryTemperature = std::min(temperature, adcMaximum);
    }

    uint64_t nsToEvent() const { return adcRemaining ? adcRemaining : UINT64_MAX; }

    void advance(uint64_t ns) {
        if (!adcRemaining) return;
        if (ns < adcRemaining) {
            adcRemaining -= ns;
            return;
        }
        adcRemaining = 0;
        regs[adcData] = adcValid | (adcSample() << 5);
        latchEdge(adcInterrupt, true);
    }

    bool adcWaitingForSync() const { return waitingForSync; }

    void adcSyncPulse() {
        if (!waitingForSync) return;
        waitingForSync = false;
        adcRemaining = adcConversionNs;
    }

    // Stock enables the DAC in register 7 and the ADC in register 8.
    bool headphoneEnabled() const { return regs[audioA] & 0x8000; }
    bool buzzerEnabled() const { return (regs[audioA] & 0x2000) && (regs[audioB] & 0x8000); }
    bool playbackEnabled() const { return headphoneEnabled() || buzzerEnabled(); }
    bool recordingEnabled() const { return regs[audioB] & ucb1200Audio::input; }
    bool microphoneEnabled() const { return recordingEnabled() && !(regs[audioB] & ucb1200Audio::mute); }

    int16_t playback(uint16_t sample) const {
        return playbackEnabled() ? int16_t(sample & 0xfff0) : 0;
    }

    uint16_t record(int16_t sample) {
        if (regs[audioB] & ucb1200Audio::mute) return 0;
        return ucb1200Audio::record(sample, regs[audioA], regs[audioB]);
    }

    template <class Archive> void state(Archive& a) {
        a.DoBuffer16(regs.data(), regs.size()).Do16(gpioInputs).Do16(penX).Do16(penY)
            .Do16(mainBattery).Do16(backupBattery).Do16(batteryTemperature)
            .Do64(adcRemaining).DoBool(waitingForSync).DoBool(penDown);
        a.Require((gpioInputs & ~gpioMask) == 0 && (regs[gpio] & ~gpioMask) == 0 &&
                      (regs[direction] & ~gpioMask) == 0 && (regs[touch] & ~touchConfig) == 0 &&
                      penX <= adcMaximum && penY <= adcMaximum && mainBattery <= adcMaximum &&
                      backupBattery <= adcMaximum && batteryTemperature <= adcMaximum &&
                      adcRemaining <= adcConversionNs && (!waitingForSync || !adcRemaining) &&
                      !(regs[adcControl] & adcStart) &&
                      (!(waitingForSync || adcRemaining) || (regs[adcControl] & adcEnable)),
                  "TC35143F state");
    }

   private:
    static constexpr unsigned gpio = 0, direction = 1, rising = 2, falling = 3, status = 4;
    static constexpr unsigned audioA = 7, audioB = 8, touch = 9, adcControl = 10, adcData = 11, id = 12;
    static constexpr uint16_t gpioMask = 0x03ff, touchConfig = 0x0bff, touchMode = 0x0300;
    static constexpr uint16_t adcEnable = 0x8000, adcValid = 0x8000, adcStart = 0x0080, adcSync = 1;
    static constexpr uint16_t penInterrupt = 1u << 12, adcInterrupt = 1u << 11, adcMaximum = 1023;
    // A short conversion delay, pending a measured codec clock.
    static constexpr uint64_t adcConversionNs = 80'000;

    uint16_t gpioLevels() const {
        return (regs[gpio] & regs[direction]) | (gpioInputs & ~regs[direction]);
    }

    void gpioEdges(uint16_t before) {
        const auto after = gpioLevels();
        latchEdge(after & ~before, true);
        latchEdge(before & ~after, false);
    }

    void latchEdge(uint16_t mask, bool high) { regs[status] |= mask & regs[high ? rising : falling]; }

    void setAdcControl(uint16_t value) {
        // START strobes a conversion, which continues until ADEN is cleared or it finishes.
        regs[adcControl] = value & ~adcStart;
        if (!(value & adcEnable)) {
            adcRemaining = 0;
            waitingForSync = false;
        } else if ((value & adcStart) && !adcRemaining && !waitingForSync) {
            regs[adcData] &= ~adcValid;
            waitingForSync = value & adcSync;
            adcRemaining = waitingForSync ? 0 : adcConversionNs;
        }
    }

    uint16_t adcSample() const {
        const unsigned channel = (regs[adcControl] >> 2) & 7;
        switch (channel) {
            case 0: return regs[touch] & 0x0100 ? adcMaximum : penY;
            case 2: return penX;
            case 4: return gpioOutput(9) ? batteryTemperature : 0;
            case 5: return gpioOutput(7) ? mainBattery : gpioOutput(8) ? backupBattery : 0;
            case 6: return gpioOutput(1) && penDown ? 700 : 0;
            default: return 0;
        }
    }

    std::array<uint16_t, 16> regs{};
    uint16_t gpioInputs = 0, penX = 0, penY = 0;
    uint16_t mainBattery = 660, backupBattery = 465, batteryTemperature = 250;
    uint64_t adcRemaining = 0;
    bool waitingForSync = false, penDown = false;
};

}  // namespace zaurus

#endif
