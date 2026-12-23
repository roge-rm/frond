#include "ac97dev_UCB1400.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iterator>

#include "audio_queue.h"
#include "cputil.h"
#include "savestate/savestateAll.h"

namespace {
constexpr uint32_t stateVersion = 0;
constexpr uint32_t periodHz = 44100, fixedRate = 48000;

enum Register : uint8_t {
    regReset = 0x00, regMasterVolume = 0x02, regMicVolume = 0x0e, regDacVolume = 0x18, regRecordSelect = 0x1a,
    regRecordGain = 0x1c, regGeneral = 0x20, regPower = 0x26, regExtendedId = 0x28, regExtendedControl = 0x2a,
    regDacRate = 0x2c, regAdcRate = 0x32, regIoData = 0x5a, regIoDirection = 0x5c, regRisingEnable = 0x5e,
    regFallingEnable = 0x60, regInterruptStatus = 0x62, regTouch = 0x64, regAdcControl = 0x66, regAdcData = 0x68,
    regFeature1 = 0x6a, regFeature2 = 0x6c, regTest = 0x6e, regExtraInterrupt = 0x70,
    regVendor1 = 0x7c, regVendor2 = 0x7e,
};

constexpr uint16_t ioPins = 0x3ff, penPins = 0x3000, interruptPins = 0xf800 | ioPins;
constexpr uint16_t touchModeMask = 0x0300, touchPosition = 0x0200, touchXGround = 0x0030;
constexpr uint16_t recordDown = 1u << 8, muted = 1u << 15, micBoost = 1u << 6;
// Host sound is already amplified, a microphone capsule is about this much quieter.
constexpr double microphoneDb = -40;
constexpr uint16_t adcEnable = 1u << 15, adcStart = 1u << 7, adcValid = 1u << 15;

// Plate and contact resistances in the units the Tungsten C DAL works out from the plate readings.
constexpr int plateX = 280, plateY = 550, contact = 300;
}

struct Ucb1400 {
    PxaAC97* ac97{};
    PxaGpio* gpio{};
    AudioQueue* queue{};
    int8_t irqPin{};

    uint16_t regs[64]{};
    uint16_t status{}, levels{};  // latched interrupts and the pin levels they are taken from
    uint32_t dacPhase{}, adcPhase{};
    uint32_t dacFrame{};

    // Host inputs, not saved.
    int penX{-1}, penY{-1};
    uint16_t ioInputs{ioPins};
    uint16_t aux[4]{}, auxHigh[4]{};
    int8_t auxGate[4]{-1, -1, -1, -1};
    AudioInputSource input{};
    unsigned inputFences{};
    AudioInputRoute inputRoute{};

    uint16_t& Reg(uint8_t address) { return regs[address >> 1]; }
    uint16_t Reg(uint8_t address) const { return regs[address >> 1]; }
    bool PenDown() const { return penX >= 0 && penY >= 0; }

    void Reset() {
        std::fill(std::begin(regs), std::end(regs), uint16_t(0));
        Reg(regReset) = 0x02a0;
        Reg(regMasterVolume) = 0x8000;
        Reg(regMicVolume) = 0x8008;
        Reg(regDacVolume) = 0x8808;
        Reg(regRecordGain) = 0x8000;
        Reg(regExtendedId) = 1;
        Reg(regDacRate) = Reg(regAdcRate) = fixedRate;
        Reg(regVendor1) = 0x5053;
        Reg(regVendor2) = 0x4304;
        status = 0;
        dacPhase = adcPhase = dacFrame = 0;
        levels = Levels();
        UpdateIrq();
    }

    // The pen pins are only pulled up while the touch controller waits for the pen with the X plate released.
    uint16_t Levels() const {
        const uint16_t direction = Reg(regIoDirection);
        const uint16_t io = ((ioInputs & ~direction) | (Reg(regIoData) & direction)) & ioPins;
        const uint16_t touch = Reg(regTouch);
        const bool waiting = !(touch & touchModeMask) && !(touch & touchXGround);
        return io | (waiting ? (PenDown() ? 0 : penPins) : levels & penPins);
    }

    void UpdateLevels() {
        const uint16_t next = Levels();
        status |= (next & ~levels & Reg(regRisingEnable)) | (~next & levels & Reg(regFallingEnable));
        levels = next;
        UpdateIrq();
    }

    void UpdateIrq() { pxaGpioSetState(gpio, irqPin, status != 0); }

    uint16_t AuxCount(unsigned index) const {
        const int gate = auxGate[index];
        return gate >= 0 && (ucb1400IoOutputs(this) & (1u << gate)) ? auxHigh[index] : aux[index];
    }

