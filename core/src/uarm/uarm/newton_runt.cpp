#include "newton_runt.h"

#include <algorithm>
#include <cstring>

namespace {
constexpr uint32_t timerDivisor = NewtonRunt::cpuHz / NewtonRunt::timerHz;
constexpr uint32_t rtcAlarmIrq = 2;
constexpr uint32_t adcIrq = 0x400, penIrq = 0x40000, serialTimerIrq = 0x1000000;
constexpr uint32_t soundDmaIrq = 0x20, soundDoneIrq = 0x80000;
constexpr unsigned cyclesPerConversion = 16;
constexpr unsigned adcOrigin = 800, adcPerPixel = 8;
// The pack span is approximate. Stock 1.3 warns at an ADC reading of 2000.
constexpr unsigned mainEmpty = 1900, mainFull = 3600;
constexpr unsigned backupFull = 2457;  // 3 V at a 5 V, 12-bit reference.
constexpr unsigned roomTemperature = 3600, penContact = 3500;

template <typename T>
bool reg(bool write, T& value, T& state) {
    if (write) state = value;
    else value = state;
    return true;
}
}

void NewtonRunt::reset(uint64_t clocks) {
    const auto seconds = rtcSeconds;
    const auto epoch = rtcWritten;
    const auto memory = dmaByte;
    auto* context = dmaContext;
    const auto output = pcmOutput;
    auto* outputContext = pcmContext;
    const auto mainBattery = battery;
    const auto backupBattery = backupLevel;
    auto media = std::move(card);
    scc.detach();
    *this = NewtonRunt(lcd.isSquirt(), dante);
    setBattery(mainBattery);
    setBackupBattery(backupBattery);
    card = std::move(media);
    card.reset();
    if (card.present()) cardEvents = cardChange;
    setDmaMemory(memory, context);
    setPcmOutput(output, outputContext);
    rtcSeconds = seconds;
    rtcWritten = epoch;
    lastTick = clocks / timerDivisor;
}

bool NewtonRunt::irq() const { return (boardIrqs() & enabled & ~serialTimerIrq) != 0; }

bool NewtonRunt::fiq() const {
    return ((enabled & 0x800) && scc.irq()) || (pending & enabled & serialTimerIrq);
}

void NewtonRunt::advance(uint64_t clocks) {
    scc.advance(clocks);
    card.advance(clocks, cardPowered(), socket[11] != 0);
    if (soundNextSample) advanceSound(clocks);
    if ((serialDma[0].reg[SerialDma::control] | serialDma[1].reg[SerialDma::control]) & 2) serviceSerialDma();
    if (rtcAlarmArmed && uint32_t(rtcSeconds + (clocks - rtcWritten) / cpuHz - rtcAlarm) < 0x80000000u) {
        pending |= rtcAlarmIrq;
        rtcAlarmArmed = false;
    }
    const uint64_t tick = clocks / timerDivisor;
    const uint64_t elapsed = tick - lastTick;
    for (unsigned i = 0; i < matches.size(); ++i) {
        const uint32_t bit = 4u << i;
        const uint32_t distance = matches[i] - uint32_t(lastTick);
        if ((armed & bit) && distance && elapsed >= distance) {
            pending |= bit;
            armed &= ~bit;
        }
    }
    if (serialTimerArmed) {
        const uint32_t distance = serialTimer - uint32_t(lastTick);
        if (distance && elapsed >= distance) {
            pending |= serialTimerIrq;
            serialTimerArmed = false;
        }
    }
    lastTick = tick;
    if (adcComplete && clocks >= adcComplete) {
        pending |= adcIrq;
        adcComplete = 0;
    }
}

uint64_t NewtonRunt::nextEventClock() const {
    uint64_t next = std::min({scc.nextEventClock(), adcComplete ? adcComplete : UINT64_MAX, card.nextEventClock()});
    if (soundNextSample) next = std::min(next, soundNextSample);
    for (unsigned i = 0; i < matches.size(); ++i) {
        if (!(armed & (4u << i))) continue;
        const uint32_t distance = matches[i] - uint32_t(lastTick);
        const uint64_t ticks = distance ? distance : (uint64_t(1) << 32);
        next = std::min(next, (lastTick + ticks) * timerDivisor);
    }
    if (serialTimerArmed) {
        const uint32_t distance = serialTimer - uint32_t(lastTick);
        if (distance) next = std::min(next, (lastTick + distance) * timerDivisor);
    }
    if (rtcAlarmArmed) next = std::min(next, rtcWritten + uint64_t(rtcAlarm - rtcSeconds) * cpuHz);
    return next;
}

