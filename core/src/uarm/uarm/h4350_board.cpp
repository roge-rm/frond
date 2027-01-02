#include "h4350_board.h"

#include "h4350_bluetooth.h"

#include <algorithm>
#include <cstring>

#include "SoC.h"
#include "audio_queue.h"
#include "mem.h"
#include "pxa_GPIO.h"
#include "pxa_I2C.h"
#include "pxa_I2S.h"
#include "pxa_SSP.h"
#include "savestate/savestateAll.h"
#include "sspdev_AD7873.h"

namespace {
constexpr unsigned gpioMask = 0;
constexpr unsigned gpioDirection = 1;
constexpr unsigned gpioOut = 2;
constexpr unsigned gpioTrigger = 3;
constexpr unsigned gpioEdge = 4;
constexpr unsigned gpioLevel = 5;
constexpr unsigned gpioInterrupt = 9;
constexpr unsigned gpioAltFunction = 10;
constexpr unsigned asicIrqPin = 9;
constexpr unsigned sdIrqPin = 8, sdDetectPin = 2;
constexpr uint32_t sdConfigBase = 0x10000400, sdControlBase = 0x10001000;
constexpr unsigned acDetectPin = 4;
constexpr unsigned batteryDoorPin = 5;
constexpr unsigned penIrqPin = 27;
constexpr unsigned powerKeyPin = 0;
constexpr unsigned keyboardBank = 1;
constexpr unsigned keyboardIrq = 1;
constexpr unsigned recordBank = 3;
constexpr unsigned recordPin = 2;
constexpr unsigned lcdPowerBank = 3;
constexpr unsigned lcdPowerPin = 11;
constexpr unsigned lcdPowerGoodPin = 12;
constexpr unsigned chargeDonePin = 14;
constexpr unsigned codecBank = 2, codecPowerPin = 7;
constexpr unsigned bluetoothBank = 2, bluetoothSupplyPin = 12, bluetoothRunPin = 15;
constexpr unsigned wlanPowerBank = 2, wlanPowerPin = 11;
constexpr unsigned wlanResetBank = 3, wlanResetPin = 15;
constexpr unsigned headphonesBank = 3, headphonesDetectPin = 7, speakerEnablePin = 13;
constexpr unsigned backlightBank = 1;
constexpr uint16_t backlightEnable = 1 << 10;
constexpr uint16_t batteryMuxA = 1 << 9, batteryMuxB = 1 << 10;
constexpr uint16_t batteryIdEnable = 1 << 4;
constexpr uint16_t spiIdle = 1 << 2;
constexpr uint16_t spiStart = 0x8010;
constexpr uint16_t spiClock = 1 << 2;
constexpr uint16_t ledEnable = 1 << 4, ledAutoStop = 1 << 5;
constexpr uint32_t boardStateVersion = 4;

unsigned batteryMillivolts(unsigned percent) {
    return percent <= 30 ? 3720 + 2 * percent : 3780 + 320 * (percent - 30) / 70;
}

constexpr uint8_t frontScancodes[] = {
    0x0a, 0x0b, 0x0e, 0x0f,
    0x39, 0x1c, 0x38, 0x11, 0x14,
};
constexpr uint8_t keyboardScancodes[] = {
    0x1a, 0x12, 0x13, 0x10, 0x24, 0x19, 0x15, 0x16, 0x1e, 0x17,
    0x22, 0x23, 0x1b, 0x18, 0x2c, 0x21, 0x25, 0x1d, 0x26, 0x1f,
    0x2a, 0x2b, 0x20, 0x28, 0x34, 0x29, 0x35, 0x2d, 0x2e, 0x27,
    0x32, 0x33, 0x30, 0x3c, 0x31, 0x3d, 0x36, 0x37, 0x2f,
};

bool openBus(void*, uint32_t, uint_fast8_t size, bool write, void* data) {
    if (!write) std::memset(data, 0xff, size);
    return true;
}

}

H4350Board::~H4350Board() {
    DisarmMicrophone();
    audioQueue = nullptr;
    if (audioLink) pxaI2sAttach(audioLink, nullptr, nullptr, nullptr);
    if (audioControl) pxaI2cDeviceRemove(audioControl, this);
    if (touchscreen) pxaSspRemoveClient(touchBus, touchscreen);
    ad7873Destroy(touchscreen);
}

