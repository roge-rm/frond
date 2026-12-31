#include "jornada720_board.h"

#include <algorithm>
#include <utility>

#include "ir/Sir.h"
#include "machine_state_archive.h"

namespace {
constexpr unsigned acPin = 4, chargingPin = 26, alarmPin = 13;
constexpr uint32_t backlightPower = 1u << 1, panelPower = 1u << 2;
constexpr unsigned mcuSelectPin = 25, mcuBusyPin = 10, companionIrqPin = 1;
constexpr unsigned smartCardDetectPin = 14;
constexpr uint32_t smartCardStateTag = 0x31444353;
constexpr std::array<uint8_t, 2> smartCardAtr{0x3b, 0x00}; // Direct convention, T=0.
constexpr uint64_t smartCardResetNs = 2'000'000;
constexpr unsigned headphonesPin = 12;
constexpr uint32_t speakerOff = 1u << 4, microphoneOn = 1u << 3;
constexpr uint8_t txDummy = 0x11, exchangeError = 0x00;
constexpr uint8_t eepromRead = 0x03, eepromWrite = 0x02, eepromReadStatus = 0x05, eepromWriteStatus = 0x01;
constexpr uint64_t eepromWriteNs = 5'000'000;
// touch.dll advertises 100 Hz in its low sample-rate mode.
constexpr uint64_t penIntervalNs = 10'000'000;

uint8_t reverseByte(uint8_t byte) {
    byte = uint8_t((byte >> 4) | (byte << 4));
    byte = uint8_t(((byte & 0x33) << 2) | ((byte & 0xcc) >> 2));
    return uint8_t(((byte & 0x55) << 1) | ((byte & 0xaa) >> 1));
}

}

Jornada720Board::Jornada720Board(bool expandedRam) : expandedRam(expandedRam) {
    // hplib stores 62 payload bytes and a little-endian CRC-16/X-25 in each block.
    constexpr unsigned blockBytes = 64, payloadBytes = 62;
    for (unsigned offset = 0; offset < eeprom.size(); offset += blockBytes) {
        const uint16_t crc = ~frondIr::Fcs16(eeprom.data() + offset, payloadBytes);
        eeprom[offset + payloadBytes] = uint8_t(crc);
        eeprom[offset + payloadBytes + 1] = uint8_t(crc >> 8);
    }
    companion.irqChanged = [this](bool asserted) { soc->setGpio(companionIrqPin, asserted); };
    companion.gpioChanged = [this](Sa1111::Port port, uint8_t levels) {
        if (port == Sa1111::Port::b) selectEeprom(!(levels & 1));
    };
    companion.cardTransfer = [this](unsigned socket, unsigned space, uint32_t offset,
                                    unsigned width, bool write, uint32_t& value) {
        const bool accepted = cards.access(socket, Sa11x0::CardSpace(space), offset, width, write, value);
        refreshCard(socket);
        return accepted;
    };
    companion.sspTransfer = [this](uint16_t word) { return eepromTransfer(word); };
    companion.dmaRequest = [this](bool asserted) { soc->setGpio(22, asserted); };
    companion.dmaGrant = [this] { return soc->alternateBusGranted(); };
    companion.l3Write = [this](bool address, uint8_t byte) {
        const bool enabled = codec.dacEnabled();
        codec.l3Write(address, byte);
        if (enabled && !codec.dacEnabled()) audioOutput.reset();
    };
    companion.audioOut = [this](uint32_t frame) {
        if (!soc || soc->sleeping() || !codec.dacEnabled()) return;
        const auto [clock, divide] = companion.audioRate();
        frame = codec.playback(frame);
        if (!headphones) {
            const int16_t mono = (soc->peripheralOutputs() & speakerOff)
                ? 0 : int16_t((int32_t(int16_t(frame)) + int16_t(frame >> 16)) / 2);
            frame = jornadaAudio::stereo(mono, mono);
        }
        audioOutput.sample(frame, clock, divide);
    };
    companion.audioIn = [this] {
        // The built-in microphone feeds both channels of the stereo codec.
        const int16_t sample = codec.record(microphoneSample(), false);
        return jornadaAudio::stereo(sample, sample);
    };
}