void NewtonRunt::serviceSerialDma() {
    if (!dmaByte) return;
    for (unsigned index = 0; index < serialDma.size(); ++index) {
        auto& r = serialDma[index].reg;
        auto& address = r[SerialDma::rxAddress];
        auto& count = r[SerialDma::rxCount];
        auto& wrap = r[SerialDma::rxWrap];
        auto& partial = r[SerialDma::rxPartial];
        uint8_t value = 0;
        while ((r[SerialDma::control] & 3) == 3 && scc.takeLocalTalkDmaByte(index, value)) {
            if (!dmaByte(dmaContext, address, true, value)) {
                r[SerialDma::control] &= ~2u;
                break;
            }
            // The guest reads this latch to collect the tail of an unaligned frame.
            const unsigned shift = 8 * (3 - (address & 3));
            partial = (partial & ~(0xffu << shift)) | (uint32_t(value) << shift);
            if (++address & 3) continue;
            partial = 0;
            if (wrap) --wrap;
            else address = r[SerialDma::rxBase];
            if (count) --count;
            else r[SerialDma::control] &= ~2u;
        }
    }
}

void NewtonRunt::updateInfraredTransmit() {
    // Bit 2 enables the emitter. Bit 0 selects direct carrier control instead of SCC data.
    scc.setInfraredTransmit((infraredLatch & 5) == 4);
}

void NewtonRunt::restoreLegacySound(uint64_t clocks) {
    // Older states kept the sound registers but never ran their DMA.
    if ((sound[soundControl] & 3) == 3 && (sound[soundCommand] & 0x20) && sound[soundLength])
        startSound(sound[soundStart], sound[soundLength], sound[soundTail], clocks, true);
    else if (sound[soundControl] & 1)
        startSound(sound[soundAddress], sound[soundCount], 0, clocks, false);
}

void NewtonRunt::startSound(uint32_t address, uint32_t words, uint32_t beforeTail, uint64_t clocks,
                            bool tailTransfer) {
    if (!words || words > 0x400) return;
    soundDmaAddress = address;
    soundRemaining = words * 4;
    soundBeforeTail = std::min(beforeTail, words) * 4;
    soundTailTransfer = tailTransfer;
    soundNextSample = clocks + soundSampleClocks;
}

void NewtonRunt::stopSound() {
    soundRemaining = soundBeforeTail = 0;
    soundNextSample = 0;
    soundTailTransfer = false;
}

void NewtonRunt::advanceSound(uint64_t clocks) {
    while (soundNextSample && soundNextSample <= clocks) {
        uint8_t sample = 0x80;
        if (dmaByte) dmaByte(dmaContext, soundDmaAddress, false, sample);
        ++soundDmaAddress;
        const uint32_t mono = uint16_t((int(sample) - 128) * 256);
        const uint32_t stereo = mono | (mono << 16);
        // Hold the 8-bit PWM level between source ticks when converting to host PCM.
        soundResample += 44'100 * soundSampleClocks;
        while (soundResample >= cpuHz) {
            if (pcmOutput) pcmOutput(pcmContext, stereo);
            soundResample -= cpuHz;
        }
        const bool atThreshold = soundBeforeTail && !--soundBeforeTail;
        if (atThreshold) pending |= soundDmaIrq;
        if (!--soundRemaining) {
            pending |= soundTailTransfer ? soundDoneIrq : soundDmaIrq;
            soundNextSample = 0;
            if (soundTailTransfer) sound[soundLength] = 0;
            else sound[soundCount] = 0;
        } else {
            soundNextSample += soundSampleClocks;
        }
    }
}

