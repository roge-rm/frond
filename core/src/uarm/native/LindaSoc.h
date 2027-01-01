#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "CPU.h"
#include "SoC.h"
#include "Nokia9210Firmware.h"
#include "device_profile5.h"
#include "linda_machine.h"

class LindaSoc final : public SoC {
   public:
    static bool Matches(DeviceType5 type, const uint8_t* bytes, size_t size) {
        using namespace nokia9210Firmware;
        return deviceTypeIsLinda5(type) &&
               identify(bytes, size) == (type == deviceTypeNokia9210 ? Model::nokia9210 : Model::nokia9210i);
    }

    static std::unique_ptr<LindaSoc> Create(DeviceType5 type, std::vector<uint8_t> nor, bool fast) {
        if (!Matches(type, nor.data(), nor.size())) return {};
        auto soc = std::unique_ptr<LindaSoc>(new LindaSoc(type, std::move(nor), fast));
        if (!soc->machine.init()) return {};
        return soc;
    }

    uint32_t Pc() const { return cpuGetRegExternal(machine.cpu(), 15); }
    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_640x200; }
    std::optional<FoldView> Fold() const override {
        if (Open()) return FoldView{true, width, height};
        return FoldView{false, LindaCmt::coverWidth, LindaCmt::coverHeight};
    }
    void SetFoldOpen(bool open) override { machine.setLidClosed(!open); }
    uint64_t CoreHz() const override { return deviceProfile5(device)->cpuHz; }
    uint64_t GetTime() override {
        const auto clocks = machine.elapsed(), hz = CoreHz();
        return clocks / hz * 1'000'000'000 + clocks % hz * 1'000'000'000 / hz;
    }
    uint64_t Run(uint64_t cycles, uint64_t) override {
        const auto start = machine.elapsed();
        while (machine.elapsed() - start < cycles) {
            PumpInput();
            const auto left = cycles - (machine.elapsed() - start);
            if (!machine.run(std::min<uint64_t>(left, CoreHz() / 1000), UINT32_MAX)) break;
            if (HostInputPending()) break;
        }
        return machine.elapsed() - start;
    }

    Buffer GetRomData() override { return {firmware.size(), firmware.data()}; }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    bool Save() override {
        std::string why;
        if (machine.saveState(saved, why)) return true;
        std::cerr << why << '\n';
        return false;
    }
    void SetCardSwapOnLoad(bool swapped) { cardSwapped = swapped; }
    bool Load(size_t size, void* bytes) override {
        if (!size) return true;
        const auto* data = static_cast<const uint8_t*>(bytes);
        std::string why;
        if (!machine.loadState({data, data + size}, why, std::exchange(cardSwapped, false))) {
            std::cerr << why << '\n';
            return false;
        }
        // The saved host can't send releases after a new launch.
        machine.setKey(keyIdLid, false);
        machine.setKey(keyIdPower, false);
        for (unsigned i = 0; i < 68; ++i) machine.setKey(KeyId(keyIdGeofoxKeyboard + i), false);
        for (unsigned i = 0; i < 20; ++i) machine.setCoverKey(KeyId(keyIdKeyboard + i), false);
        Forget();
        return true;
    }
    bool Restart() {
        if (!machine.restart()) return false;
        SoC::Reset();
        Forget();
        return true;
    }
    void Reset() override {
        if (!Restart()) std::cerr << "Could not restart the Nokia communicator. Check storage and retry.\n";
    }
    HostUartPort* SerialHostPort() override { return &machine.cablePort(); }
    HostInfraredPort* InfraredHostPort() override { return &machine.infraredPort(); }
    AudioInputDemand MicrophoneDemand() override { return machine.microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        machine.setMicrophoneSource(source);
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        machine.setMicrophoneFenced(fenced);
        UpdateAudioQueue();
    }

    bool KeyboardAttached() const override { return false; }
    bool GuestServicesSupported() const override { return false; }
    bool LcdEnabled() override { return true; }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        const bool open = Open();
        const unsigned columns = open ? width : LindaCmt::coverWidth, rows = open ? height : LindaCmt::coverHeight;
        if (open != shownOpen) redraw = true;
        shownOpen = open;
        const bool on = open ? machine.copyInnerFrame(inner) : machine.copyCoverFrame(cover);
        const auto* panel = open ? inner.data() : cover.data();
        first = rows;
        last = 0;
        for (unsigned y = 0; y < rows; ++y) {
            bool changed = redraw;
            for (unsigned x = 0; x < columns; ++x) {
                const auto i = y * columns + x;
                const uint32_t p = on ? panel[i] : 0, r = p >> 11, g = p >> 5 & 63, b = p & 31;
                const uint32_t rgba = 0xff000000u | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | r << 3 | r >> 2;
                changed |= rgba != pixels[i];
                pixels[i] = rgba;
            }
            if (!changed) continue;
            first = std::min(first, y);
            last = y;
        }
        ClearFramebufferDirty();
        return first <= last ? pixels.data() : nullptr;
    }
    void ResetPendingFrame() override { redraw = false; }
    void SetSdWriteProtect(bool enabled) override {
        cardProtected = enabled;
        machine.protectMmc(enabled);
    }
    void JamKey(KeyId key, uint32_t ms) override {
        machine.setKey(key, true);
        jamKey = key;
        jamEnd = GetTime() + uint64_t(std::max(ms, 16u)) * 1'000'000;
    }

    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

   protected:
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudioQueue(); }
    void OnSetPcmOutputEnabled() override { UpdateAudioQueue(); }
    void OnSetPcmSuspended() override { UpdateAudioQueue(); }
    void OnSdInsert() override {
        cardInserted = machine.mountMmc(cardProtected);
        if (cardInserted) {
            machine.setMmcDoorOpen(false);
            std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
        }
    }
    void OnSdRemount() override {
        if (!machine.mmcInserted()) OnSdInsert();
    }
    void OnSdEject() override {
        machine.setMmcDoorOpen(true);
        machine.unmountMmc();
    }

   private:
    static constexpr unsigned width = LindaInnerIo::width, height = LindaInnerIo::height;
    LindaSoc(DeviceType5 type, std::vector<uint8_t> nor, bool fast)
        : device(type), firmware(std::move(nor)),
          machine(firmware, type == deviceTypeNokia9210 ? LindaMachine::Model::nokia9210 : LindaMachine::Model::nokia9210i,
                  fast ? LindaMachine::Engine::fast : LindaMachine::Engine::exact) {
        ramSize = deviceProfile5(device)->minRam;
        displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, GetDisplayMode());
    }
    bool Open() const { return !machine.lidClosed(); }
    void Forget() {
        jamEnd = keyRelease = 0;
        redraw = true;
        machine.setMicrophoneSource(microphone);
        machine.setMicrophoneFenced(audioFenced);
        UpdateAudioQueue();
    }
    void UpdateAudioQueue() {
        machine.setAudioQueue(pcmEnabled && !pcmSuspended && !audioFenced ? audioQueue : nullptr);
    }

    void PumpInput() {
        const auto now = GetTime();
        if (jamEnd && now >= jamEnd) {
            machine.setKey(jamKey, false);
            jamEnd = 0;
        }
        if (keyEventQueue->GetSize() && now >= keyRelease) {
            const auto event = keyEventQueue->Peek();
            keyEventQueue->Pop();
            machine.setKey(event.key, event.keyDown);
            keyRelease = now + 30'000'000;
        }
        while (penEventQueue->GetSize()) penEventQueue->Pop();
    }

    DeviceType5 device;
    std::vector<uint8_t> firmware, saved;
    LindaMachine machine;
    LindaInnerIo::Frame inner{};
    LindaCmt::CoverFrame cover{};
    std::array<uint32_t, width * height> pixels{};
    KeyId jamKey = keyInvalid;
    uint64_t jamEnd = 0, keyRelease = 0;
    bool redraw = true, shownOpen = true;
    const AudioInputSource* microphone = nullptr;
    bool audioFenced = false;
    bool cardProtected = false, cardSwapped = false;
};