std::unique_ptr<Sa1110WinCeMachine> Jornada720Board::create(std::vector<uint8_t> flash, unsigned ramMiB,
                                                        std::string& error) {
    if (flash.size() != (32u << 20) || (ramMiB != 32 && ramMiB != 64)) {
        error = "the Jornada needs 32 MiB of flash and 32 or 64 MiB of RAM";
        return nullptr;
    }
    auto board = std::make_unique<Jornada720Board>(ramMiB == 64);
    auto* jornada = board.get();
    Sa1110WinCeMachine::Config config;
    config.jornadaSerial = true;
    config.jornadaUsb = true;
    config.boardId = 720;
    config.banks[0].bytes = ramMiB << 20;
    auto machine = Sa1110WinCeMachine::create(config, std::move(flash), std::move(board), error);
    if (machine) {
        auto* owner = machine.get();
        jornada->cards.setClock(owner, [](void* context) {
            return static_cast<Sa1110WinCeMachine*>(context)->nanoseconds();
        });
        jornada->companion.dmaAccess = [owner](uint32_t address, bool write, uint32_t& value) {
            return owner->dmaAccess(address, 4, write, value);
        };
    }
    return machine;
}

void Jornada720Board::reset(Sa11x0& newSoc, Sa11x0::Reset cause) {
    soc = &newSoc;
    audioOutput.reset();
    if (cause == Sa11x0::Reset::sleep) return;
    companion.reset();
    if (cards.active()) refreshCards();
    codec = {};
    micEnabled = false;
    selectEeprom(false);
    display.reset(cause == Sa11x0::Reset::hardware);
    mcuSelected = false;
    mcuCommand = mcuIndex = brightness = contrast = 0;
    backlightOn = contrastOn = false;
    alarmLed = AlarmLed::off;
    alarmButton = false;
    heldKeys.reset();
    keyEvents.clear();
    keysRemaining = 0;
    penX = penY = 0;
    penDown = false;
    penSampleNs = 0;
    touchSamples.fill(0);
    soc->setGpio(0, true, false); // Key and pen interrupts are active low.
    soc->setGpio(companionIrqPin, false, false);
    applyBattery(false);
    soc->setGpio(9, true, false);
    soc->setGpio(headphonesPin, headphones, false);
    soc->setGpio(mcuBusyPin, false, false);
    soc->setGpio(alarmPin, true, false);
    smartCardAtrNs = 0;
    smartCardAtrRemaining = 0;
    smartCardChanged = false;
    soc->setGpio(smartCardDetectPin, true, false);
    soc->setGpio(23, expandedRam, false); // SDRAM geometry strap.
    soc->setGpio(mcuSelectPin, true, false);
}

void Jornada720Board::applyBattery(bool detectEdge) {
    if (!soc) return;
    soc->setGpio(acPin, !battery.ExternalPower(), detectEdge);
    soc->setGpio(chargingPin, !battery.ChargeInProgress(), detectEdge);
}

void Jornada720Board::setBattery(const BatteryPower& value) {
    battery = value;
    applyBattery(true);
}

void Jornada720Board::setHeadphones(bool inserted) {
    headphones = inserted;
    if (soc) soc->setGpio(headphonesPin, inserted);
}

AudioInputDemand Jornada720Board::audioInputDemand() const {
    const auto [clock, divide] = companion.audioRate();
    const bool ready = soc && !soc->sleeping() && micEnabled && (soc->peripheralOutputs() & microphoneOn) &&
                       companion.recording() && codec.adcEnabled();
    return {ready, false, AudioInputRoute::internalMic, clock, divide};
}

bool Jornada720Board::lcdPowered() const {
    return soc && (soc->peripheralOutputs() & panelPower);
}

bool Jornada720Board::backlightEnabled() const {
    return lcdPowered() && backlightOn && (soc->peripheralOutputs() & backlightPower);
}

unsigned Jornada720Board::backlightLevel() const {
    if (!backlightEnabled()) return 0;
    // Approximate Dim (0xff) as a quarter of full brightness (0x69).
    constexpr int dim = 64;
    return dim + (0xff - std::max(0x69, int(brightness))) * (255 - dim) / (0xff - 0x69);
}

int Jornada720Board::panelContrast() const {
    return contrastOn ? 0x78 - int(contrast) : 0;
}

void Jornada720Board::frame(std::vector<uint16_t>& rgb565) const {
    if (lcdPowered()) display.frame(rgb565);
    else rgb565.assign(S1d13506::width * S1d13506::height, 0);
}

bool Jornada720Board::staticZero(unsigned chip, uint32_t offset, unsigned width) const {
    return chip == 3 && offset >= 0x02000000 && uint64_t(offset) + width <= 0x02001000;
}

