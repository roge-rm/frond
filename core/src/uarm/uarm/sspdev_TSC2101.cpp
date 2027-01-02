#include "sspdev_TSC2101.h"

#include <algorithm>
#include <cmath>

#include "audio_queue.h"
#include "cputil.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t stateVersion = 0;

constexpr uint16_t adcStopped = 1u << 14;
constexpr uint16_t resetCode = 0xbb00;
constexpr uint16_t xReady = 0x400, yReady = 0x200, batteryReady = 0x40, aux1Ready = 0x10;
constexpr uint16_t headsetIn = 1u << 12;
// The T3 picks its microphone in the mixer register: bit 4 sends that choice to the ADC, bits 7 to 5 are 1 for the
// handset input and 0 for the headset.
constexpr uint16_t mixerToAdc = 1u << 4, mixerInputMask = 7u << 5, mixerHandset = 1u << 5;
// Host sound is already amplified, a microphone capsule is about this much quieter.
constexpr double microphoneDb = -40;

// Codec power control, set bits are powered down.
constexpr uint16_t headphone1Down = 1u << 12, headphone2Down = 1u << 11, dacDown = 1u << 10, adcDown = 1u << 9,
                   virtualGroundDown = 1u << 8, cellDown = 1u << 7, loudspeakerDown = 1u << 6;

// DAC volume in 0.5 dB steps down from full.
int32_t scale(int16_t sample, unsigned steps) {
    static const auto gains = [] {
        std::array<int32_t, 128> table{};
        for (unsigned i = 0; i < table.size(); ++i)
            table[i] = int32_t(std::lround(65536 * std::pow(10.0, -0.5 * i / 20)));
        return table;
    }();
    return int32_t(int64_t(sample) * gains[steps] / 65536);
}
}

bool Tsc2101::Attach(PxaSsp* bus, PxaI2s* link, PxaGpio* gpioPins, Pins wiring) {
    ssp = bus;
    i2s = link;
    gpio = gpioPins;
    pins = wiring;
    Reset();
    if (!pxaSspAddClient(ssp, Transfer, this)) return false;
    pxaGpioSetNotif(gpio, pins.chipSelect, [](void* context, uint32_t, bool, bool high) {
        auto& chip = *static_cast<Tsc2101*>(context);
        chip.selected = !high;
        chip.commandSeen = false;
    }, this);
    pxaGpioSetNotif(gpio, pins.reset, [](void* context, uint32_t, bool oldState, bool newState) {
        if (oldState && !newState) static_cast<Tsc2101*>(context)->Reset();
    }, this);
    pxaI2sAttach(i2s, this, Frame, [](void* context) { static_cast<Tsc2101*>(context)->Boundary(); });
    return true;
}

void Tsc2101::Detach() {
    if (!ssp) return;
    pxaSspRemoveClient(ssp, this);
    pxaI2sAttach(i2s, nullptr, nullptr, nullptr);
    pxaGpioSetNotif(gpio, pins.chipSelect, nullptr, nullptr);
    pxaGpioSetNotif(gpio, pins.reset, nullptr, nullptr);
    ssp = nullptr;
}

void Tsc2101::Reset() {
    registers = {};
    registers[adcControl] = adcStopped;
    registers[bufferMode] = 0x0200;
    registers[reference] = 0x0002;
    registers[configuration] = 0xffc0;
    registers[resetControl] = 0xffff;
    registers[headsetGain] = 0xff00;
    registers[dacGain] = 0xffff;
    registers[mixerGain] = 0x4580;
    registers[audioControl2] = 0x4410;
    registers[codecPower] = 0xfffc;
    registers[handsetGain] = 0xff00;
    registers[buzzerGain] = 0xc57c;
    page = address = 0;
    commandSeen = reading = false;
    headsetPending = false;
    Boundary();
    RefreshPins();
}

void Tsc2101::RefreshPins() {
    pxaGpioSetState(gpio, pins.penIrq, penX < 0);
    pxaGpioSetState(gpio, pins.headsetIrq, headsetPending);
}

