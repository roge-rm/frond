#include "netpad_ac97.h"

#include <algorithm>
#include <array>

#include "ac97dev_WM9712L.h"
#include "machine_state_archive.h"

namespace {
constexpr uint64_t linkFrameNs = 20834;
constexpr unsigned receiveIrq = 1u << 4, transmitIrq = 1u << 3;
constexpr unsigned rxEmpty = 1, txFull = 0x10, regBusy = 0x80;
}

NetPadAc97::NetPadAc97() : codec(wm9712LInitStandalone(), wm9712LFreeStandalone) {}

void NetPadAc97::reset() {
    wm9712LResetStandalone(codec.get());
    commandAt = inputAt = outputAt = UINT64_MAX;
    control = command = data = 0;
    outputHz = 48000;
    inputHz = 0;
    variableRate = false;
    input.clear();
    output.clear();
}

void NetPadAc97::updateCapture(uint64_t ns) {
    // The ADC still clocks samples into the FIFO when the mixer is muted or routed away from the mic.
    if (!powered() || !inputHz || !wm9712LMonoCapturePowered(codec.get())) inputAt = UINT64_MAX;
    else if (inputAt == UINT64_MAX)
        inputAt = ns + 1'000'000'000 / (variableRate ? inputHz : 48000);
}

bool NetPadAc97::access(unsigned offset, unsigned width, bool write, uint32_t& value, uint64_t ns) {
    if (width != 2) return false;
    if (!write) {
        switch (offset) {
            case 0:
                value = input.empty() ? 0 : input.front();
                if (!input.empty()) input.pop_front();
                return true;
            case 2: value = command; return true;
            case 4: value = data; return true;
            case 6: value = control; return true;
            case 8:
                value = (input.empty() ? rxEmpty : 0) | (output.size() == depth ? txFull : 0) |
                        (commandAt != UINT64_MAX ? regBusy : 0);
                return true;
            default: return false;
        }
    }
    switch (offset) {
        case 0:
            if (powered() && output.size() < depth) {
                output.push_back(uint16_t(value));
                if (outputAt == UINT64_MAX)
                    outputAt = ns + 1'000'000'000 / (variableRate ? outputHz : 48000);
            }
            return true;
        case 2:
            if (powered() && commandAt == UINT64_MAX) {
                command = value & 0x7f;
                commandAt = ns + linkFrameNs;
            }
            return true;
        case 4: data = value; return true;
        case 6:
            // Bit 0 releases reset, bit 1 runs the link and bit 2 flushes captured samples.
            if (!(value & 1) && (control & 1)) reset();
            control = value;
            if (value & 4) input.clear();
            if (!powered()) {
                commandAt = inputAt = outputAt = UINT64_MAX;
                input.clear();
                output.clear();
            } else {
                updateCapture(ns);
            }
            return true;
        case 8: return false;
        default: return false;
    }
}

uint64_t NetPadAc97::nextEvent() const {
    return std::min({commandAt, inputAt, outputAt});
}

unsigned NetPadAc97::advance(uint64_t ns, const Microphone& microphone, const Speaker& speaker) {
    unsigned irq = 0;
    for (uint64_t at = nextEvent(); at != UINT64_MAX && at <= ns; at = nextEvent()) {
        if (commandAt == at) {
            commandAt = UINT64_MAX;
            const uint8_t address = command & 0x7e;
            if (command & 1) {
                data = 0xffff;
                wm9712LReadRegister(codec.get(), address, data);
            } else {
                wm9712LWriteRegister(codec.get(), address, data);
                if (address == 0) {
                    inputHz = 0;
                    outputHz = 48000;
                    variableRate = false;
                }
                if (address == 0x2a) variableRate = data & 1;
                if (address == 0x2c) outputHz = std::clamp<unsigned>(data, 8000, 48000);
                if (address == 0x32) inputHz = std::clamp<unsigned>(data, 8000, 48000);
                updateCapture(at);
            }
        }
        if (inputAt == at) {
            inputAt += 1'000'000'000 / (variableRate ? inputHz : 48000);
            const int16_t captured = wm9712LMonoCapture(codec.get(), microphone ? microphone() : 0);
            if (input.size() < depth) {
                input.push_back(uint16_t(captured) & 0xfffc);
                if (input.size() == depth / 2 && !(control & 4)) irq |= receiveIrq;
            }
        }
        if (outputAt == at) {
            const auto sample = int16_t(output.front());
            output.pop_front();
            outputAt = output.empty() ? UINT64_MAX : at + 1'000'000'000 / (variableRate ? outputHz : 48000);
            if (speaker) speaker(at, wm9712LMonoPlayback(codec.get(), sample));
            if (output.size() == depth / 2) irq |= transmitIrq;
        }
    }
    return irq;
}

template <class A> void NetPadAc97::visit(A& a) {
    a.Do64(commandAt).Do64(inputAt).Do64(outputAt).Do16(control).Do16(command).Do16(data)
        .Do32(inputHz).Do32(outputHz).DoBool(variableRate);
    for (auto* fifo : {&input, &output}) {
        uint8_t count = fifo->size();
        std::array<uint16_t, depth> samples{};
        std::copy(fifo->begin(), fifo->end(), samples.begin());
        a.Do8(count).DoBuffer16(samples.data(), samples.size());
        a.Require(count <= depth, "AC97 FIFO");
        if constexpr (A::loading)
            if (a.ok()) fifo->assign(samples.begin(), samples.begin() + count);
    }
    wm9712LStandaloneState(codec.get(), a);
    a.Require(command < 0x80 && (inputHz == 0 || (inputHz >= 8000 && inputHz <= 48000)) &&
                  outputHz >= 8000 && outputHz <= 48000 && (output.empty() == (outputAt == UINT64_MAX)) &&
                  (powered() || (nextEvent() == UINT64_MAX && input.empty())) &&
                  (inputAt == UINT64_MAX || (inputHz && wm9712LMonoCapturePowered(codec.get()))),
              "AC97 link");
}

void NetPadAc97::state(StateReader& archive) { visit(archive); }
void NetPadAc97::state(StateWriter& archive) { visit(archive); }