bool Jornada720Board::staticAccess(unsigned chip, uint32_t offset, uint16_t, unsigned width, bool write,
                                   uint32_t& value) {
    // The modem driver's ID read sees an open bus until the modem is modelled.
    if (chip == 1 && offset == 0x48 && width == 1 && !write) {
        value = 0xff;
        return true;
    }
    if (staticZero(chip, offset, width)) {
        if (!write) value = 0;
        return true;
    }
    if (chip == 4) {
        const bool accepted = companion.access(offset, width, write, value);
        const uint32_t reg = offset & ~3u;
        if (accepted && write && (reg == 0 || (reg >= 0x1000 && reg <= 0x100c) || reg == 0x1800) &&
            cards.active()) refreshCards();
        return accepted;
    }
    return chip == 5 && display.access(offset, width, write, value);
}

bool Jornada720Board::cardAccess(unsigned socket, Sa11x0::CardSpace space, uint32_t offset,
                                 unsigned width, bool write, uint32_t& value) {
    return companion.cardAccess(socket, unsigned(space), offset, width, write, value);
}

bool Jornada720Board::insertCard(unsigned socket, SdCardStore& store, bool writeProtected) {
    if (!soc || !cards.insertStorage(socket, store, writeProtected)) return false;
    companion.setCardPins(socket, {}, false);
    refreshCard(socket);
    return true;
}

bool Jornada720Board::insertPcCard(JornadaCards::Type type) {
    if (!soc || !cards.insertIo(type)) return false;
    companion.setCardPins(JornadaCards::pcCard, {}, false);
    refreshCard(JornadaCards::pcCard);
    return true;
}

void Jornada720Board::ejectCard(unsigned socket) {
    if (cards.type(socket) == JornadaCards::Type::empty) return;
    cards.eject(socket);
    refreshCard(socket);
}

void Jornada720Board::stateReplaced() {
    if (cards.takeCompactFlashRemoval()) refreshCard(JornadaCards::compactFlash);
}

void Jornada720Board::refreshCard(unsigned socket, bool detectEdge) {
    auto* card = cards.socket(socket);
    if (!card) return;
    const uint8_t outputs = companion.gpioOutputs(Sa1111::Port::a);
    const bool powered = outputs & (socket == JornadaCards::pcCard ? 1u : 8u);
    card->setPins(powered, companion.cardControl() & (1u << socket));
    const auto type = card->type();
    const bool present = type != JornadaCards::Type::empty;
    companion.setCardPins(socket, {present, card->readyPin(), card->writeProtected(),
                                  type != JornadaCards::Type::storage, true,
                                  present, present}, detectEdge);
}

void Jornada720Board::refreshCards() {
    for (unsigned socket = 0; socket < JornadaCards::socketCount; ++socket)
        if (cards.type(socket) != JornadaCards::Type::empty) refreshCard(socket);
}

bool Jornada720Board::setKey(unsigned scan, bool down) {
    if (!soc || scan >= heldKeys.size()) return false;
    if (heldKeys[scan] == down) return true;
    if (!down && soc->sleeping()) {
        heldKeys.reset(scan);
        return true;
    }
    if (keyEvents.size() == 64) return false;
    heldKeys.set(scan, down);
    keyEvents.push_back(uint8_t(scan | (down ? 0 : 0x80)));
    soc->setGpio(0, true);
    soc->setGpio(0, false);
    return true;
}

bool Jornada720Board::setPen(unsigned x, unsigned y, bool down) {
    if (!soc || x >= S1d13506::width || y >= S1d13506::height) return false;
    if (penDown == down && penX == x && penY == y) return true;
    penX = x;
    penY = y;
    if (down && penDown) soc->setGpio(9, true);
    penDown = down;
    penSampleNs = down ? penIntervalNs : 0;
    soc->setGpio(9, !down);
    return true;
}

bool Jornada720Board::setAlarmButton(bool down) {
    if (!soc) return false;
    if (alarmButton == down) return true;
    alarmButton = down;
    if (down) {
        alarmLed = AlarmLed::off;
        soc->setGpio(alarmPin, true, false);
    }
    soc->setGpio(alarmPin, !down);
    return true;
}

void Jornada720Board::signalSmartCard() {
    soc->setGpio(smartCardDetectPin, true, false);
    soc->setGpio(smartCardDetectPin, false);
}