void Tsc2101::SetPen(int x, int y) {
    const bool down = x >= 0 && y >= 0;
    penX = down ? std::min(x, 4095) : -1;
    penY = down ? std::min(y, 4095) : -1;
    RefreshPins();
}

void Tsc2101::SetHeadset(bool in) {
    if (headset == in) return;
    headset = in;
    headsetPending = true;
    RefreshPins();
}

void Tsc2101::SetQueue(AudioQueue* newQueue) {
    if (queue == newQueue) return;
    // The first attach after a load keeps the restored resampler phase.
    if (queue) {
        Boundary();
        audioQueueClear(queue);
    }
    queue = newQueue;
    if (queue) audioQueueClear(queue);
}

// The guest stopped or changed its stream. What it already sent still plays.
void Tsc2101::Boundary() {
    resampler = {};
    if (queue) audioQueueEnd(queue);
}

uint_fast16_t Tsc2101::Transfer(void* context, uint_fast8_t bits, uint_fast16_t value) {
    auto& chip = *static_cast<Tsc2101*>(context);
    if (!chip.selected || bits != 16) return 0;
    if (!chip.commandSeen) {
        chip.commandSeen = true;
        chip.reading = value & 0x8000;
        chip.page = (value >> 11) & 15;
        chip.address = (value >> 5) & 63;
        return 0;
    }
    const unsigned index = chip.page * 64u + chip.address;
    chip.address = (chip.address + 1) & 63;
    if (index >= registerCount) return 0;
    if (chip.reading) return chip.Read(uint8_t(index));
    chip.Write(uint8_t(index), uint16_t(value));
    return 0;
}

uint16_t Tsc2101::Read(uint8_t index) {
    switch (index) {
        case dataX: registers[adcStatus] &= ~xReady; break;
        case dataY: registers[adcStatus] &= ~yReady; break;
        case dataBattery: registers[adcStatus] &= ~batteryReady; break;
        case dataAux1: registers[adcStatus] &= ~aux1Ready; break;
        case powerStatus: return PowerStatus();
        case audioControl7: {
            const uint16_t value = (registers[index] & ~headsetIn) | (headset ? headsetIn : 0);
            headsetPending = false;
            RefreshPins();
            return value;
        }
    }
    return registers[index];
}

void Tsc2101::Write(uint8_t index, uint16_t value) {
    if (index < adcControl || index == adcStatus || index == powerStatus) return;
    if (index == resetControl) {
        if (value == resetCode) Reset();
        return;
    }
    registers[index] = value;
    if (index == adcControl && !(value & adcStopped)) Convert(value);
}

void Tsc2101::Convert(uint16_t control) {
    // The result is ready before the guest can poll for it.
    const auto finish = [this](Register data, int value, uint16_t ready) {
        registers[data] = uint16_t(std::max(value, 0));
        registers[adcStatus] |= ready;
    };
    switch ((control >> 10) & 15) {
        case 3: finish(dataX, penX, xReady); break;
        case 4: finish(dataY, penY, yReady); break;
        case 6: finish(dataBattery, battery, batteryReady); break;
        case 8: finish(dataAux1, aux1, aux1Ready); break;
    }
}

uint16_t Tsc2101::PowerStatus() const {
    const uint16_t down = registers[codecPower];
    return (down & headphone1Down ? 0x8000 : 0) | (down & headphone2Down ? 0x4000 : 0) | 0x2000 |
           (down & virtualGroundDown ? 0x1000 : 0) | (down & loudspeakerDown ? 0x0800 : 0) |
           (down & cellDown ? 0x0400 : 0);
}

