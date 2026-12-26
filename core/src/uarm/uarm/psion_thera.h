#ifndef FROND_PSION_THERA_H
#define FROND_PSION_THERA_H

#include <array>
#include <cstdint>
#include <functional>

#include "revo_eeprom.h"

class PsionThera {
   public:
    static constexpr uint32_t base = 0x10000000, size = 0x80;
    static constexpr uint64_t series7AdcConversionNs = (16 * 1'000'000'000ull + 1'843'199) / 1'843'200;
    explicit PsionThera(const RevoEepromContents& contents, uint64_t conversionNs = series7AdcConversionNs)
        : eeprom(contents), adcConversionNs(conversionNs) { reset(); }

    void reset();
    bool access(unsigned offset, unsigned width, bool write, uint32_t& value);
    void advance(uint64_t ns);
    uint64_t nsToEvent() const;
    void setKey(unsigned column, unsigned row, bool down);
    void setPen(bool down, unsigned x, unsigned y);
    void setPower(uint16_t main, uint16_t backup, bool mains, bool batteryLow);
    bool keyDown(unsigned column, unsigned row) const;
    bool keyIrq() const;
    unsigned backlightLevel() const { return syscon & 8 ? backlight & 31 : 0; }
    unsigned contrast() const { return bias & 31; }
    bool codecPowered() const { return ports[0][2] & 4; }
    uint32_t codecGain() const;
    uint16_t codecTransfer(uint16_t tx, const std::function<int16_t()>& capture, int32_t& speakerLevel);
    void resetCodecPhase();
    // The speaker is on PC0, the output of the first frequency generator.
    uint16_t buzzerDivisor() const { return frequency[0]; }
    bool buzzerLevel() const { return ports[0][2] & 1; }
    // The unmasked interrupts waiting: the status bits, then the two cards' IREQ from bit 16.
    uint32_t irqSources() const {
        const unsigned enabledCards = (eeData >> 4) & (eeData >> 6);
        return uint32_t(pending & mask) | (enabledCards & cardIreq) << 16;
    }
    bool irq() const { return irqSources(); }
    uint16_t pcmciaControl() const { return pcmcia; }
    bool cardPowered(unsigned slot) const { return ports[0][2] & (0x10u << slot); }
    void setCardPins(unsigned slot, bool present, bool ready, bool irq);
    template <class A> void state(A& a) {
        a.DoBuffer(keyboard.data(), keyboard.size()).Do8(cardIreq).Require(cardIreq < 4, "Thera card IREQ");
        for (auto& bank : ports) a.DoBuffer(bank, 4);
        for (auto& t : timer) {
            a.Do16(t.reload).Do16(t.count).Do16(t.control).Do64(t.remainder);
            a.Require(t.remainder < 1000000000, "Thera timer phase");
        }
        a.Do16(syscon).Do16(ssp).Do16(eeControl).Do16(eeData).Do16(adc).Do16(bias).Do16(backlight);
        a.DoBuffer16(frequency, 2).Do16(pending).Do16(mask).Do16(edge).Do16(pcmcia).Do16(columns);
        a.Do16(codecVolume).Do16(spiStatus).Do16(converterControl).Do16(spiData).Do16(spiFunction).Do16(spiCommand);
        a.Do16(x).Do16(y).Do16(mainBattery).Do16(backupBattery).Do32(codecAttenuation).Do64(adcLeft);
        uint16_t mic = uint16_t(microphoneWord);
        a.Do16(mic).DoBool(nextPlaybackNegative);
        if constexpr (A::loading) microphoneWord = int16_t(mic);
        a.Require(x < 4096 && y < 4096 && mainBattery < 4096 && backupBattery < 4096 &&
                  codecAttenuation < 8 && adcLeft <= adcConversionNs, "Thera ADC or codec");
    }

   private:
    struct Timer {
        uint16_t reload = 0, count = 0, control = 0;
        uint64_t remainder = 0;
        uint32_t hz() const { return control & 4 ? 14'400 : 3'686'400; }
        bool running() const { return control & 1; }
        uint64_t ticksToMatch() const { return count ? count : 65536; }
    };

    uint8_t selectedColumns() const;
    uint8_t keyRows() const;
    void portB(unsigned pin, bool high);
    void spi(unsigned function);

    RevoEepromContents eeprom;
    uint64_t adcConversionNs;
    std::array<uint8_t, 8> keyboard{};
    uint8_t ports[4][4]{}, cardIreq = 0;
    Timer timer[2]{};
    uint16_t syscon = 0, ssp = 0, eeControl = 0, eeData = 0, adc = 0;
    uint16_t bias = 0, backlight = 0, frequency[2]{}, pending = 0, mask = 0, edge = 0;
    uint16_t pcmcia = 0, columns = 0, codecVolume = 0, spiStatus = 0;
    uint16_t converterControl = 0, spiData = 0, spiFunction = 0, spiCommand = 0;
    uint16_t x = 2048, y = 2048;
    uint16_t mainBattery = 3100, backupBattery = 3100;
    unsigned codecAttenuation = 0;
    int16_t microphoneWord = 0;
    bool nextPlaybackNegative = false;
    uint64_t adcLeft = 0;
    void completeAdc();
};

#endif