bool H4350Board::Attach(ArmMem* mem, PxaGpio* gpioPins, PxaSsp* ssp, SoC& machine, Reschedule reschedule) {
    soc = &machine;
    gpio = gpioPins;
    touchBus = ssp;
    touchscreen = ad7873Init(touchBus, gpio, penIrqPin, true);
    if (!wifi.Attach(mem, gpio, machine, reschedule)) return false;
    Reset();
    return memRegionAdd(mem, 0, 64u << 20, H4350Doc::Controller::Access, &flash) &&
           memRegionAdd(mem, asicBase, 0x2000, AccessAsic, this) &&
           memRegionAdd(mem, sdConfigBase, 0x100, AccessSd, this) &&
           memRegionAdd(mem, sdControlBase, 0x400, AccessSd, this) &&
           memRegionAdd(mem, latchBase, 64u << 20, AccessLatch, this);
}

bool H4350Board::AttachAudio(PxaI2c* control, PxaI2s* link) {
    if (!pxaI2cDeviceAdd(control, [](void* context, ActionI2C action, uint_fast8_t byte) -> uint_fast8_t {
            auto& board = *static_cast<H4350Board*>(context);
            switch (action) {
                case i2cStart:
                case i2cRestart:
                    board.codecAddressPending = true;
                    board.codecSelected = false;
                    break;
                case i2cStop:
                    board.codecAddressPending = board.codecSelected = false;
                    board.codec.stop();
                    break;
                case i2cTx:
                    if (board.codecAddressPending) {
                        board.codecAddressPending = false;
                        board.codecSelected = (byte >> 1) == Uda1380::address &&
                                              board.AsicOutputHigh(codecBank, codecPowerPin);
                        if (board.codecSelected) board.codec.start(byte);
                    } else if (board.codecSelected) board.codec.write(byte);
                    return board.codecSelected;
                case i2cRx:
                    return board.codecSelected ? board.codec.read() : 0;
            }
            return 0;
        }, this)) return false;
    audioControl = control;
    audioLink = link;
    pxaI2sAttach(link, this,
        [](void* context, uint32_t frame, bool playing, bool msb, uint32_t n, uint32_t d) {
            return static_cast<H4350Board*>(context)->AudioFrame(frame, playing, msb, n, d);
        }, [](void* context) { static_cast<H4350Board*>(context)->AudioBoundary(); });
    return true;
}

void H4350Board::Reset() {
    flash.Reset();
    banks = {};
    for (auto& bank : banks) bank.registers[gpioMask] = 0xffff;
    leds = {};
    ledStartedAt = {};
    spiControl = spiTx = spiRx = spiInterrupt = 0;
    spiPending = keyboardPolling = false;
    scancodes.clear();
    keysDown.fill(0);
    clockEnable = clockSelect = interruptMask = interruptPrescale = interruptTimebase = 0;
    sdControl = extSelect = extReset = 0;
    sd.Reset();
    wifi.Reset();
    RefreshBluetoothPower();
    RefreshSdPins();
    latch = 0;
    codec.reset();
    codecAddressPending = codecSelected = false;
    AudioBoundary();
    ad7873Reset(touchscreen);
    pxaGpioSetState(gpio, powerKeyPin, true);
    SetAsicGpioInput(recordBank, recordPin, true);
    SetHeadphones(headphones);
    SetAsicGpioInput(keyboardBank, keyboardIrq, false);
    // The OAL waits for GPIO1 high during power initialisation.
    pxaGpioSetState(gpio, 1, true);
    SetBattery(battery);
    RefreshIrq();
}

template <typename H> void H4350Board::State(H& helper) {
    for (auto& bank : banks)
        helper.DoBuffer16(bank.registers.data(), bank.registers.size())
            .Do16(bank.inputs).Do16(bank.connected).Do16(bank.edges);
    for (auto& led : leds) helper.DoBuffer16(led.data(), led.size());
    helper.Do16(spiControl).Do16(spiTx).Do16(spiRx).Do16(spiInterrupt)
        .Do(typename H::BoolPack() << spiPending << keyboardPolling)
        .Do16(clockEnable).Do16(clockSelect).Do16(interruptMask).Do16(interruptPrescale)
        .Do16(interruptTimebase).Do16(sdControl).Do16(extSelect).Do16(extReset).Do8(latch)
        .DoBuffer(keysDown.data(), keysDown.size());
    flash.State(helper);
}

