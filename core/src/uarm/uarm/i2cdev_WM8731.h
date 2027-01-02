#pragma once

#include <array>
#include <cmath>

#include "audio_input.h"
#include "cputil.h"
#include "i2s_resampler.h"
#include "pxa_I2C.h"
#include "savestate/savestateAll.h"

class Wm8731 {
public:
    bool Attach(PxaI2c* bus) {
        return pxaI2cDeviceAdd(bus, [](void* context, ActionI2C action, uint_fast8_t value) {
            return static_cast<Wm8731*>(context)->Transfer(action, value);
        }, this);
    }

    void SetQueue(AudioQueue* next) {
        if (queue == next) return;
        // The first attach after a load keeps the restored resampler phase.
        if (queue) {
            Boundary();
            audioQueueClear(queue);
        }
        queue = next;
        if (queue) audioQueueClear(queue);
    }

    // The guest stopped or changed its stream. What it already sent still plays.
    void Boundary() {
        resampler = {};
        if (queue) audioQueueEnd(queue);
    }

    void Output(uint32_t frame, bool playing, bool msb, uint32_t numerator,
                uint32_t denominator, bool speaker, unsigned headphoneChannels) {
        if (!queue || !playing || !numerator || !denominator || !Format(msb)) return;
        // The PXA supplies BCLK and LRCLK. The sampling register configures the codec's filters.
        const bool dac = !(registers[6] & 0x18) && (registers[4] & 0x10) && !(registers[5] & 8);
        int32_t left = 0, right = 0;
        if (dac) {
            if (registers[7] & 0x20) frame = (frame >> 16) | (frame << 16);
            left = int16_t(frame);
            right = int16_t(frame >> 16);
        }
        int32_t l = headphoneChannels & 1 ? Scale(left, gains[registers[2] & 0x7f]) : 0;
        int32_t r = headphoneChannels & 2 ? Scale(right, gains[registers[3] & 0x7f]) : 0;
        if (speaker) l = r = (left + right) / 2;
        if (!resampler.RateIs(numerator, denominator)) {
            Boundary();
            resampler.SetRate(numerator, denominator);
        }
        resampler.Push(queue, Clamp(l), Clamp(r));
    }

    void SetInputSource(const AudioInputSource* source) {
        if (input.disarm) input.disarm(input.context);
        input = source ? *source : AudioInputSource{};
        if (inputFences && input.fence) input.fence(input.context, true);
    }

    void FenceInput(bool fence) {
        const bool wasFenced = inputFences != 0;
        if (fence) ++inputFences;
        else if (inputFences) --inputFences;
        if (wasFenced != bool(inputFences) && input.fence)
            input.fence(input.context, inputFences != 0);
    }

    AudioInputDemand InputDemand(bool receive, bool msb, bool bias, uint32_t numerator,
                                 uint32_t denominator) const {
        const bool active = receive && bias && numerator && denominator && Format(msb) &&
                            !(registers[6] & 6) && (registers[4] & 6) == 4;
        return {active, inputFences != 0, AudioInputRoute::externalMic, numerator, denominator};
    }

    uint32_t InputFrame(const AudioInputDemand& demand) {
        if (!demand.active || demand.fenced || !input.pull) return 0;
        const int32_t sample = input.pull(input.context, demand.route, demand.rateNumerator,
                                          demand.rateDenominator);
        // MICBOOST adds 20 dB before the mono source is sent to both ADC channels.
        const auto level = uint16_t(Clamp(sample * (registers[4] & 1 ? 10 : 1)));
        return level | (uint32_t(level) << 16);
    }

    template <typename T>
    void Save(T& state) const {
        auto* chunk = state.GetChunk(ChunkType::wm8731, 0);
        if (!chunk) ERR("cannot allocate WM8731 state");
        SaveChunkHelper helper(*chunk);
        auto codec = *this;
        codec.Serialize(helper);
    }

    template <typename T>
    void Load(T& loader) {
        Wm8731 codec;
        if (loader.HasChunk(ChunkType::wm8731)) {
            auto* chunk = loader.GetChunkOrFail(ChunkType::wm8731, 0, "WM8731");
            if (!chunk) return;
            LoadChunkHelper helper(*chunk);
            codec.Serialize(helper);
            if (chunk->HasError() || codec.phase > complete || !codec.resampler.Valid() ||
                std::any_of(codec.registers.begin(), codec.registers.end(),
                            [](uint16_t value) { return value > 0x1ff; })) {
                loader.NotifyError();
                return;
            }
        }
        registers = codec.registers;
        phase = codec.phase;
        first = codec.first;
        resampler = codec.resampler;
        if (queue) audioQueueClear(queue);
    }

private:
    static constexpr std::array<uint16_t, 10> defaults{
        0x097, 0x097, 0x079, 0x079, 0x00a, 0x008, 0x09f, 0x00a, 0, 0
    };
    inline static const auto gains = [] {
        std::array<int32_t, 128> table{};
        for (int code = 0x30; code < int(table.size()); ++code)
            table[code] = std::lround(65536.0 * std::pow(10.0, (code - 0x79) / 20.0));
        return table;
    }();

    enum Phase : uint8_t { idle, address, firstByte, secondByte, complete };
    std::array<uint16_t, defaults.size()> registers = defaults;
    uint8_t phase{idle}, first{};
    I2sResampler resampler{};
    AudioQueue* queue{};
    AudioInputSource input{};
    unsigned inputFences{};

    bool Format(bool msb) const {
        return (registers[9] & 1) && !(registers[6] & 0x80) && (registers[7] & 0xcf) == (msb ? 1 : 2);
    }
    static int32_t Clamp(int32_t value) { return std::clamp(value, -32768, 32767); }
    static int32_t Scale(int32_t sample, int32_t gain) { return int64_t(sample) * gain / 65536; }

    void WriteRegister(unsigned reg, uint16_t value) {
        if (reg == 15) {
            registers = defaults;
            Boundary();
        } else if (reg < registers.size()) {
            registers[reg] = value;
            if (reg <= 3 && (value & 0x100)) registers[reg ^ 1] = value & 0xff;
        }
    }

    uint_fast8_t Transfer(ActionI2C action, uint8_t value) {
        if (action == i2cStart || action == i2cRestart) phase = address;
        else if (action == i2cStop) phase = idle;
        else if (action == i2cTx) {
            switch (phase) {
                case address:
                    phase = value == (0x1b << 1) ? firstByte : idle;
                    return phase == firstByte;
                case firstByte:
                    first = value;
                    phase = secondByte;
                    return true;
                case secondByte:
                    WriteRegister(first >> 1, ((first & 1) << 8) | value);
                    phase = complete;
                    return true;
                default:
                    return false;
            }
        }
        return 0;
    }

    template <typename T>
    void Serialize(T& helper) {
        helper.Do(typename T::Pack8() << phase << first);
        for (auto& reg : registers) helper.Do16(reg);
        resampler.Serialize(helper);
    }
};
