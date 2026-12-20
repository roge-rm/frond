#pragma once

#include <algorithm>
#include <array>
#include <iostream>
#include <sstream>
#include <utility>
#include <vector>

#include "MagicCapLinkSession.h"
#include "SoC.h"
#include "audio_queue.h"
#include "magiccap_machine.h"

class MagicCapSoc final : public SoC {
   public:
    MagicCapSoc(DeviceType5 type, std::vector<uint8_t> image)
        : machine(std::move(image), type == deviceTypeMotorolaEnvoy ? MagicCap::SonyBoard::envoy
                                                                    : MagicCap::SonyBoard::pic2000),
          link(machine), type(type) {
        ramSize = machine.memory().size();
        displayConfiguration = deviceConfigurationDisplayConfigForDevice(GetDeviceType(), GetDisplayMode());
        if (type == deviceTypeMagicLinkPic2000)
            machine.setAudioOutput(this, [](void* context, const int16_t* samples, unsigned frames, unsigned rate) {
                static_cast<MagicCapSoc*>(context)->QueueAudio(samples, frames, rate);
            });
        HardReset();
    }

    MagicCap::SonyMachine machine;
    MagicCap::LinkSession link;
    bool Halted() const { return halted; }
    uint32_t Pc() const { return machine.registers().pc; }
    std::string StopText() const {
        std::ostringstream text;
        text << "PC 0x" << std::hex << Pc();
        if (const auto& access = machine.unsupportedAccess())
            text << ", unmapped " << (access->write ? "write" : "read") << " at 0x" << access->address;
        return text.str();
    }

    HostUartPort* SerialHostPort() override { return &machine.magicBusSerialPort(); }
    HostInfraredPort* InfraredHostPort() override { return machine.infraredPort(); }
    AudioInputDemand MicrophoneDemand() override { return machine.microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        machine.setMicrophoneSource(audioFenced ? nullptr : microphone);
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        machine.setMicrophoneSource(fenced ? nullptr : microphone);
        ResetAudio();
    }
    bool KeyboardAttached() const override { return keyboard; }
    void AttachKeyboard(bool attached) override {
        keyboard = attached;
        machine.setKeyboardAttached(attached);
    }
    bool KeyboardKey(uint8_t usage, bool down) override { return machine.keyboardKey(usage, down); }