template <typename H> void H4350Board::AudioState(H& helper) {
    codec.state(helper);
    helper.Do(typename H::BoolPack() << codecAddressPending << codecSelected)
        .Do32(outputPhase).Do64(outputSum[0]).Do64(outputSum[1]);
}

template <typename T> void H4350Board::Save(T& savestate) {
    auto* chunk = savestate.GetChunk(ChunkType::h4350Board, boardStateVersion);
    if (!chunk) {
        savestate.NotifyError();
        return;
    }
    SaveChunkHelper helper(*chunk);
    State(helper);
    helper.Do32(scancodes.size());
    for (uint8_t scan : scancodes) helper.Do8(scan);
    for (auto& start : ledStartedAt) helper.Do64(start);
    AudioState(helper);
    sd.State(helper);
    wifi.Save(helper);
    ad7873Save(touchscreen, savestate, ChunkType::h4350Touch);
}

void H4350Board::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version;
    auto* chunk = loader.GetChunkOrFail(ChunkType::h4350Board, boardStateVersion, "h4350 board", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    State(helper);
    uint32_t count = 0;
    helper.Do32(count);
    scancodes.clear();
    for (uint32_t i = 0; i < count && !chunk->HasError(); ++i) {
        uint8_t scan = 0;
        helper.Do8(scan);
        scancodes.push_back(scan);
    }
    ledStartedAt = {};
    if (version >= 1)
        for (auto& start : ledStartedAt) helper.Do64(start);
    legacyAudioState = version < 2;
    if (legacyAudioState) {
        codec = Uda1380{};
        codecAddressPending = codecSelected = false;
        AudioBoundary();
        if (audioQueue) audioQueueClear(audioQueue);
    } else AudioState(helper);
    if (version >= 3) sd.State(helper);
    else sd.Reset();
    if (!wifi.Load(helper, version >= 4, AsicOutputHigh(wlanPowerBank, wlanPowerPin),
                   AsicOutputHigh(wlanResetBank, wlanResetPin))) {
        loader.NotifyError();
        return;
    }
    uint32_t numerator{}, denominator{};
    pxaI2sGetRate(audioLink, numerator, denominator);
    if (chunk->HasError() || !flash.StateValid() || !codec.stateValid() || !sd.StateValid() ||
        (codecAddressPending && codecSelected) ||
        (outputPhase && (outputPhase >= numerator || !pxaI2sClocking(audioLink))) ||
        outputSum[0] < -32768 * int64_t(outputPhase) || outputSum[0] > 32767 * int64_t(outputPhase) ||
        outputSum[1] < -32768 * int64_t(outputPhase) || outputSum[1] > 32767 * int64_t(outputPhase)) {
        loader.NotifyError();
        return;
    }
    ad7873Load(touchscreen, loader, Ad7873LoadInput::restore, ChunkType::h4350Touch);
    SetBattery(battery);
}

void H4350Board::AttachBluetooth(TiH4Bluetooth& radio) {
    bluetooth = &radio;
    RefreshBluetoothPower();
}

void H4350Board::RefreshBluetoothPower() {
    if (bluetooth)
        bluetooth->SetPower(AsicOutputHigh(bluetoothBank, bluetoothSupplyPin) &&
                            AsicOutputHigh(bluetoothBank, bluetoothRunPin));
}

bool H4350Board::AsicOutputHigh(unsigned index, unsigned pin) const {
    const auto& bank = banks[index].registers;
    return (bank[gpioOut] & bank[gpioDirection]) & (1u << pin);
}

void H4350Board::SetHeadphones(bool in) {
    headphones = in;
    SetAsicGpioInput(headphonesBank, headphonesDetectPin, !in);
}

void H4350Board::SetAudioQueue(AudioQueue* queue) {
    if (queue == audioQueue) return;
    if (audioQueue) audioQueueClear(audioQueue);
    audioQueue = queue;
    if (audioQueue) audioQueueClear(audioQueue);
}

// The guest stopped or changed its stream. What it already sent still plays.
void H4350Board::AudioBoundary() {
    outputPhase = 0;
    outputSum[0] = outputSum[1] = 0;
    if (audioQueue) audioQueueEnd(audioQueue);
}

void H4350Board::SetMicrophoneSource(const AudioInputSource* source) {
    DisarmMicrophone();
    if (!source) return;
    microphone = *source;
    if (microphoneFences && microphone.fence) microphone.fence(microphone.context, true);
}

void H4350Board::DisarmMicrophone() {
    if (microphone.disarm) microphone.disarm(microphone.context);
    microphone = {};
}

