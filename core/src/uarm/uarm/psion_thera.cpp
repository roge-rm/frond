#include "psion_thera.h"

#include <algorithm>
#include <cstring>

void PsionThera::reset() {
    std::memset(ports, 0, sizeof ports);
    ports[0][1] = 0xe6;  // Inactive media change inputs and released digitiser.
    ports[0][3] = 0x3c;  // Both CD pins on each empty socket are pulled high.
    cardIreq = 0;
    timer[0] = timer[1] = {};
    syscon = ssp = eeControl = eeData = adc = bias = backlight = 0;
    frequency[0] = frequency[1] = 0;
    pending = mask = edge = pcmcia = columns = codecVolume = 0;
    // EKern treats a clear battery-sense bit as a flat battery, regardless of the ADC sample.
    spiStatus = 0x0c00;
    converterControl = spiData = spiFunction = spiCommand = 0;
    x = y = 2048;
    adcLeft = 0;
    codecAttenuation = 0;
    resetCodecPhase();
}

uint8_t PsionThera::selectedColumns() const {
    if (columns & 8) return 1u << (columns & 7);
    return columns & 7 ? 0 : 0xff;
}

uint8_t PsionThera::keyRows() const {
    uint8_t rows = 0;
    const auto selected = selectedColumns();
    for (unsigned column = 0; column < keyboard.size(); ++column)
        if (selected & (1u << column)) rows |= keyboard[column];
    return rows;
}

bool PsionThera::keyIrq() const { return keyRows() != 0; }

bool PsionThera::keyDown(unsigned column, unsigned row) const {
    return column < keyboard.size() && row < 8 && (keyboard[column] & (1u << row));
}

void PsionThera::setKey(unsigned column, unsigned row, bool down) {
    if (column >= keyboard.size() || row >= 8) return;
    if (down) keyboard[column] |= 1u << row;
    else keyboard[column] &= ~(1u << row);
}

void PsionThera::portB(unsigned pin, bool high) {
    const uint8_t bit = 1u << pin;
    const bool old = ports[0][1] & bit;
    if (old == high) return;
    if (edge & (1u << (high ? pin : pin + 8))) pending |= 1u << (pin + 8);
    if (high) ports[0][1] |= bit;
    else ports[0][1] &= ~bit;
}

void PsionThera::setCardPins(unsigned slot, bool present, bool ready, bool irq) {
    // ECust uses Port D's CD pairs and Port B's card status and interrupt inputs.
    const uint8_t detect = 3u << (2 + 2 * slot);
    const bool previous = (ports[0][3] & detect) == 0;
    const unsigned status = 6 - slot;
    if (previous != present) portB(status, false);
    portB(status, true);
    const uint16_t bit = 1u << slot;
    cardIreq = (cardIreq & ~bit) | (irq ? bit : 0);
    eeData = (eeData & ~bit) | (ready ? bit : 0);
    ports[0][3] = (ports[0][3] & ~detect) | (present ? 0 : detect);
}

void PsionThera::setPen(bool down, unsigned rawX, unsigned rawY) {
    x = std::min(rawX, 4095u);
    y = std::min(rawY, 4095u);
    portB(7, !down);
}

void PsionThera::setPower(uint16_t main, uint16_t backup, bool mains, bool batteryLow) {
    mainBattery = std::min<uint16_t>(main, 4095);
    backupBattery = std::min<uint16_t>(backup, 4095);
    spiStatus = (spiStatus & ~0x0c00) | (mains ? 0x0400 : 0) | (batteryLow ? 0 : 0x0800);
}

uint32_t PsionThera::codecGain() const {
    if ((ports[0][2] & 6) != 6) return 0;
    // MSM7716 attenuation in 4 dB steps, in 16.16.
    constexpr uint32_t gain[] = {65536, 41350, 26090, 16462, 10387, 6554, 4135, 2609};
    return gain[codecAttenuation];
}