bool Jornada720Board::setSmartCardInserted(bool inserted) {
    if (!soc) return false;
    if (inserted == smartCardInserted) return true;
    smartCardInserted = inserted;
    smartCardChanged = true;
    smartCardAtrNs = 0;
    smartCardAtrRemaining = 0;
    signalSmartCard();
    return true;
}

void Jornada720Board::gpioChanged(Sa11x0& gpio, uint32_t) {
    const bool selected = gpio.gpioDrivingLow(mcuSelectPin);
    if (mcuSelected != selected) {
        mcuSelected = selected;
        mcuCommand = mcuIndex = keysRemaining = 0;
        if (!selected) {
            soc->setGpio(0, true);
            if (!keyEvents.empty()) soc->setGpio(0, false);
        }
    }
}

uint16_t Jornada720Board::sspTransfer(uint16_t word, uint64_t) {
    if (!mcuSelected) return 0xff;
    const uint8_t byte = reverseByte(word >> 8);
    uint8_t response = txDummy;
    if (mcuCommand && mcuCommand != 0xd1 && mcuCommand != 0xd3 && (byte == txDummy || byte == 0x88)) {
        switch (mcuCommand) {
            case 0x90:
                if (!mcuIndex++) {
                    response = keysRemaining;
                    if (!keysRemaining) mcuCommand = 0;
                } else {
                    response = keyEvents.front();
                    keyEvents.pop_front();
                    if (!--keysRemaining) {
                        mcuCommand = 0;
                        if (keyEvents.empty()) soc->setGpio(0, true);
                    }
                }
                break;
            case 0xa0:
                response = touchSamples[mcuIndex];
                if (++mcuIndex == 8) mcuCommand = 0;
                break;
            case 0xc0: {
                // battdrv reports six steps and applies hysteresis between its ADC thresholds.
                constexpr unsigned counts[] = {0x1ff, 0x224, 0x25f, 0x279, 0x285, 0x294, 0x3ff};
                const unsigned step = (battery.Percent() * 6 + 50) / 100;
                const unsigned main = counts[step];
                constexpr unsigned backup = 0x3ff;
                const uint8_t sample[]{uint8_t(main), uint8_t(backup), uint8_t((backup >> 8) << 2 | main >> 8)};
                response = sample[mcuIndex];
                if (++mcuIndex == 3) mcuCommand = 0;
                break;
            }
            case 0xb0:
                response = unsigned(smartCardChanged) | (smartCardAtrRemaining ? 2 : 0);
                smartCardChanged = false;
                soc->setGpio(smartCardDetectPin, true, false);
                mcuCommand = 0;
                break;
            case 0xb1:
                if (!mcuIndex++) response = smartCardAtrRemaining;
                else if (smartCardAtrRemaining) response = smartCardAtr[smartCardAtr.size() - smartCardAtrRemaining--];
                if (!smartCardAtrRemaining) mcuCommand = 0;
                break;
            case 0xb2:
                response = smartCardInserted ? 0x10 : 0;
                mcuCommand = 0;
                break;
            case 0xd0: response = contrast; mcuCommand = 0; break;
            case 0xd2: response = brightness; mcuCommand = 0; break;
            case 0xe0: response = uint8_t(alarmLed); mcuCommand = 0; break;
        }
    } else if (mcuCommand == 0xd1 || mcuCommand == 0xd3) {
        if (mcuCommand == 0xd1) {
            contrast = byte;
            contrastOn = true;
        } else {
            brightness = byte;
            backlightOn = true;
        }
        mcuCommand = 0;
    } else if (mcuCommand) {
        response = exchangeError;
        mcuCommand = 0;
    } else {
        mcuIndex = 0;
        switch (byte) {
            case 0x90:
                keysRemaining = uint8_t(std::min<size_t>(keyEvents.size(), 8));
                mcuCommand = byte;
                break;
            case 0xa0: {
                // Three 10-bit ADC readings per axis, with the top bits packed.
                // The stock driver reserves raw X below 75 for the bezel hot keys.
                constexpr unsigned screenLeft = 75;
                const unsigned x = penDown ? screenLeft + penX * (1023 - screenLeft) / (S1d13506::width - 1) : 0;
                const unsigned y = penY * 1023 / (S1d13506::height - 1);
                touchSamples = {uint8_t(x), uint8_t(x), uint8_t(x), uint8_t(y), uint8_t(y), uint8_t(y),
                                uint8_t((x >> 8) * 0x15), uint8_t((y >> 8) * 0x15)};
                mcuCommand = byte;
                break;
            }
            case 0xb0: case 0xb1: case 0xb2: case 0xc0: case 0xe0:
            case 0xd0: case 0xd1: case 0xd2: case 0xd3:
                mcuCommand = byte;
                break;
            case 0xb8:
                smartCardAtrNs = smartCardAtrRemaining = 0;
                break;
            case 0xbc:
                smartCardAtrRemaining = 0;
                smartCardAtrNs = smartCardInserted ? smartCardResetNs : 0;
                break;
            case 0xe7: micEnabled = true; break;
            case 0xe9: micEnabled = false; break;
            case 0xd8: contrastOn = false; break;
            case 0xd9: case 0xdf: backlightOn = false; break;
            case 0xe1: alarmLed = AlarmLed::on; break;
            case 0xe2: alarmLed = AlarmLed::blink; break;
            case 0xe3: alarmLed = AlarmLed::off; break;
            default: break;
        }
    }
    return reverseByte(response);
}