    void Reset() override { ResetBoard(false); }
    void HardReset() override { ResetBoard(true); }
    bool Save() override {
        std::string error;
        if (machine.saveState(saved, error)) return true;
        std::cerr << "Magic Cap: " << error << '\n';
        return false;
    }
    bool Load(size_t size, void* data) override {
        if (!size && !data) return true;
        std::string error;
        if (!machine.loadState(static_cast<const uint8_t*>(data), size, error)) {
            std::cerr << "Magic Cap: " << error << '\n';
            return false;
        }
        SoC::Reset();
        link.detach();
        ResetAudio();
        halted = false;
        dirty = true;
        penHeld = false;
        return true;
    }
    Buffer GetRomData() override {
        const auto& rom = machine.romImage();
        return {rom.size(), const_cast<uint8_t*>(rom.data())};
    }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }

    uint64_t Run(uint64_t maxCycles, uint64_t cyclesPerSecond) override {
        if (halted || !maxCycles || !cyclesPerSecond) return maxCycles;
        const auto hz = CoreHz();
        uint64_t clocks = 0;
        while (clocks < maxCycles) {
            PumpInput();
            const auto grant = unsigned(std::min<uint64_t>(maxCycles - clocks, 65536));
            const auto result = machine.step(std::max(4u, grant));
            if (!result.cycles || result.result == M68k32::StepResult::halted ||
                result.result == M68k32::StepResult::debugStop) {
                halted = true;
                break;
            }
            clocks += result.cycles;
            if (HostInputPending() && clocks >= hz / 1000) break;
        }
        return halted ? maxCycles : std::min(maxCycles, clocks);
    }
    uint64_t CoreHz() const override { return machine.clockHz(); }
    uint64_t GetTime() override { return machine.elapsedNanoseconds(); }
    DeviceType5 GetDeviceType() override { return type; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_480x320; }
    bool LcdEnabled() override { return !machine.isSleeping(); }
    bool PowerSleeping() const override { return machine.isSleeping(); }
    bool PenPanel(int& left, int& top, int& right, int& bottom) const override {
        left = top = 0;
        right = MagicCap::SonyMachine::screenWidth - 1;
        bottom = MagicCap::SonyMachine::screenHeight - 1;
        return true;
    }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        constexpr auto width = MagicCap::SonyMachine::screenWidth;
        constexpr auto height = MagicCap::SonyMachine::screenHeight;
        MagicCap::SonyMachine::Frame frame;
        machine.readFrame(frame);
        first = height;
        last = 0;
        for (unsigned y = 0; y < height; ++y) {
            const auto row = width * y;
            bool changed = dirty;
            for (unsigned x = 0; x < width; ++x) {
                const auto pixel = 0xff000000u | uint32_t(frame[row + x]) * 0x010101u;
                changed |= pixel != pixels[row + x];
                pixels[row + x] = pixel;
            }
            if (changed) {
                first = std::min(first, y);
                last = y;
            }
        }
        ClearFramebufferDirty();
        return first != height ? pixels.data() : nullptr;
    }
    void ResetPendingFrame() override { dirty = false; }
    void JamKey(KeyId key, uint32_t durationMsec) override {
        if (key != keyIdPower) return;
        machine.setPowerButton(true);
        jamEnd = GetTime() + uint64_t(std::max(durationMsec, 16u)) * 1000000;
    }

    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

   protected:
    void OnSetFramebufferDirty() override { dirty = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { ResetAudio(); }
    void OnSetPcmOutputEnabled() override { ResetAudio(); }
    void OnSetPcmSuspended() override { ResetAudio(); }
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    void ResetBoard(bool cold) {
        SoC::Reset();
        link.detach();
        ResetAudio();
        halted = !machine.reset(cold);
        penHeld = false;
        jamEnd = 0;
        dirty = true;
    }

    void ResetAudio() {
        audioPhase = audioRate = 0;
        if (audioQueue) audioQueueClear(audioQueue);
    }

    void QueueAudio(const int16_t* samples, unsigned frames, unsigned rate) {
        if (!audioQueue || !pcmEnabled || pcmSuspended || audioFenced || !rate) return;
        if (audioRate != rate) {
            audioPhase = 0;
            audioRate = rate;
        }
        for (unsigned frame = 0; frame < frames; ++frame) {
            const auto pcm = uint32_t(uint16_t(samples[frame]));
            audioPhase += 44100;
            while (audioPhase >= rate) {
                audioQueuePush(audioQueue, pcm | (pcm << 16));
                audioPhase -= rate;
            }
        }
    }

    void PumpInput() {
        const auto now = GetTime();
        if (jamEnd && now >= jamEnd) {
            machine.setPowerButton(false);
            jamEnd = 0;
        }
        while (keyEventQueue->GetSize()) {
            const auto event = keyEventQueue->Pop();
            if (event.key == keyIdPower) machine.setPowerButton(event.keyDown);
        }
        while (penEventQueue->GetSize()) {
            const auto event = penEventQueue->Peek();
            if (!event.penDown && penHeld && now < penRelease) break;
            if (event.penDown && !penHeld) penRelease = now + 16000000;
            machine.setPen(unsigned(std::max(event.x, 0)), unsigned(std::max(event.y, 0)),
                           event.penDown);
            penHeld = event.penDown;
            penEventQueue->Pop();
        }
    }

    const DeviceType5 type;
    const AudioInputSource* microphone{};
    unsigned audioPhase{}, audioRate{};
    bool audioFenced{};
    std::array<uint32_t, MagicCap::SonyMachine::screenWidth * MagicCap::SonyMachine::screenHeight> pixels{};
    std::vector<uint8_t> saved;
    bool dirty{true}, halted{}, keyboard{}, penHeld{};
    uint64_t jamEnd{}, penRelease{};
};