bool NewtonRunt::soundAccess(uint32_t offset, bool write, uint32_t& value, uint64_t clocks) {
    SoundRegister index;
    switch (offset) {
        case 0x5c00: index = soundControl; break;
        case 0xa800: index = soundCommand; break;
        case 0xb000: index = soundAddress; break;
        case 0xb400: index = soundCount; break;
        case 0xb800:
            if (write) return false;
            value = soundDmaAddress;
            return true;
        case 0xc000: index = soundStart; break;
        case 0xc400: index = soundLength; break;
        case 0xc800: index = soundTail; break;
        default: return false;
    }
    if (!write) {
        value = index == soundLength && soundNextSample ? (soundRemaining + 3) / 4 : sound[index];
        return true;
    }
    const auto previous = sound[index];
    sound[index] = value;
    if (index == soundControl) {
        if (!(value & 1)) stopSound();
        else if ((value & 2) && !(previous & 2) && (sound[soundCommand] & 0x20) && !soundNextSample)
            startSound(sound[soundStart], sound[soundLength], sound[soundTail], clocks, true);
    } else if ((sound[soundControl] & 1) && !soundNextSample) {
        if (index == soundLength && (sound[soundCommand] & 0x20))
            startSound(sound[soundStart], value, sound[soundTail], clocks, true);
        else if (index == soundCount && !sound[soundTail])
            startSound(sound[soundAddress], value, 0, clocks, false);
    }
    return true;
}

bool NewtonRunt::word(uint32_t offset, bool write, uint32_t& value, uint64_t clocks) {
    const auto dmaOffset = offset & ~0x100u;
    if (dmaOffset >= 0x800c && dmaOffset <= 0x803c) {
        auto& channel = serialDma[((offset >> 8) & 1) ^ 1].reg;
        const unsigned index = (dmaOffset - 0x800c) / 4;
        if (index == SerialDma::rxAddress && write) {
            channel[SerialDma::rxPartial] = 0;
            if (dmaByte) {
                for (unsigned lane = 0; lane < (value & 3); ++lane) {
                    uint8_t byte = 0;
                    if (dmaByte(dmaContext, (value & ~3u) + lane, false, byte))
                        channel[SerialDma::rxPartial] |= uint32_t(byte) << (8 * (3 - lane));
                }
            }
        }
        return reg(write, value, channel[index]);
    }
    switch (offset) {
        case 0x0000: return reg(write, value, config);
        case 0x0400:
            if (write) return false;
            value = interrupts();
            return true;
        case 0x0800:
            if (!write) return false;
            pending &= ~value;
            return true;
        case 0x0c00: return reg(write, value, enabled);
        case 0x1000: return reg(write, value, outputControl);
        case 0x1400: return write;
        case 0x5000:
            if (write) return false;
            value = 0;
            return true;
        case 0x5400: return write;
        case 0x5800:
            if (write) startAdc(uint8_t(value), clocks);
            else value = adcResult;
            return true;
        case 0x5c00:
        case 0xa800:
        case 0xb000:
        case 0xb400:
        case 0xb800:
        case 0xc000:
        case 0xc400:
        case 0xc800: return soundAccess(offset, write, value, clocks);
        case 0x1c00: return reg(write, value, adcControl);
        case 0x2400:
            if (write) {
                rtcSeconds = value;
                rtcWritten = clocks;
            } else {
                value = rtcSeconds + uint32_t((clocks - rtcWritten) / cpuHz);
            }
            return true;
        case 0x2800:
            if (!dante) return false;
            if (write) {
                rtcAlarm = value;
                rtcAlarmArmed = true;
            }
            else value = rtcAlarm;
            return true;
        case 0x3000:
            if (write) {
                serialTimerArmed = value != uint32_t(lastTick);
                if (!serialTimerArmed) pending |= serialTimerIrq;
            }
            return reg(write, value, serialTimer);
        case 0x3400:
            if (write) return false;
            value = uint32_t(lastTick);
            return true;
        case 0x3800:
        case 0x4800:
        case 0x4000: {
            const unsigned index = offset == 0x3800 ? 0 : offset == 0x4800 ? 1 : 2;
            if (write) {
                const uint32_t bit = 4u << index;
                if (value == uint32_t(lastTick)) {
                    pending |= bit;
                    armed &= ~bit;
                } else {
                    armed |= bit;
                }
            }
            return reg(write, value, matches[index]);
        }
        case 0x6800:
            reg(write, value, infraredLatch);
            if (write) updateInfraredTransmit();
            return true;
        case 0x8000: return reg(write, value, lcdReset);
        // Socket control and the auxiliary interrupt controller.
        case 0x108000: return reg(write, value, cardBusTiming);
        case auxiliaryBase - base + 0x6000: return reg(write, value, socketExtra[0]);
        case auxiliaryBase - base + 0x7000: return reg(write, value, socketExtra[1]);
        case auxiliaryBase - base + 0x8400: return reg(write, value, socketExtra[2]);
        case auxiliaryBase - base + 0x8800: return reg(write, value, socketExtra[3]);
        case auxiliaryBase - base + 0x6c00:
            if (write) return false;
            value = cardEvents | (card.irq() ? 2u : 0u);
            return true;
        case auxiliaryBase - base + 0x7c00:
            if (write) return false;
            value = card.status(cardPowered());
            return true;
        case auxiliaryBase - base + 0x0000: return reg(write, value, socket[0]);
        case auxiliaryBase - base + 0x1400: return reg(write, value, socket[1]);
        case auxiliaryBase - base + 0x1800: return reg(write, value, socket[2]);
        case auxiliaryBase - base + 0x1c00: return reg(write, value, socket[3]);
        case auxiliaryBase - base + 0x2000: return reg(write, value, socket[4]);
        case auxiliaryBase - base + 0x3000: return reg(write, value, socket[5]);
        case auxiliaryBase - base + 0x4400: return reg(write, value, socket[6]);
        case auxiliaryBase - base + 0x4800: return reg(write, value, socket[7]);
        case auxiliaryBase - base + 0x5400: return reg(write, value, socket[8]);
        case auxiliaryBase - base + 0x5800: return reg(write, value, socket[9]);
        case auxiliaryBase - base + 0x5c00: return reg(write, value, socket[10]);
        case auxiliaryBase - base + 0x7800: return reg(write, value, socket[11]);
        case auxiliaryBase - base + 0x3400: return reg(write, value, busConfig);
        case auxiliaryBase - base + 0x6400:
            if (write) cardEvents &= ~value;
            return reg(write, value, busTiming);
        case auxiliaryBase - base + 0x7400: return reg(write, value, busControl);
        default: return false;
    }
}