void Jornada720Board::selectEeprom(bool selected) {
    if (selected == eepromSelected) return;
    eepromSelected = selected;
    if (!selected && eepromPending) {
        if (eepromOpcode == eepromWrite) {
            std::copy(eepromPage.begin(), eepromPage.end(), eeprom.begin() + (eepromAddress & 0xf0));
        } else {
            eepromProtection = eepromPage[0] & 0x0c;
        }
        eepromWriteEnable = eepromPending = false;
        eepromBusyNs = eepromWriteNs;
    }
    eepromPhase = 0;
}

uint16_t Jornada720Board::eepromTransfer(uint16_t word) {
    if (!eepromSelected) return 0xff;
    const auto byte = uint8_t(word);
    if (eepromPhase == 0) {
        eepromOpcode = byte;
        eepromPhase = 1;
        if (!eepromBusyNs && byte == 0x06) eepromWriteEnable = true;
        if (!eepromBusyNs && byte == 0x04) eepromWriteEnable = false;
        return 0xff;
    }
    if (eepromOpcode == eepromReadStatus)
        return eepromProtection | (eepromWriteEnable ? 2 : 0) | (eepromBusyNs ? 1 : 0);
    if (eepromBusyNs) return 0xff;
    if (eepromOpcode == eepromWriteStatus && eepromWriteEnable && eepromPhase == 1) {
        eepromPage[0] = byte;
        eepromPending = true;
        eepromPhase = 2;
    }
    if (eepromOpcode != eepromRead && eepromOpcode != eepromWrite) return 0xff;
    if (eepromPhase == 1) {
        eepromAddress = byte;
        eepromPageOffset = byte & 0x0f;
        eepromPhase = 2;
        if (eepromOpcode == eepromWrite)
            std::copy_n(eeprom.begin() + (byte & 0xf0), eepromPage.size(), eepromPage.begin());
    } else if (eepromOpcode == eepromRead) {
        return eeprom[eepromAddress++];
    } else if (eepromWriteEnable) {
        constexpr unsigned protectedFrom[] = {256, 192, 128, 0};
        if (eepromAddress < protectedFrom[eepromProtection >> 2]) {
            eepromPage[eepromPageOffset] = byte;
            eepromPageOffset = (eepromPageOffset + 1) & 0x0f;
            eepromPending = true;
        }
    }
    return 0xff;
}

void Jornada720Board::advance(uint64_t ns, Sa11x0& gpio) {
    eepromBusyNs -= std::min(ns, eepromBusyNs);
    if (smartCardAtrNs) {
        smartCardAtrNs -= std::min(ns, smartCardAtrNs);
        if (!smartCardAtrNs) {
            smartCardAtrRemaining = smartCardAtr.size();
            signalSmartCard();
        }
    }
    if (penSampleNs) {
        if (ns < penSampleNs) {
            penSampleNs -= ns;
        } else {
            penSampleNs = penIntervalNs - (ns - penSampleNs) % penIntervalNs;
            gpio.setGpio(9, true);
            gpio.setGpio(9, false);
        }
    }
    companion.advance(ns);
    display.advance(ns);
    if (cards.advance(ns)) refreshCards();
}