void PsionThera::resetCodecPhase() {
    microphoneWord = 0;
    nextPlaybackNegative = false;
}

uint16_t PsionThera::codecTransfer(uint16_t tx, const std::function<int16_t()>& capture, int32_t& speakerLevel) {
    speakerLevel = 0;
    if (!codecPowered()) return 0;

    // TI SSI places the following sample's sign after the current sample's low 13 bits.
    const int sample = int(tx >> 3) - (nextPlaybackNegative ? 8192 : 0);
    nextPlaybackNegative = tx & 4;
    speakerLevel = int32_t(int64_t(sample) * 4 * codecGain() / 65536);

    const uint16_t current = (uint16_t(microphoneWord) & 0x1fff) << 1;
    microphoneWord = capture ? capture() / 4 : 0;
    return current | (microphoneWord < 0);
}

void PsionThera::completeAdc() {
    // The ADS7843 result is returned with its channel and mode in the high nibble.
    const unsigned command = spiData & 0xff;
    const unsigned channel = (command >> 4) & 7;
    unsigned result = 0;
    if (channel == 1) result = y;
    else if (channel == 5) result = x;
    else if (channel == 2) result = mainBattery;
    else if (channel == 6) result = backupBattery;
    spiData = uint16_t(result | (channel << 13) | ((command & 4) << 10));
    spiStatus = (spiStatus & ~2u) | 4;
    pending |= 1u << 7;
}

void PsionThera::spi(unsigned function) {
    switch (function) {
        case 1:
            // The guest samples busy before the ADC completion reaches GPIO10.
            spiStatus = (spiStatus & ~4u) | 2;
            adcLeft = adcConversionNs;
            break;
        case 2:
            if ((spiData & 0xf8) == 0x90) codecAttenuation = spiData & 7;
            spiStatus |= 2;
            break;
        case 4:
            spiCommand = spiData;
            spiStatus |= 2;
            break;
        case 6:
            // The controller shifts the Microwire READ command followed by one 16-bit word.
            if ((spiCommand & 0x1c0) == 0x180) {
                const auto at = (spiCommand & 63) * 2;
                spiData = uint16_t(eeprom.bytes[at] | eeprom.bytes[at + 1] << 8);
            } else {
                spiData = 0xffff;
            }
            spiStatus |= 2;
            break;
        case 7:
            spiCommand = 0;
            break;
    }
}