    // Touch bits 0 to 3 drive X-, X+, Y- and Y+ high and bits 4 to 7 drive the same pins low.
    uint16_t Convert(unsigned input) const {
        if (input >= 4) return AuxCount(input - 4);
        const uint16_t touch = Reg(regTouch);
        const unsigned drive = touch & 0xff;
        if ((touch & touchModeMask) != touchPosition) {
            // One plate across the bias resistor.
            if (drive == 0x12) return 0x100000 / (1024 + plateX);
            if (drive == 0x48) return 0x100000 / (1024 + plateY);
            return 0;
        }
        // With the pen up the floating plate settles mid-scale and no contact current flows.
        if (!PenDown()) return drive == 0x18 ? 1 : 512;
        const bool onX = input < 2;
        if (drive == 0x12 && !onX) return uint16_t(penX);
        if (drive == 0x21 && !onX) return uint16_t(1023 - penX);
        if (drive == 0x84 && onX) return uint16_t(penY);
        if (drive == 0x48 && onX) return uint16_t(1023 - penY);
        if (drive == 0x18 && onX) {
            // Current from Y+ through the contact to X-.
            const int lower = plateX * penX, upper = plateY * penY;
            return uint16_t(std::max<int64_t>(1, int64_t(1024) * lower / (lower + upper + contact * 1024)));
        }
        return 0;
    }

    void Write(uint8_t address, uint16_t value) {
        switch (address) {
            case regReset: Reset(); return;
            case regExtendedId:
            case regAdcData:
            case regVendor1:
            case regVendor2: return;
            case regPower: Reg(address) = value & 0xff00; return;
            case regExtendedControl: Reg(address) = value & 1; return;
            case regIoData:
            case regIoDirection:
                Reg(address) = value & ioPins;
                UpdateLevels();
                return;
            case regRisingEnable:
            case regFallingEnable: Reg(address) = value & interruptPins; return;
            case regInterruptStatus:
                status &= ~value;
                UpdateIrq();
                return;
            case regTouch:
                Reg(address) = value & 0x0fff;
                UpdateLevels();
                return;
            case regAdcControl:
                Reg(address) = value & ~adcStart;
                if (!(value & adcEnable)) Reg(regAdcData) = 0;
                else if (value & adcStart) Reg(regAdcData) = adcValid | (Convert((value >> 2) & 7) & 0x3ff);
                return;
            default: Reg(address) = value;
        }
    }

    uint16_t Read(uint8_t address) const {
        switch (address) {
            case regPower: return Reg(address) | (~(Reg(address) >> 8) & 0x0f);
            case regIoData: return levels & ioPins;
            case regInterruptStatus: return status;
            case regTouch: return Reg(address) | (levels & penPins);
            default: return Reg(address);
        }
    }

    uint32_t Rate(Register rate) const {
        return Reg(regExtendedControl) & 1 ? std::clamp<uint32_t>(Reg(rate), 8000, 48000) : fixedRate;
    }

    // Speaker on the left output and the mono headset on the right, each with its own master volume
    // in 1.5 dB steps down from full. The connected one plays on both host channels.
    uint32_t OutputFrame(uint32_t frame) const {
        static const auto gains = [] {
            std::array<int32_t, 64> table{};
            for (unsigned i = 0; i < table.size(); ++i)
                table[i] = int32_t(std::lround(65536 * std::pow(10.0, -1.5 * i / 20)));
            return table;
        }();
        const uint16_t volume = Reg(regMasterVolume);
        if (volume & muted) return 0;
        const bool headset = inputRoute == AudioInputRoute::externalMic;
        const auto sample = int16_t(headset ? frame >> 16 : frame);
        const auto level = uint16_t(int64_t(sample) * gains[(headset ? volume : volume >> 8) & 0x3f] / 65536);
        return level | uint32_t(level) << 16;
    }

    void Periodic() {
        // The controller's FIFO drains at the DAC rate and each frame is held to fill the 44.1 kHz queue.
        bool playing = false;
        for (dacPhase += Rate(regDacRate); dacPhase >= periodHz; dacPhase -= periodHz) {
            uint32_t frame = 0;
            playing |= pxaAC97clientClientWantData(ac97, Ac97PrimaryAudio, &frame);
            dacFrame = frame;
        }
        playing |= dacFrame != 0;
        if (playing && queue) audioQueuePush(queue, OutputFrame(dacFrame));

        for (adcPhase += Rate(regAdcRate); adcPhase >= periodHz; adcPhase -= periodHz)
            pxaAC97clientClientHaveData(ac97, Ac97PrimaryAudio, RecordFrame());
    }

    // The one ADC feeds both slots.
    bool Recording() const { return !(Reg(regPower) & recordDown) && !(Reg(regRecordSelect) & 0x0707); }

    uint32_t RecordFrame() {
        if (!Recording() || !input.pull || inputFences) return 0;
        const int32_t sample = input.pull(input.context, inputRoute, Rate(regAdcRate), 1);
        const uint16_t gain = Reg(regRecordGain);
        if (gain & muted) return 0;
        const double decibels = microphoneDb + 1.5 * ((gain >> 8) & 15) + (Reg(regMicVolume) & micBoost ? 20 : 0);
        const long level = std::lround(sample * std::pow(10.0, decibels / 20));
        const auto word = uint16_t(std::clamp(level, -32768l, 32767l));
        return word | uint32_t(word) << 16;
    }

    template <typename T>
    void DoSaveLoad(T& helper) {
        for (auto& value : regs) helper.Do16(value);
        helper.Do16(status).Do16(levels).Do32(dacPhase).Do32(adcPhase).Do32(dacFrame);
    }
};