uint64_t Jornada720Board::nsToEvent() const {
    return std::min({companion.nsToEvent(), penSampleNs ? penSampleNs : UINT64_MAX, cards.nsToEvent(),
                     smartCardAtrNs ? smartCardAtrNs : UINT64_MAX});
}

template <class A> void Jornada720Board::state(A& a) {
    companion.state(a);
    display.state(a);
    a.Do8(mcuCommand).Do8(mcuIndex).DoBool(mcuSelected);
    for (unsigned n = 0; n < heldKeys.size(); ++n) {
        bool down = heldKeys[n];
        a.DoBool(down);
        if constexpr (A::loading) heldKeys[n] = down;
    }
    std::vector<uint8_t> queued(keyEvents.begin(), keyEvents.end());
    a.DoVector(queued, 64).Do8(keysRemaining);
    if constexpr (A::loading) keyEvents.assign(queued.begin(), queued.end());
    a.Do32(penX).Do32(penY).DoBool(penDown).Do64(penSampleNs)
        .DoBuffer(touchSamples.data(), touchSamples.size());
    a.Do8(brightness).Do8(contrast).DoBool(backlightOn).DoBool(contrastOn);
    a.DoBuffer(eeprom.data(), eeprom.size()).DoBuffer(eepromPage.data(), eepromPage.size())
        .Do32(eepromPhase).Do8(eepromOpcode).Do8(eepromAddress).Do8(eepromPageOffset).Do8(eepromProtection)
        .Do64(eepromBusyNs).DoBool(eepromSelected).DoBool(eepromWriteEnable).DoBool(eepromPending);
    a.Require(keysRemaining <= keyEvents.size() && (mcuCommand != 0xa0 || mcuIndex < touchSamples.size()) &&
              (mcuCommand != 0xc0 || mcuIndex < 3), "Jornada MCU state");
    a.Require(penX < S1d13506::width && penY < S1d13506::height && penSampleNs <= penIntervalNs &&
              bool(penSampleNs) == penDown, "Jornada pen state");
    a.Require(eepromPhase <= 2 && eepromPageOffset < eepromPage.size() && !(eepromProtection & ~0x0c) &&
              eepromBusyNs <= eepromWriteNs && (!eepromPending || (eepromSelected && eepromWriteEnable)),
              "Jornada EEPROM state");
}

void Jornada720Board::save(StateWriter& a) const {
    auto saved = *this;
    saved.state(a);
    saved.codec.state(a);
    a.DoBool(saved.headphones).DoBool(saved.micEnabled);
    a.DoEnum(saved.alarmLed, 4).DoBool(saved.alarmButton);
    if (smartCardInserted || smartCardChanged) {
        uint32_t tag = smartCardStateTag;
        a.Do32(tag).DoBool(saved.smartCardInserted).DoBool(saved.smartCardChanged)
            .Do8(saved.smartCardAtrRemaining).Do64(saved.smartCardAtrNs);
    }
    saved.cards.save(a);
}

bool Jornada720Board::load(StateReader& a) {
    // Keep the callbacks bound to this board. Reading state does not drive pins.
    auto next = *this;
    next.state(a);
    next.codec = {};
    next.headphones = next.micEnabled = false;
    if (!a.complete()) {
        next.codec.state(a);
        a.DoBool(next.headphones).DoBool(next.micEnabled);
    }
    next.alarmLed = AlarmLed::off;
    next.alarmButton = false;
    if (!a.complete()) a.DoEnum(next.alarmLed, 4).DoBool(next.alarmButton);
    next.smartCardInserted = next.smartCardChanged = false;
    next.smartCardAtrNs = next.smartCardAtrRemaining = 0;
    if (!a.complete()) {
        auto peek = a;
        uint32_t tag = 0;
        peek.Do32(tag);
        if (tag == smartCardStateTag) {
            a = peek;
            a.DoBool(next.smartCardInserted).DoBool(next.smartCardChanged)
                .Do8(next.smartCardAtrRemaining).Do64(next.smartCardAtrNs);
            if (!a.ok() || next.smartCardAtrRemaining > smartCardAtr.size() || next.smartCardAtrNs > smartCardResetNs ||
                (next.smartCardAtrNs && next.smartCardAtrRemaining) ||
                (!next.smartCardInserted && (next.smartCardAtrNs || next.smartCardAtrRemaining))) return false;
        }
    }
    if (uint8_t(next.alarmLed) == 2 || !next.cards.load(a)) return false;
    next.audioOutput.reset();
    *this = std::move(next);
    return true;
}