void H4350Board::FenceMicrophone(bool on) {
    const bool before = microphoneFences != 0;
    if (on) ++microphoneFences;
    else if (microphoneFences) --microphoneFences;
    if (before != (microphoneFences != 0) && microphone.fence)
        microphone.fence(microphone.context, microphoneFences != 0);
}

AudioInputDemand H4350Board::MicrophoneDemand() const {
    AudioInputDemand demand;
    demand.active = !soc->PowerSleeping() && pxaI2sReceiveEnabled(audioLink) &&
                    AsicOutputHigh(codecBank, codecPowerPin) && codec.adcOn();
    demand.fenced = microphoneFences != 0;
    pxaI2sGetRate(audioLink, demand.rateNumerator, demand.rateDenominator);
    return demand;
}

uint32_t H4350Board::AudioFrame(uint32_t tx, bool playing, bool msb, uint32_t n, uint32_t d) {
    const auto pack = [](int16_t left, int16_t right) {
        return uint16_t(left) | (uint32_t(uint16_t(right)) << 16);
    };
    const bool powered = AsicOutputHigh(codecBank, codecPowerPin);
    if (playing) {
        int16_t left = 0, right = 0;
        if (!msb && powered && codec.dacOn() &&
            (headphones ? codec.headphoneDriverOn() : AsicOutputHigh(headphonesBank, speakerEnablePin))) {
            left = int16_t(tx);
            right = int16_t(tx >> 16);
            codec.play(left, right);
        }
        ResampleAudio(left, right, n, d);
    }
    if (!powered || !codec.adcOn() || !pxaI2sReceiveEnabled(audioLink) || !microphone.pull || microphoneFences)
        return 0;
    int16_t in[2];
    codec.record(microphone.pull(microphone.context, AudioInputRoute::internalMic, n, d), in);
    return pack(in[0], in[1]);
}

void H4350Board::ResampleAudio(int16_t left, int16_t right, uint32_t numerator, uint32_t denominator) {
    // Weight each input frame by how much of the 44.1 kHz output frame it spans.
    uint32_t remaining = 44100 * denominator;
    while (remaining) {
        const auto part = std::min(remaining, numerator - outputPhase);
        outputSum[0] += int64_t(left) * part;
        outputSum[1] += int64_t(right) * part;
        remaining -= part;
        outputPhase += part;
        if (outputPhase != numerator) continue;
        if (audioQueue) {
            const auto l = uint16_t(outputSum[0] / numerator);
            const auto r = uint16_t(outputSum[1] / numerator);
            audioQueuePush(audioQueue, l | (uint32_t(r) << 16));
        }
        outputPhase = 0;
        outputSum[0] = outputSum[1] = 0;
    }
}

template void H4350Board::Save(Savestate<ChunkType>&);
template void H4350Board::Save(SavestateProbe<ChunkType>&);

void H4350Board::Touch(int x, int y) {
    const bool down = x >= 0 && y >= 0;
    // The factory calibration points put higher ADC counts at the upper left.
    const int rawX = 848 - 703 * std::clamp(x, 0, 239) / 239;
    const int rawY = 828 - 657 * std::clamp(y, 0, 319) / 319;
    ad7873PenInput(touchscreen, down ? rawX : -1, down ? rawY : -1);
    ad7873Periodic(touchscreen);
}

void H4350Board::SetBattery(const BatteryPower& value) {
    battery = value;
    pxaGpioSetState(gpio, acDetectPin, !battery.ExternalPower());
    SetAsicGpioInput(lcdPowerBank, chargeDonePin, battery.ExternalPower() && !battery.ChargeInProgress());
    ad7873setVbatt(touchscreen, batteryMillivolts(battery.Percent()));
    RefreshBatteryAdc();
}

void H4350Board::SetBatteryDoorOpen(bool open) {
    pxaGpioSetState(gpio, batteryDoorPin, open);
}

bool H4350Board::BatteryDoorOpen() const {
    return pxaGpioInputLevel(gpio, batteryDoorPin);
}

