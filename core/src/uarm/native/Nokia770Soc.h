#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "Nokia770Firmware.h"
#include "SerialHostRoute.h"
#include "SoC.h"
#include "UsbHostBridge.h"
#include "audio_queue.h"
#include "savestate/SavestateLoader.h"
#include "s3c2442_pen.h"
#include "soc_OMAP1710.h"

class Nokia770Soc final : public SoC {
   public:
    Nokia770Soc(Buffer image, uint8_t* flash)
        : kernel(static_cast<const uint8_t*>(image.data), static_cast<const uint8_t*>(image.data) + image.size),
          board(flash, kernel.data(), kernel.size()), pixels(Omap1710::displayWidth * Omap1710::displayHeight) {
        cpu = board.cpu();
        nand = board.flash();
        ramSize = 64u << 20;
        displayConfiguration = deviceConfigurationDisplayConfigForMode(GetDisplayMode());
        board.setMmcCoverOpen(true);
        ConfigureConsole();
    }

    bool SetFastEngine(bool on) {
        const bool supported = board.setFast(on);
        fast = on && supported;
        return supported;
    }
    void Reset() override { Restart(false); }
    void HardReset() override { Restart(true); }

    void Restart(bool powerCycle) {
        SoC::Reset();
        timeOffset = GetTime();
        board.setAudioInput(nullptr);
        board.reboot(kernel.data(), kernel.size(), powerCycle);
        usbAttached = false;
        SetUsbHostHooks(&usbHooks);
        if (usbHooks.replaced) usbHooks.replaced(usbHooks.context);
        cpu = board.cpu();
        nand = board.flash();
        board.setFast(fast);
        SetBattery(battery);
        SetHeadphones(headphones);
        ConfigureConsole();
        if (cardInserted) OnSdInsert();
        else board.setMmcCoverOpen(true);
        std::string error;
        if (!bluetooth.empty() && !board.setBluetooth(bluetooth, error)) std::cerr << error << '\n';
        wifiRequested = false;
        runInstructions = 0;
        shown = 0;
        cycleRemainder = 0;
        pending = false;
        powerRestartPending = false;
        pen = S3cPenPacer{};
        keyPins.fill(KeyPin{});
        UpdateAudioQueue();
        board.setAudioInput(microphone);
        if (microphone) board.setMicrophoneFence(audioFenced);
    }
    bool PowerSleeping() const override { return board.poweredOff(); }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        board.setBatteryLevel(battery.Percent());
        board.setChargerConnected(battery.ExternalPower());
        return true;
    }

    bool HeadphonesSupported() const override { return true; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool inserted) override {
        headphones = inserted;
        board.setHeadphones(inserted);
        return true;
    }

    bool Save() override {
        savestate->Reset();
        // A cold save still captures the NAND and card if a host link or decoder is active.
        if (usbAttached || usbHooks.tick || wifiRequested || !bluetooth.empty() || powerRestartPending ||
            keyEventQueue->GetSize() || penEventQueue->GetSize() || !pen.empty() || !board.canSaveLive())
            return true;
        return savestate->Save(*this);
    }

    template <class State>
    void Save(State& state) {
        auto* chunk = state.GetChunk(ChunkType::nokia770Machine, 1);
        if (!chunk) { state.NotifyError(); return; }
        SaveChunkHelper helper(*chunk);
        helper.Do64(timeOffset).Do64(cycleRemainder).Do64(lastRate).Do64(lastHz)
            .DoBool(cardInserted).DoString(cardInserted ? cardId : "", SD_CARD_ID_MAX_LEN);
        board.saveLive(state);
    }

    bool Load(size_t length, void* bytes) override {
        if (!length) return true;
        if (!bytes || length > (80u << 20) || usbAttached || usbHooks.tick || wifiRequested || !bluetooth.empty())
            return false;
        Omap1710 prepared(nullptr, kernel.data(), kernel.size());
        LiveLoad load{prepared};
        SavestateLoader<ChunkType> loader;
        if (!loader.Load(bytes, length, load) || !board.commitLive(prepared)) return false;

        cpu = board.cpu();
        nand = board.flash();
        board.setFast(fast);
        timeOffset = load.timeOffset;
        cycleRemainder = load.cycleRemainder;
        lastRate = load.lastRate;
        lastHz = load.lastHz;
        runInstructions = board.counts().instructions;
        cardInserted = load.cardInserted;
        preserveMmcOnRemount = cardInserted;
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::memcpy(cardId, load.cardIdentity.data(), load.cardIdentity.size());

        keyEventQueue->Clear();
        penEventQueue->Clear();
        pen = S3cPenPacer{};
        keyPins.fill(KeyPin{});
        powerRestartPending = false;
        if (audioQueue) audioQueueClear(audioQueue);
        shown = board.displayUpdates() - 1;
        pending = false;
        ConfigureConsole();
        SetBattery(battery);
        SetHeadphones(headphones);
        UpdateAudioQueue();
        board.setAudioInput(microphone);
        if (microphone) board.setMicrophoneFence(audioFenced);
        return true;
    }
    Buffer GetRomData() override { return {kernel.size(), kernel.data()}; }
    DeviceType5 GetDeviceType() override { return deviceTypeNokia770; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_800x480; }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}
    uint64_t CoreHz() const override { return Omap1710::cpuHz; }
    uint64_t GetTime() override {
        return timeOffset + uint64_t(__uint128_t(board.counts().cycles) * 1000000000 / CoreHz());
    }
    uint64_t Run(uint64_t cycles, uint64_t hz) override {
        if (!cycles || !hz) return 0;
        const uint64_t rate = FollowsCoreClock() ? std::min(hz, FollowHz()) : hz;
        if (rate != lastRate || hz != lastHz) {
            cycleRemainder = 0;
            lastRate = rate;
            lastHz = hz;
        }
        const auto before = board.counts().cycles;
        const auto goal = before + std::max<uint64_t>(1, uint64_t(__uint128_t(cycles) * rate / hz));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
        const bool wireless = networkSimulation.GetMode() == NetworkSimulation::wireless;
        if (wireless != wifiRequested) {
            wifiRequested = wireless;
            if (!board.setWifiNetwork(wireless)) std::cerr << "Nokia 770: could not start Virtual Wi-Fi\n";
        }
        do {
            PumpInput();
            if (powerRestartPending) break;
            const auto progress = board.counts().cycles;
            auto step = std::min(goal, progress + CoreHz() / 1000);
            if (usbHooks.tick) {
                const auto now = GetTime();
                usbHooks.tick(usbHooks.context, now);
                board.updateUsbIrqs();
                const auto wake = usbHooks.wake(usbHooks.context);
                if (wake != UINT64_MAX) {
                    const auto delay = wake > now ? wake - now : 0;
                    const auto cycles = uint64_t((__uint128_t(delay) * CoreHz() + 999999999) / 1000000000);
                    step = std::min(step, progress + std::max<uint64_t>(cycles, 1));
                }
            }
            board.runUntil(step);
        } while (board.counts().cycles < goal && !HostInputPending() && std::chrono::steady_clock::now() < deadline);
        const auto after = board.counts();
        runInstructions = after.instructions;
        const __uint128_t credit = __uint128_t(after.cycles - before) * hz + cycleRemainder;
        cycleRemainder = uint64_t(credit % rate);
        if (powerRestartPending) Reset();
        return uint64_t(credit / rate);
    }

    void JamKey(KeyId key, uint32_t durationMs) override {
        if (auto* pin = Key(key)) {
            pin->jamUntil = GetTime() + uint64_t(durationMs) * 1000000;
            UpdateKey(key, *pin);
        }
    }
    bool LcdEnabled() override { return board.displayOn(); }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        if (!pending && (!LcdEnabled() || shown == board.displayUpdates())) return nullptr;
        if (!pending) {
            const auto* source = board.displayPixels();
            for (size_t i = 0; i < pixels.size(); ++i) {
                const auto rgb = source[i];
                const auto red = (rgb >> 11) & 31;
                const auto green = (rgb >> 5) & 63;
                const auto blue = rgb & 31;
                pixels[i] = 0xff000000u | uint32_t(blue * 255 / 31) << 16 |
                            uint32_t(green * 255 / 63) << 8 | uint32_t(red * 255 / 31);
            }
            shown = board.displayUpdates();
            pending = true;
        }
        first = 0;
        last = Omap1710::displayHeight - 1;
        return pixels.data();
    }
    void ResetPendingFrame() override { pending = false; }

    bool AttachUsbStorage(UsbHostBridge& bridge, std::string& error) {
        UsbHostBridge::Backend backend{};
        backend.port = [this] { return board.usbPort(); };
        backend.cable = [this](bool attached) {
            usbAttached = attached;
            board.setUsbCable(attached);
        };
        backend.attached = [this] { return usbAttached; };
        backend.defaultCable = [] { return false; };
        backend.paused = [] { return false; };
        backend.time = [this] { return GetTime(); };
        backend.kick = [] {};
        backend.hooks = [this](const UsbHostHooks* hooks) { SetUsbHostHooks(hooks); };
        backend.mode = UsbBusHost::Mode::storageProbe;
        return bridge.Start(std::move(backend), {}, error);
    }

    bool SetBluetooth(const std::string& path, std::string& error) override {
        if (!board.setBluetooth(path, error)) return false;
        bluetooth = path;
        return true;
    }
    std::string BluetoothState() override { return board.bluetoothStatus(); }
    AudioInputDemand MicrophoneDemand() override { return board.audioInputDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        board.setAudioInput(source);
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        board.setMicrophoneFence(fenced);
        UpdateAudioQueue();
    }
    void SetSdWriteProtect(bool enabled) override {
        cardProtected = enabled;
        if (cardInserted) board.setMmcWriteProtect(cardProtected);
    }

   protected:
    void OnSetFramebufferDirty() override {}
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudioQueue(); }
    void OnSetPcmOutputEnabled() override { UpdateAudioQueue(); }
    void OnSetPcmSuspended() override { UpdateAudioQueue(); }
    void OnSdInsert() override {
        preserveMmcOnRemount = false;
        cardInserted = board.mountMmc(cardProtected);
        if (cardInserted) std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
        else board.setMmcCoverOpen(true);
    }
    void OnSdRemount() override {
        if (preserveMmcOnRemount) preserveMmcOnRemount = false;
        else OnSdInsert();
    }
    void OnSdEject() override { board.unmountMmc(); }

   private:
    struct LiveLoad {
        explicit LiveLoad(Omap1710& board) : board(board) {}
        Omap1710& board;
        uint64_t timeOffset = 0, cycleRemainder = 0, lastRate = 0, lastHz = 0;
        bool cardInserted = false;
        std::string cardIdentity;

        void Load(SavestateLoader<ChunkType>& loader) {
            uint32_t version;
            auto* chunk = loader.GetChunkOrFail(ChunkType::nokia770Machine, 1, "Nokia 770 machine", version);
            if (!chunk || version != 1) { loader.NotifyError(); return; }
            LoadChunkHelper helper(*chunk);
            helper.Do64(timeOffset).Do64(cycleRemainder).Do64(lastRate).Do64(lastHz)
                .DoBool(cardInserted).DoString(cardIdentity, SD_CARD_ID_MAX_LEN);
            if (!chunk->IsAtEnd() || timeOffset > UINT64_MAX / 2 ||
                (lastRate ? cycleRemainder >= lastRate || !lastHz : cycleRemainder || lastHz) ||
                (cardInserted ? !sdCardInitialized() || cardIdentity != sdCardGetId() : !cardIdentity.empty())) {
                loader.NotifyError();
                return;
            }
            board.loadLive(loader);
            if (cardInserted != board.liveMmcPresent()) loader.NotifyError();
        }
    };

    // Column then row in the stock OMAP keypad map.
    static constexpr auto matrix = std::array<int, keyIdBack + 1>{
        -1, 0x22, 0x32, 0x30, 0x31, 0x01, 0x21, 0x10, 0x12, 0x11, -1, 0x02, -1, -1, -1, -1, 0x20};
    struct KeyPin {
        uint64_t downUntil = 0, jamUntil = 0;
        bool held = false, delivered = false;
    };

    KeyPin* Key(KeyId key) {
        const auto i = unsigned(key);
        return i < matrix.size() && (key == keyIdPower || matrix[i] >= 0) ? &keyPins[i] : nullptr;
    }
    void UpdateKey(KeyId key, KeyPin& pin) {
        const uint64_t now = GetTime();
        const bool down = pin.held || now < std::max(pin.downUntil, pin.jamUntil);
        if (down == pin.delivered) return;
        if (key == keyIdPower) {
            if (down && board.poweredOff()) {
                powerRestartPending = true;
                return;
            }
            board.setPowerButton(down);
        } else {
            const auto position = matrix[unsigned(key)];
            board.setKey(position >> 4, position & 15, down);
        }
        pin.delivered = down;
    }
    static unsigned Adc(int64_t numerator, int64_t determinant) {
        return unsigned(std::clamp<int64_t>(numerator / determinant, 0, 4095));
    }
    void PumpInput() {
        while (keyEventQueue->GetSize()) {
            const auto event = keyEventQueue->Pop();
            if (auto* pin = Key(event.key)) {
                pin->held = event.keyDown;
                if (pin->held) pin->downUntil = GetTime() + 40000000;
                UpdateKey(event.key, *pin);
            }
        }
        for (unsigned i = 0; i < matrix.size(); ++i)
            if (auto* pin = Key(KeyId(i))) UpdateKey(KeyId(i), *pin);

        while (penEventQueue->GetSize()) {
            const auto event = penEventQueue->Pop();
            if (event.pointer != PenEvent::Pointer::none) continue;
            pen.push(event.penDown, uint16_t(std::clamp(event.x, 0, 799)),
                     uint16_t(std::clamp(event.y, 0, 479)), event.hostMsec * 1000000);
        }
        pen.pump(GetTime(), [this](bool down, uint16_t x, uint16_t y) {
            // Invert Maemo's default ls041y3 panel calibration to reach the requested LCD pixel.
            constexpr int64_t a = 14367, b = -44, d = 87, e = -9852, scale = 65536;
            const int64_t sx = scale * x + 3223480, sy = scale * y - 35293532;
            const int64_t determinant = a * e - b * d;
            board.setTouch(Adc(sx * e - sy * b, determinant), Adc(a * sy - d * sx, determinant), down);
        });
    }
    void SetUsbHostHooks(const UsbHostHooks* hooks) {
        usbHooks = hooks ? *hooks : UsbHostHooks{};
        board.usbPort().SetNotify(usbHooks.pinsChanged, usbHooks.context);
    }
    void ConfigureConsole() {
        if (!std::getenv("FROND_NOKIA770_UART")) return;
        board.setConsole({nullptr, nullptr, [](uint_fast16_t byte, void*) {
            std::fputc(byte & 0xff, stderr);
        }, nullptr});
    }
    void UpdateAudioQueue() {
        board.setAudioQueue(pcmEnabled && !pcmSuspended && !audioFenced ? audioQueue : nullptr);
    }

    std::vector<uint8_t> kernel;
    Omap1710 board;
    std::vector<uint32_t> pixels;
    S3cPenPacer pen;
    std::array<KeyPin, matrix.size()> keyPins{};
    std::string bluetooth;
    UsbHostHooks usbHooks;
    bool usbAttached = false, headphones = false, powerRestartPending = false, preserveMmcOnRemount = false;
    const AudioInputSource* microphone = nullptr;
    uint64_t timeOffset = 0, cycleRemainder = 0, lastRate = 0, lastHz = 0;
    unsigned shown = 0;
    bool pending = false, fast = false, audioFenced = false, wifiRequested = false, cardProtected = false;
};