void NewtonRunt::setPen(int x, int y, bool down) {
    penX = std::clamp(x, 0, int(NewtonLcdA::width - 1));
    penY = std::clamp(y, 0, int(lcd.touchHeight() - 1));
    if (down && !penDown) pending |= penIrq;
    penDown = down;
}

void NewtonRunt::startAdc(uint8_t command, uint64_t clocks) {
    const auto request = adcControl & 0xffe;
    // The two digitiser drives measure opposite screen directions.
    const unsigned horizontal = NewtonLcdA::width - 1 - penX;
    const unsigned vertical = penY;
    switch (request) {
        case 0x202:
            adcResult = roomTemperature;
            break;
        case 0x402:
            adcResult = mainEmpty + (mainFull - mainEmpty) * battery.Percent() / 100;
            break;
        case 0x802:
            adcResult = backupFull * backupLevel / 100;
            break;
        case 0x0e: case 0x32:
            adcResult = penDown ? adcOrigin + (request == 0x32 ? vertical : horizontal) * adcPerPixel : 0;
            break;
        case 0xa2: case 0x10a:
            adcResult = penDown ? penContact : 0;
            break;
        default:
            adcResult = penDown ? adcOrigin + ((command & 4) ? vertical : horizontal) * adcPerPixel : 0;
            break;
    }
    adcComplete = clocks + cyclesPerConversion;
}

bool NewtonRunt::access(uint32_t pa, uint_fast8_t size, bool write, void* data, uint64_t clocks) {
    advance(clocks);
    if (pa >= NewtonPcCard::attributeBase && pa < NewtonPcCard::commonBase + 2 * NewtonPcCard::windowSize)
        return card.access(pa, size, write, static_cast<uint8_t*>(data), cardPowered(), (outputControl & 0xc) != 0);
    const uint32_t offset = pa - base;
    if (size == 1) {
        auto& value = *static_cast<uint8_t*>(data);
        if (offset == 0x5803 && write) {
            startAdc(value, clocks);
            return true;
        }
        if (offset == 0x8004 || offset == 0x8008 || offset == 0x8104 || offset == 0x8108) {
            // The byte lanes are swapped by the ARM610 bus. Channel A is at 0x8100.
            const auto result = scc.access(((offset >> 8) & 1) ^ 1, !(offset & 8), write, write ? value : 0, clocks);
            if (!write) value = result;
            return true;
        }
        if (offset >= 0x6000 && offset < 0x6100) return lcd.access((offset ^ 3u) - 0x6000, write, value);
        return false;
    }
    if (size != 4 || pa % 4) return false;
    uint32_t value = 0;
    if (write) std::memcpy(&value, data, sizeof(value));
    if (!word(offset, write, value, clocks)) return false;
    if (!write) std::memcpy(data, &value, sizeof(value));
    return true;
}