bool PsionThera::access(unsigned offset, unsigned width, bool write, uint32_t& value) {
    if ((width != 1 && width != 2 && width != 4) || offset >= size || (offset & (width - 1))) return false;
    const unsigned shift = (offset & 1) * 8;
    const unsigned reg = offset & ~1u;
    const uint16_t lanes = width == 1 ? 0xffu << shift : 0xffff;
    const uint16_t data = uint16_t(value << shift);
    auto transfer = [&](uint16_t& field) {
        if (write) field = (field & ~lanes) | (data & lanes);
        else value = (field & lanes) >> shift;
        return true;
    };
    switch (reg) {
        case 0x00: return transfer(syscon);
        case 0x02: if (!write) value = 0; return !write;
        case 0x04: case 0x06: case 0x08: case 0x0a: {
            const unsigned bank = (syscon >> 4) & 3, port = (reg - 4) / 2;
            uint16_t field = ports[bank][port];
            if (!write && !bank && !port) field = keyRows();
            transfer(field);
            if (write) {
                constexpr uint8_t inputs[4] = {0, 0xef, 0, 0x3f};
                const uint8_t pins = bank ? 0 : inputs[port];
                const bool powered = codecPowered();
                ports[bank][port] = (field & ~pins) | (ports[bank][port] & pins);
                if (powered && !codecPowered()) resetCodecPhase();
            }
            return true;
        }
        case 0x0c: if (!write) value = (0x0b40 & lanes) >> shift; return !write;
        case 0x0e: return transfer(ssp);
        case 0x10: return transfer(eeControl);
        case 0x12: {
            // Ready and IREQ are inputs. Bits 4/5 arm IREQ and bits 6/7 unmask it on GPIO10.
            constexpr uint16_t ready = 0x03, ireq = 0x0c;
            uint16_t field = (eeData & ~ireq) | (cardIreq << 2);
            transfer(field);
            if (write) eeData = (field & ~(ready | ireq)) | (eeData & ready);
            return true;
        }
        case 0x14: return transfer(adc);
        case 0x16: return transfer(bias);
        case 0x18: return transfer(backlight);
        case 0x1a: case 0x20: {
            auto& t = timer[reg == 0x20];
            transfer(t.reload);
            if (write) t.count = t.reload;
            return true;
        }
        case 0x1c: case 0x22: {
            auto& t = timer[reg == 0x22];
            if (!write) return transfer(t.count);
            const bool running = t.running();
            transfer(t.control);
            if (!running && t.running()) {
                t.count = t.reload;
                t.remainder = 0;
            }
            return true;
        }
        case 0x1e: case 0x24: if (!write) value = 0; return true;
        case 0x26: case 0x28: return transfer(frequency[reg == 0x28]);
        case 0x2a:
            if (write) pending &= ~(data & lanes);
            else transfer(pending);
            return true;
        case 0x2c: return transfer(mask);
        case 0x2e: return transfer(pcmcia);
        case 0x30: return transfer(columns);
        case 0x32: return transfer(edge);
        case 0x34:
            transfer(codecVolume);
            if (write && (codecVolume & 0xf8) == 0x90) codecAttenuation = codecVolume & 7;
            return true;
        case 0x3e: {
            uint16_t status = 0;
            // Each socket reports voltage sense in the high pair and battery status in the low pair.
            if (!(ports[0][3] & 0x0c)) status |= 0x0f;
            if (!(ports[0][3] & 0x30)) status |= 0x70;
            if (!write) value = (status & lanes) >> shift;
            return true;
        }
        case 0x40:
            // The controller has accepted the command after the first busy poll.
            // The ADC completion latch is acknowledged separately by writing bit 2.
            if (write) spiStatus &= ~(data & lanes & 4);
            else {
                transfer(spiStatus);
                if (!adcLeft) spiStatus &= ~(lanes & 2);
            }
            return true;
        // EKern's battery monitor sets this when it starts and stops sampling.
        case 0x44: return transfer(converterControl);
        case 0x48: return transfer(spiData);
        case 0x4c:
            transfer(spiFunction);
            if (write) spi(spiFunction);
            return true;
    }
    return false;
}

void PsionThera::advance(uint64_t ns) {
    if (adcLeft) {
        if (ns < adcLeft) adcLeft -= ns;
        else {
            adcLeft = 0;
            completeAdc();
        }
    }
    for (unsigned i = 0; i < 2; ++i) {
        auto& t = timer[i];
        if (!t.running()) continue;
        const uint64_t units = ns * t.hz() + t.remainder;
        uint64_t ticks = units / 1'000'000'000;
        t.remainder = units % 1'000'000'000;
        if (ticks < t.ticksToMatch()) {
            t.count -= ticks;
            continue;
        }
        ticks -= t.ticksToMatch();
        pending |= 1u << i;
        const uint64_t period = (t.control & 2) && t.reload ? t.reload : 65536;
        t.count = uint16_t(period - ticks % period);
    }
}

uint64_t PsionThera::nsToEvent() const {
    uint64_t next = adcLeft ? adcLeft : UINT64_MAX;
    for (unsigned i = 0; i < 2; ++i) {
        const auto& t = timer[i];
        if (t.running() && (mask & ~pending & (1u << i)))
            next = std::min(next, (t.ticksToMatch() * 1'000'000'000 - t.remainder + t.hz() - 1) / t.hz());
    }
    return next;
}