uint32_t Tsc2101::Frame(void* context, uint32_t frame, bool playing, bool msbJustified,
                        uint32_t numerator, uint32_t denominator) {
    auto& chip = *static_cast<Tsc2101*>(context);
    const uint32_t recorded = !msbJustified && numerator && denominator ? chip.RecordFrame(numerator, denominator) : 0;
    if (!chip.queue || !playing || msbJustified || !numerator || !denominator) return recorded;
    const uint16_t down = chip.registers[codecPower], gain = chip.registers[dacGain];
    int32_t left = 0, right = 0;
    if (!(down & dacDown)) {
        if (!(gain & 0x8000)) left = scale(int16_t(frame), (gain >> 8) & 127);
        if (!(gain & 0x80)) right = scale(int16_t(frame >> 16), gain & 127);
    }
    if (chip.headset) {
        if (down & headphone1Down) left = 0;
        if (down & headphone2Down) right = 0;
    } else {
        left = right = down & loudspeakerDown ? 0 : (left + right) / 2;
    }
    if (!chip.resampler.RateIs(numerator, denominator)) {
        chip.Boundary();
        chip.resampler.SetRate(numerator, denominator);
    }
    chip.resampler.Push(chip.queue, left, right);
    return recorded;
}

void Tsc2101::SetInputSource(const AudioInputSource* source) {
    if (input.disarm) input.disarm(input.context);
    input = source ? *source : AudioInputSource{};
    if (inputFences && input.fence) input.fence(input.context, true);
}

void Tsc2101::FenceInput(bool fence) {
    const bool fenced = inputFences != 0;
    if (fence) ++inputFences;
    else if (inputFences) --inputFences;
    if (fenced != bool(inputFences) && input.fence) input.fence(input.context, inputFences != 0);
}

bool Tsc2101::Recording() const {
    return pxaI2sReceiveEnabled(i2s) && !(registers[codecPower] & adcDown);
}

AudioInputDemand Tsc2101::InputDemand() const {
    AudioInputDemand demand;
    demand.fenced = inputFences != 0;
    demand.route = headset ? AudioInputRoute::externalMic : AudioInputRoute::internalMic;
    demand.active = Recording();
    if (demand.active) pxaI2sGetRate(i2s, demand.rateNumerator, demand.rateDenominator);
    return demand;
}

// The one ADC feeds both channels, through the gain of the input it is switched to.
uint32_t Tsc2101::RecordFrame(uint32_t numerator, uint32_t denominator) {
    if (!Recording() || !input.pull || inputFences) return 0;
    const auto route = headset ? AudioInputRoute::externalMic : AudioInputRoute::internalMic;
    const int32_t sample = input.pull(input.context, route, numerator, denominator);
    const uint16_t mixer = registers[mixerGain];
    const bool handset = (mixer & mixerToAdc) && (mixer & mixerInputMask) == mixerHandset;
    const uint16_t gain = registers[handset ? handsetGain : headsetGain];
    if (gain & 0x8000) return 0;
    const long level = std::lround(sample * std::pow(10.0, (microphoneDb + 0.5 * ((gain >> 8) & 127)) / 20));
    const auto word = uint16_t(std::clamp(level, -32768l, 32767l));
    return word | uint32_t(word) << 16;
}

std::function<void()> Tsc2101::CaptureInput() {
    const int x = penX, y = penY;
    return [this, x, y] { penX = x; penY = y; };
}

template <typename T>
void Tsc2101::Save(T& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::tsc2101, stateVersion);
    if (!chunk) ERR("cannot allocate TSC2101 state");
    SaveChunkHelper helper(*chunk);
    Serialize(helper);
}

template <typename T>
void Tsc2101::Load(T& loader, bool preserveInput) {
    auto chunk = loader.GetChunkOrFail(ChunkType::tsc2101, stateVersion, "TSC2101");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    const bool plugged = headset;
    Serialize(helper);
    // A jack that changed since the save gives its edge now.
    if (headset != plugged) headsetPending = true;
    headset = plugged;
    if (chunk->HasError() || page > 15 || address > 63 || !resampler.Valid()) {
        loader.NotifyError();
        return;
    }
    if (!preserveInput) penX = penY = -1;
    if (queue) audioQueueClear(queue);
    RefreshPins();
}

template void Tsc2101::Save<Savestate<ChunkType>>(Savestate<ChunkType>&);
template void Tsc2101::Save<SavestateProbe<ChunkType>>(SavestateProbe<ChunkType>&);
template void Tsc2101::Load<SavestateLoader<ChunkType>>(SavestateLoader<ChunkType>&, bool);