namespace {
bool readRegister(void* context, uint32_t address, uint16_t* value) {
    if (address >= 0x80 || (address & 1)) return false;
    *value = static_cast<Ucb1400*>(context)->Read(uint8_t(address));
    return true;
}

bool writeRegister(void* context, uint32_t address, uint16_t value) {
    if (address >= 0x80 || (address & 1)) return false;
    static_cast<Ucb1400*>(context)->Write(uint8_t(address), value);
    return true;
}
}

Ucb1400* ucb1400Init(PxaAC97* ac97, PxaGpio* gpio, int8_t irqPin) {
    auto* codec = new Ucb1400;
    codec->ac97 = ac97;
    codec->gpio = gpio;
    codec->irqPin = irqPin;
    codec->Reset();
    pxaAC97clientAdd(ac97, Ac97PrimaryAudio, readRegister, writeRegister, codec);
    return codec;
}

void ucb1400Destroy(Ucb1400* codec) { delete codec; }
void ucb1400Periodic(Ucb1400* codec) { codec->Periodic(); }
void ucb1400SetAudioQueue(Ucb1400* codec, AudioQueue* queue) { codec->queue = queue; }

void ucb1400SetInputSource(Ucb1400* codec, const AudioInputSource* source) {
    if (codec->input.disarm) codec->input.disarm(codec->input.context);
    codec->input = source ? *source : AudioInputSource{};
    if (codec->inputFences && codec->input.fence) codec->input.fence(codec->input.context, true);
}

void ucb1400FenceInput(Ucb1400* codec, bool fence) {
    const bool fenced = codec->inputFences != 0;
    if (fence) ++codec->inputFences;
    else if (codec->inputFences) --codec->inputFences;
    if (fenced != bool(codec->inputFences) && codec->input.fence)
        codec->input.fence(codec->input.context, codec->inputFences != 0);
}

void ucb1400SetInputRoute(Ucb1400* codec, AudioInputRoute route) { codec->inputRoute = route; }

AudioInputDemand ucb1400InputDemand(const Ucb1400* codec) {
    if (!codec->Recording()) return {false, codec->inputFences != 0, codec->inputRoute, 0, 0};
    return {true, codec->inputFences != 0, codec->inputRoute, codec->Rate(regAdcRate), 1};
}

void ucb1400SetPen(Ucb1400* codec, int x, int y) {
    const bool down = x >= 0 && y >= 0;
    codec->penX = down ? std::min(x, 1023) : -1;
    codec->penY = down ? std::min(y, 1023) : -1;
    codec->UpdateLevels();
}

void ucb1400SetAux(Ucb1400* codec, Ucb1400Aux input, uint16_t count) {
    codec->aux[unsigned(input)] = std::min<uint16_t>(count, 1023);
    codec->auxGate[unsigned(input)] = -1;
}

void ucb1400SetGatedAux(Ucb1400* codec, Ucb1400Aux input, unsigned gate, uint16_t low, uint16_t high) {
    ucb1400SetAux(codec, input, low);
    codec->auxHigh[unsigned(input)] = std::min<uint16_t>(high, 1023);
    codec->auxGate[unsigned(input)] = int8_t(gate);
}

void ucb1400SetIo(Ucb1400* codec, unsigned pin, bool high) {
    const uint16_t bit = uint16_t(1u << pin) & ioPins;
    codec->ioInputs = high ? codec->ioInputs | bit : codec->ioInputs & ~bit;
    codec->UpdateLevels();
}

uint16_t ucb1400IoOutputs(const Ucb1400* codec) {
    return codec->Reg(regIoData) & codec->Reg(regIoDirection);
}

std::function<void()> ucb1400CaptureInput(Ucb1400* codec) {
    const int x = codec->penX, y = codec->penY;
    return [codec, x, y] { codec->penX = x; codec->penY = y; };
}

template <typename T>
void ucb1400Save(Ucb1400* codec, T& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::ucb1400, stateVersion);
    if (!chunk) ERR("cannot allocate UCB1400 state");
    SaveChunkHelper helper(*chunk);
    codec->DoSaveLoad(helper);
}

template <typename T>
void ucb1400Load(Ucb1400* codec, T& loader, bool preserveInput) {
    auto chunk = loader.GetChunkOrFail(ChunkType::ucb1400, stateVersion, "UCB1400");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    codec->DoSaveLoad(helper);
    if (chunk->HasError() || codec->dacPhase >= periodHz || codec->adcPhase >= periodHz) {
        loader.NotifyError();
        return;
    }
    if (!preserveInput) codec->penX = codec->penY = -1;
    // A pen or jack that changed since the save gives its edge now.
    codec->UpdateLevels();
}

template void ucb1400Save<Savestate<ChunkType>>(Ucb1400*, Savestate<ChunkType>&);
template void ucb1400Save<SavestateProbe<ChunkType>>(Ucb1400*, SavestateProbe<ChunkType>&);
template void ucb1400Load<SavestateLoader<ChunkType>>(Ucb1400*, SavestateLoader<ChunkType>&, bool);