void H4350Board::RefreshBatteryAdc() {
    const auto& bankD = banks[lcdPowerBank].registers;
    const auto& bankB = banks[backlightBank].registers;
    const auto mux = bankD[gpioDirection] & bankD[gpioOut] & (batteryMuxA | batteryMuxB);
    unsigned tenthsMv = 0;
    if (!mux) {
        // The battery driver scales this input by 1.255 before applying its voltage curve.
        tenthsMv = (batteryMillivolts(battery.Percent()) + 2) * 10'000 / 1255;
    } else if (mux == batteryMuxA) {
        tenthsMv = 14'000;  // The backup cell is kept at 1.4 V.
    } else if (mux == (batteryMuxA | batteryMuxB)) {
        // B4 selects the pack identification resistor instead of the thermistor.
        tenthsMv = (bankB[gpioDirection] & bankB[gpioOut] & batteryIdEnable) ? 17'500 : 14'500;
    }
    ad7873setVauxCount(touchscreen, (tenthsMv * 4096 + 16'500) / 33'000);
}

bool H4350Board::BacklightEnabled() const {
    const auto& bank = banks[backlightBank].registers;
    return bank[gpioDirection] & bank[gpioOut] & backlightEnable;
}

bool H4350Board::LedLit(unsigned index, uint64_t now) const {
    const auto& led = leds[index];
    if (!(led[0] & ledEnable) || !(clockEnable & (0x40 << index)) ||
        !(banks[2].registers[gpioAltFunction] & (1 << index))) return false;
    const unsigned period = led[1] & 0xfff;
    if (!period) return false;
    const uint64_t tick = 500'000'000u >> std::min<unsigned>(13, led[0] & 0xf);
    const uint64_t elapsed = (now - std::min(now, ledStartedAt[index])) / tick;
    return (!(led[0] & ledAutoStop) || elapsed / period < led[3]) &&
           elapsed % period < (led[2] & 0xfff);
}

AttentionState H4350Board::Attention(uint64_t now) const {
    return {LedLit(1, now) ? AttentionState::amber : uint8_t{0}, false, LedLit(0, now)};
}

void H4350Board::Key(KeyId key, bool down) {
    if (key == keyIdPower) {
        pxaGpioSetState(gpio, powerKeyPin, !down);
        return;
    }
    if (key == keyIdVoice) {
        SetAsicGpioInput(recordBank, recordPin, !down);
        return;
    }
    uint8_t scan;
    if (key >= keyIdHard1 && key <= keyIdSelect) scan = frontScancodes[key - keyIdHard1];
    else if (key >= keyIdKeyboard && unsigned(key - keyIdKeyboard) < std::size(keyboardScancodes))
        scan = keyboardScancodes[key - keyIdKeyboard];
    else return;

    const auto mask = uint8_t(1 << (scan & 7));
    auto& downBits = keysDown[scan / 8];
    downBits = (downBits & ~mask) | (down ? mask : 0);
    const bool wasEmpty = scancodes.empty();
    scancodes.push_back(scan | (down ? 0 : 0x80));
    if (wasEmpty) SetAsicGpioInput(keyboardBank, keyboardIrq, true);
}

void H4350Board::ReleaseInput() {
    Touch(-1, -1);
    Key(keyIdPower, false);
    Key(keyIdVoice, false);
    for (unsigned scan = 0; scan < keysDown.size() * 8; ++scan) {
        if (!(keysDown[scan / 8] & (1 << (scan & 7)))) continue;
        if (scancodes.empty()) SetAsicGpioInput(keyboardBank, keyboardIrq, true);
        scancodes.push_back(scan | 0x80);
    }
    keysDown.fill(0);
}

void H4350Board::TransferKeyboard() {
    spiPending = false;
    spiRx = 0;
    if (uint8_t(spiTx) || !keyboardPolling) return;
    keyboardPolling = false;
    if (scancodes.empty()) return;
    spiRx = scancodes.front();
    scancodes.pop_front();
    SetAsicGpioInput(keyboardBank, keyboardIrq, false);
    if (!scancodes.empty()) SetAsicGpioInput(keyboardBank, keyboardIrq, true);
}

uint16_t H4350Board::Bank::Pending() const {
    const uint16_t inputsEnabled = connected & ~registers[gpioDirection];
    const uint16_t activeLevels = ~(inputs ^ registers[gpioLevel]) & ~registers[gpioTrigger];
    return (edges | activeLevels) & inputsEnabled;
}

void H4350Board::SetAsicGpioInput(unsigned index, unsigned pin, bool high) {
    if (index >= banks.size() || pin >= 16) return;
    auto& bank = banks[index];
    const uint16_t bit = 1u << pin;
    const bool wasHigh = (bank.inputs & bit) != 0;
    bank.connected |= bit;
    bank.inputs = (bank.inputs & ~bit) | (high ? bit : 0);
    if (high != wasHigh && (bank.registers[gpioTrigger] & bit) &&
        !(bank.registers[gpioDirection] & bit) && high == bool(bank.registers[gpioEdge] & bit))
        bank.edges |= bit;
    RefreshIrq();
}

uint16_t H4350Board::InterruptStatus() const {
    uint16_t status = 0;
    for (unsigned i = 0; i < banks.size(); ++i)
        if (banks[i].Pending() & ~banks[i].registers[gpioMask]) status |= 1u << i;
    return status;
}

void H4350Board::RefreshIrq() {
    pxaGpioSetState(gpio, asicIrqPin, (interruptMask & 1) && InterruptStatus());
}

void H4350Board::SetSdCard(VSD* card, bool signalChange) {
    sd.SetCard(card, signalChange);
    RefreshSdPins();
}

void H4350Board::SetSdWriteProtected(bool locked) { sd.SetWriteProtected(locked); }

void H4350Board::RefreshSdPins() {
    pxaGpioSetState(gpio, sdDetectPin, !sd.Present());
    pxaGpioSetState(gpio, sdIrqPin, !sd.Irq());
}

bool H4350Board::AccessSd(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& board = *static_cast<H4350Board*>(context);
    const bool config = address < sdControlBase;
    const unsigned offset = address - (config ? sdConfigBase : sdControlBase);
    const unsigned lane = offset & 3;
    if ((size != 1 && size != 2 && size != 4) || lane + size > 4) return false;
    const unsigned reg = offset - lane;
    const bool irqWasAsserted = board.sd.Irq();
    auto* bytes = static_cast<uint8_t*>(data);
    if (write) {
        uint16_t value = 0, mask = 0;
        for (unsigned i = 0; i < size && lane + i < 2; ++i) {
            value |= uint16_t(bytes[i]) << (8 * (lane + i));
            mask |= 0xffu << (8 * (lane + i));
        }
        if (mask && config) board.sd.WriteConfig(reg, value, mask);
        if (mask && !config) board.sd.WriteControl(reg, value, mask);
    } else {
        const uint32_t value = config && !reg ? 0xffffffffu
                              : lane >= 2 ? 0
                              : config ? board.sd.ReadConfig(reg) : board.sd.ReadControl(reg);
        for (unsigned i = 0; i < size; ++i) bytes[i] = value >> (8 * (lane + i));
    }
    if (irqWasAsserted != board.sd.Irq()) pxaGpioSetState(board.gpio, sdIrqPin, !board.sd.Irq());
    return true;
}

bool H4350Board::AccessAsic(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    const unsigned offset = address - asicBase;
    const unsigned lane = offset & 3;
    if ((size != 1 && size != 2 && size != 4) || lane + size > 4) return false;
    auto& board = *static_cast<H4350Board*>(context);
    if (write) {
        const auto* bytes = static_cast<const uint8_t*>(data);
        uint16_t value = 0, mask = 0;
        for (unsigned i = 0; i < size && lane + i < 2; ++i) {
            value |= uint16_t(bytes[i]) << (8 * (lane + i));
            mask |= 0xffu << (8 * (lane + i));
        }
        if (mask) board.WriteAsic(offset - lane, value, mask);
    } else {
        auto* bytes = static_cast<uint8_t*>(data);
        const uint32_t value = board.ReadAsic(offset - lane);
        for (unsigned i = 0; i < size; ++i) bytes[i] = value >> (8 * (lane + i));
    }
    return true;
}

uint16_t H4350Board::ReadAsic(unsigned offset) const {
    if (offset < 0x400) {
        const auto& bank = banks[offset >> 8];
        const auto reg = (offset & 0xff) / 4;
        if (reg == gpioInterrupt) return bank.Pending();
        if (reg == 12) {
            const uint16_t outputs = bank.registers[gpioDirection];
            return (bank.inputs & ~outputs) | (bank.registers[gpioOut] & outputs);
        }
        return reg < bank.registers.size() ? bank.registers[reg] : 0;
    }
    if (offset >= 0x700 && offset <= 0x810 && (offset & 0xff) <= 0x10)
        return leds[(offset >> 8) - 7][(offset & 0xff) / 4];
    switch (offset) {
        case 0x400: return spiControl;
        case 0x404: return spiTx;
        case 0x408: return spiRx;
        case 0x40c: return spiInterrupt;
        case 0x410: return spiIdle;
        case 0xa00: return clockEnable;
        case 0xa04: return clockSelect;
        case 0xb00: return interruptMask;
        case 0xb04: return InterruptStatus();
        case 0xb08: return interruptPrescale;
        case 0xb0c: return interruptTimebase;
        case 0xe00: return sdControl;
        case 0x1100: return extSelect;
        case 0x1104: return extReset;
        default: return 0;
    }
}

void H4350Board::WriteAsic(unsigned offset, uint16_t value, uint16_t mask) {
    const auto update = [value, mask](uint16_t& reg) { reg = (reg & ~mask) | value; };
    if (offset < 0x400) {
        auto& bank = banks[offset >> 8];
        const auto reg = (offset & 0xff) / 4;
        const bool codecWasPowered = &bank == &banks[codecBank] && AsicOutputHigh(codecBank, codecPowerPin);
        if (reg == gpioInterrupt) {
            if (&bank == &banks[keyboardBank] && (bank.edges & mask & ~value & (1u << keyboardIrq)))
                keyboardPolling = true;
            bank.edges &= value | ~mask;
        }
        else if (reg < bank.registers.size()) update(bank.registers[reg]);
        if (reg == gpioOut || reg == gpioDirection) {
            if (&bank == &banks[bluetoothBank]) RefreshBluetoothPower();
            if (&bank == &banks[wlanPowerBank] || &bank == &banks[wlanResetBank])
                wifi.SetLines(AsicOutputHigh(wlanPowerBank, wlanPowerPin),
                              AsicOutputHigh(wlanResetBank, wlanResetPin));
            if (codecWasPowered && !AsicOutputHigh(codecBank, codecPowerPin)) {
                codec.reset();
                codecAddressPending = codecSelected = false;
                AudioBoundary();
            }
            if (&bank == &banks[lcdPowerBank] || &bank == &banks[backlightBank]) RefreshBatteryAdc();
            if (&bank == &banks[lcdPowerBank]) {
                // The display driver waits for D12 to follow the panel supply on D11.
                const bool powered = bank.registers[gpioOut] & bank.registers[gpioDirection] & (1u << lcdPowerPin);
                SetAsicGpioInput(lcdPowerBank, lcdPowerGoodPin, powered);
            }
        }
        RefreshIrq();
        return;
    }
    if (offset >= 0x700 && offset <= 0x810 && (offset & 0xff) <= 0x10) {
        const unsigned index = (offset >> 8) - 7;
        auto& reg = leds[index][(offset & 0xff) / 4];
        const bool wasEnabled = reg & ledEnable;
        update(reg);
        if ((offset & 0xff) == 0 && !wasEnabled && (reg & ledEnable)) ledStartedAt[index] = soc->GetTime();
        return;
    }
    switch (offset) {
        case 0x400:
            update(spiControl);
            if (spiPending && (spiControl & spiStart) == spiStart && (clockEnable & spiClock))
                TransferKeyboard();
            break;
        case 0x404:
            update(spiTx);
            spiPending = true;
            break;
        case 0x40c: update(spiInterrupt); break;
        case 0xa00: update(clockEnable); break;
        case 0xa04: update(clockSelect); break;
        case 0xb00:
            update(interruptMask);
            RefreshIrq();
            break;
        case 0xb08: update(interruptPrescale); break;
        case 0xb0c: update(interruptTimebase); break;
        case 0xe00:
            update(sdControl);
            sd.SetSuspended(sdControl & 1);
            RefreshSdPins();
            break;
        case 0x1100: update(extSelect); break;
        case 0x1104:
            update(extReset);
            if (extReset & 1) {
                spiRx = 0;
                spiPending = keyboardPolling = false;
                scancodes.clear();
                banks[keyboardBank].edges &= ~(1u << keyboardIrq);
                SetAsicGpioInput(keyboardBank, keyboardIrq, false);
            }
            break;
    }
}

bool H4350Board::AccessLatch(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& board = *static_cast<H4350Board*>(context);
    auto* bytes = static_cast<uint8_t*>(data);
    if (write) {
        if (address == latchBase) board.latch = bytes[0];
    } else if (address == latchBase) {
        std::memset(data, 0, size);
        bytes[0] = board.latch;
    } else {
        // Retail boards have no Super I/O device on the upper CS5 window.
        return openBus(context, address, size, write, data);
    }
    return true;
}
