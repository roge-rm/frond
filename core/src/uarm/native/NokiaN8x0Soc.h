#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

#include <SDL_audio.h>

#include "NokiaN8x0Firmware.h"
#include "PosixCompat.h"
#include "SoC.h"
#include "UsbHostBridge.h"
#include "audio_queue.h"
#include "pxa270_OHCI.h"
#include "s3c2442_pen.h"
#include "savestate/SavestateLoader.h"
#include "soc_OMAP2420.h"

class NokiaN8x0Soc final : public SoC {
public:
    NokiaN8x0Soc(DeviceType5 type, Buffer image, uint8_t* flash)
        : device(type),
          kernel(static_cast<const uint8_t*>(image.data), static_cast<const uint8_t*>(image.data) + image.size),
          board(type == deviceTypeNokiaN810 ? Omap2420::Model::n810 : Omap2420::Model::n800,
                kernel, flash, partitions(), consoleCommand),
          pixels(Omap2420::displayWidth * Omap2420::displayHeight) {
        cpu = board.cpu();
        nand = board.flashStorage();
        ramSize = Omap2420::ramSize;
        displayConfiguration = deviceConfigurationDisplayConfigForMode(GetDisplayMode());
        ConfigureConsole();
        board.setStorageCover(0, true);
        board.setStorageCover(1, true);
    }

    bool SetFastEngine(bool enabled) {
        fast = enabled && board.setFast(true);
        if (!enabled) board.setFast(false);
        return enabled == fast;
    }

    void Reset() override { Restart(false); }
    void HardReset() override { Restart(true); }

    void Restart(bool powerCycle) {
        SoC::Reset();
        timeOffset = GetTime();
        board.reboot(kernel, partitions(), consoleCommand, fast, powerCycle);
        cpu = board.cpu();
        pending = false;
        shown = 0;
        remainder = rateBefore = hostRateBefore = 0;
        runInstructions = 0;
        keys.fill({});
        pen = {};
        wifiRequested = false;
        SetBattery(battery);
        SetHeadphones(headphones);
        if (cardInserted) OnSdInsert();
        else board.setStorageCover(0, true);
        if (secondInserted) Sd2Insert();
        else board.setStorageCover(1, true);
        SetSlideOpen(slideOpen);
        SetKeyboardLocked(keyboardLocked);
        SetCameraOpen(cameraOpen);
        SetCameraTurned(cameraTurned);
        ConfigureConsole();
        UpdateAudioQueue();
        board.setAudioInputSource(microphone);
        board.fenceAudioInput(audioFenced);
        board.setCameraSource(camera);
        if (gpsSource == "manual") board.setGpsPosition(gpsManual);
        else if (gpsSource == "host") board.useHostGps();
        if (!fmSamples.empty()) board.setFmStation(fmFrequency, {this, ReadFmSample});
        if (!bluetooth.empty()) {
            std::string error;
            board.setBluetooth(bluetooth, error);
        }
        board.setUsbCable(usbAttached);
        if (usbGuestHost.Attached()) {
            usbGuestHost.ResetMedia();
            board.setUsbHostPeripheral(&usbGuestHost);
        }
        SetUsbHostHooks(&usbHooks);
        if (usbHooks.replaced) usbHooks.replaced(usbHooks.context);
    }

    Buffer GetRomData() override { return {kernel.size(), kernel.data()}; }
    Buffer GetMemoryData() override { return {0, nullptr}; }
    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_800x480; }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

    bool Save() override {
        savestate->Reset();
        if (std::any_of(keys.begin(), keys.end(), [](const auto& pin) { return pin.delivered; }) ||
            keyEventQueue->GetSize() || penEventQueue->GetSize() || !pen.empty() ||
            !board.canSaveLive()) return true;
        return savestate->Save(*this);
    }
    template <class S> void Save(S& state) {
        auto* record = state.GetChunk(ChunkType::nokiaN8x0Machine, 1);
        if (!record) { state.NotifyError(); return; }
        SaveChunkHelper header(*record);
        header.Do32(uint32_t(device)).Do64(timeOffset).Do64(remainder).Do64(rateBefore).Do64(hostRateBefore)
            .DoBool(slideOpen).DoBool(keyboardLocked).DoBool(cameraOpen).DoBool(cameraTurned)
            .DoBool(cardInserted).DoBool(secondInserted)
            .DoString(cardInserted ? cardId : "", SD_CARD_ID_MAX_LEN)
            .DoString(secondInserted ? sdCardStore(1).getId() : "", SD_CARD_ID_MAX_LEN);
        board.saveLive(state);
    }
    bool Load(size_t bytes, void* data) override {
        if (!bytes) return true;
        if (!data || bytes > (140u << 20)) return false;
        LiveLoad load{*this,
            Omap2420(device == deviceTypeNokiaN810 ? Omap2420::Model::n810 : Omap2420::Model::n800,
                     kernel, static_cast<uint8_t*>(nullptr), partitions(), consoleCommand)};
        SavestateLoader<ChunkType> loader;
        if (!loader.Load(data, bytes, load) || !board.commitLive(load.target)) return false;
        cpu = board.cpu();
        nand = board.flashStorage();
        board.setFast(fast);
        timeOffset = load.timeOffset;
        remainder = load.remainder;
        rateBefore = load.rate;
        hostRateBefore = load.hostRate;
        slideOpen = load.slide;
        keyboardLocked = load.lock;
        cameraOpen = load.open;
        cameraTurned = load.turned;
        cardInserted = load.card;
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::memcpy(cardId, load.cardIdentity.data(), load.cardIdentity.size());
        secondInserted = load.second;
        preserveSdOnRemount = cardInserted;
        shown = board.displayFrames() - 1;
        pending = false;
        runInstructions = board.instructions();
        ConfigureConsole();
        SetBattery(battery);
        SetHeadphones(headphones);
        UpdateAudioQueue();
        return true;
    }
    bool HeadphonesSupported() const override { return true; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool inserted) override {
        headphones = inserted;
        board.setHeadphones(inserted);
        return true;
    }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        board.setBatteryLevel(value.Percent());
        board.setChargerConnected(value.ExternalPower());
        return true;
    }

    void ForwardClock(uint64_t seconds) override { board.forwardClock(seconds); }
    uint64_t CoreHz() const override { return Omap2420::cpuHz; }
    uint64_t GetTime() override {
        return timeOffset + uint64_t(__uint128_t(board.cycles()) * 1000000000 / CoreHz());
    }
    uint64_t Run(uint64_t cycles, uint64_t hostRate) override {
        if (!cycles || !hostRate) return 0;
        const uint64_t rate = FollowsCoreClock() ? std::min(hostRate, FollowHz()) : hostRate;
        if (rate != rateBefore || hostRate != hostRateBefore) {
            remainder = 0;
            rateBefore = rate;
            hostRateBefore = hostRate;
        }
        const uint64_t before = board.cycles();
        const uint64_t goal = before + std::max<uint64_t>(1, __uint128_t(cycles) * rate / hostRate);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
        const bool wifi = networkSimulation.GetMode() == NetworkSimulation::wireless;
        if (wifi != wifiRequested) {
            wifiRequested = wifi;
            board.setWifiNetwork(wifi);
        }
        do {
            PumpInput();
            const uint64_t now = GetTime();
            auto next = std::min(goal, board.cycles() + CoreHz() / 1000);
            if (usbHooks.tick) {
                usbHooks.tick(usbHooks.context, now);
                const uint64_t wake = usbHooks.wake(usbHooks.context);
                if (wake != UINT64_MAX) {
                    const uint64_t delay = wake > now ? wake - now : 0;
                    next = std::min(next, board.cycles() + std::max<uint64_t>(1,
                        (__uint128_t(delay) * CoreHz() + 999999999) / 1000000000));
                }
            }
            board.runUntil(next);
        } while (board.cycles() < goal && !HostInputPending() && std::chrono::steady_clock::now() < deadline);
        runInstructions = board.instructions();
        const __uint128_t credit = __uint128_t(board.cycles() - before) * hostRate + remainder;
        remainder = uint64_t(credit % rate);
        return uint64_t(credit / rate);
    }

    void JamKey(KeyId key, uint32_t milliseconds) override {
        const unsigned i = unsigned(key);
        if (i >= keys.size() || (!LinuxKey(i) && key != keyIdPower)) return;
        keys[i].holdUntil = GetTime() + uint64_t(milliseconds) * 1000000;
        UpdateKey(i);
    }
    bool LcdEnabled() override { return board.displayVisible(); }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        if (!pending && (!LcdEnabled() || shown == board.displayFrames())) return nullptr;
        if (!pending) {
            const auto* source = board.displayPixels();
            for (size_t i = 0; i < pixels.size(); ++i) {
                const uint16_t rgb = source[i];
                pixels[i] = 0xff000000u | uint32_t((rgb & 31) * 255 / 31) << 16 |
                    uint32_t(((rgb >> 5) & 63) * 255 / 63) << 8 | uint32_t((rgb >> 11) * 255 / 31);
            }
            pending = true;
            shown = board.displayFrames();
        }
        first = 0;
        last = Omap2420::displayHeight - 1;
        return pixels.data();
    }
    void ResetPendingFrame() override { pending = false; }

    bool AttachUsbStorage(UsbHostBridge& bridge, std::string& error) {
        if (usbGuestHost.Attached()) {
            error = "Disconnect the USB host device first.";
            return false;
        }
        UsbHostBridge::Backend backend{};
        backend.port = [this] { return board.usbPort(); };
        backend.cable = [this](bool on) { usbAttached = on; board.setUsbCable(on); };
        backend.attached = [this] { return usbAttached; };
        backend.defaultCable = [] { return false; };
        backend.paused = [] { return false; };
        backend.time = [this] { return GetTime(); };
        backend.kick = [] {};
        backend.hooks = [this](const UsbHostHooks* hooks) { SetUsbHostHooks(hooks); };
        backend.mode = UsbBusHost::Mode::storageProbe;
        return bridge.Start(std::move(backend), {}, error);
    }

    bool SetGuestUsbHost(const std::string& argument) {
        if (argument == "off") {
            board.setUsbHostPeripheral(nullptr);
            usbGuestHost.Eject();
            return true;
        }
        if (usbAttached || usbGuestHost.Attached()) return false;
        if (argument == "keyboard") {
            if (!usbGuestHost.AttachAccessory(Pxa270Ohci::Accessory::keyboard)) return false;
        } else if (argument == "mouse") {
            if (!usbGuestHost.AttachAccessory(Pxa270Ohci::Accessory::mouse)) return false;
        } else if (!frondPosix::IsAbsolutePath(argument) || !usbGuestHost.OpenDrive(argument)) return false;
        board.setUsbHostPeripheral(&usbGuestHost);
        return true;
    }
    std::string GuestUsbHostState() const { return usbGuestHost.Diagnostics(); }
    Pxa270Ohci& UsbHostAccessory() { return usbGuestHost; }
    bool SetBluetooth(const std::string& endpoint, std::string& error) override {
        if (!board.setBluetooth(endpoint, error)) return false;
        bluetooth = endpoint;
        return true;
    }
    std::string BluetoothState() override { return board.bluetoothStatus(); }
    AudioInputDemand MicrophoneDemand() override { return board.audioInputDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        board.setAudioInputSource(source);
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        board.fenceAudioInput(fenced);
        UpdateAudioQueue();
    }
    void SetCameraSource(const CameraSource* source) {
        camera = source;
        board.setCameraSource(source);
    }
    bool SetSlideOpen(bool open) {
        if (!board.setSlideOpen(open)) return false;
        slideOpen = open;
        return true;
    }
    bool SlideOpen() const { return slideOpen; }
    bool SetKeyboardLocked(bool locked) {
        if (!board.setKeyboardLocked(locked)) return false;
        keyboardLocked = locked;
        return true;
    }
    bool KeyboardLocked() const { return keyboardLocked; }
    bool SetCameraOpen(bool open) {
        if (!board.setCameraOpen(open)) return false;
        cameraOpen = open;
        return true;
    }
    bool CameraOpen() const { return cameraOpen; }
    bool SetCameraTurned(bool turned) {
        if (!board.setCameraTurned(turned)) return false;
        cameraTurned = turned;
        return true;
    }
    bool CameraTurned() const { return cameraTurned; }
    bool SetGpsPosition(const std::string& value) {
        if (!board.setGpsPosition(value)) return false;
        gpsSource = "manual";
        gpsManual = value;
        return true;
    }
    bool UseHostGps() {
        if (!board.useHostGps()) return false;
        gpsSource = "host";
        return true;
    }
    bool SetGpsHostFix(const std::string& value) { return board.setGpsHostFix(value); }
    void DisableGps() {
        board.disableGps();
        gpsSource = "off";
    }
    const std::string& GpsSource() const { return gpsSource; }
    const std::string& GpsManual() const { return gpsManual; }
    bool SetFmStation(unsigned hz, const std::string& file) {
        if (device != deviceTypeNokiaN800) return false;
        if (file.empty()) {
            fmSamples.clear();
            fmFrequency = 0;
            fmCursor = 0;
            return board.setFmStation(0, {});
        }
        SDL_AudioSpec format{};
        uint8_t* bytes = nullptr;
        uint32_t size = 0;
        if (!SDL_LoadWAV(file.c_str(), &format, &bytes, &size)) return false;
        const std::unique_ptr<uint8_t, decltype(&SDL_FreeWAV)> wave(bytes, SDL_FreeWAV);
        if (format.freq != 44100 || format.channels != 2 || format.format != AUDIO_S16LSB || !size || size % 4)
            return false;
        if (!board.setFmStation(hz, {this, ReadFmSample})) return false;
        fmSamples.assign(bytes, bytes + size);
        fmFrequency = hz;
        fmCursor = 0;
        return true;
    }
    unsigned FmFrequency() const { return fmFrequency; }
    bool SetTemperature(int millicelsius, uint16_t broad, uint16_t infrared) {
        board.setTemperature(millicelsius);
        if (device == deviceTypeNokiaN810) return board.setAmbientLight(broad, infrared);
        return true;
    }

    bool HasSecondSdSlot() const override { return true; }
    bool Sd2Inserted() const override { return secondInserted; }
    bool Sd2Insert() override {
        secondInserted = board.setStorageSlot(1, true, secondProtected);
        board.setStorageCover(1, !secondInserted);
        return secondInserted;
    }
    void Sd2Eject() override {
        board.setStorageSlot(1, false, secondProtected);
        board.setStorageCover(1, true);
        secondInserted = false;
    }
    void SetSd2WriteProtect(bool enabled) override {
        secondProtected = enabled;
        board.setStorageWriteProtect(1, enabled);
    }
    void SetSdWriteProtect(bool enabled) override {
        cardProtected = enabled;
        board.setStorageWriteProtect(0, enabled);
    }

protected:
    void OnSetFramebufferDirty() override { shown = board.displayFrames() - 1; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudioQueue(); }
    void OnSetPcmOutputEnabled() override { UpdateAudioQueue(); }
    void OnSetPcmSuspended() override { UpdateAudioQueue(); }
    void OnSdInsert() override {
        cardInserted = board.setStorageSlot(0, true, cardProtected);
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
        board.setStorageCover(0, !cardInserted);
    }
    void OnSdRemount() override {
        if (preserveSdOnRemount) preserveSdOnRemount = false;
        else OnSdInsert();
    }
    void OnSdEject() override {
        cardInserted = false;
        std::memset(cardId, 0, sizeof cardId);
        board.setStorageSlot(0, false, cardProtected);
        board.setStorageCover(0, true);
    }

private:
    struct LiveLoad {
        const NokiaN8x0Soc& device;
        Omap2420 target;
        uint64_t timeOffset = 0, remainder = 0, rate = 0, hostRate = 0;
        bool slide = false, lock = false, open = false, turned = false, card = false, second = false;

        std::string cardIdentity{};

        void Load(SavestateLoader<ChunkType>& loader) {
            uint32_t version = 0, type = 0;
            auto* record = loader.GetChunkOrFail(ChunkType::nokiaN8x0Machine, 1, "Nokia N8x0 session", version);
            if (!record || version != 1) { loader.NotifyError(); return; }
            LoadChunkHelper header(*record);
            std::string secondIdentity;
            header.Do32(type).Do64(timeOffset).Do64(remainder).Do64(rate).Do64(hostRate)
                .DoBool(slide).DoBool(lock).DoBool(open).DoBool(turned).DoBool(card).DoBool(second)
                .DoString(cardIdentity, SD_CARD_ID_MAX_LEN).DoString(secondIdentity, SD_CARD_ID_MAX_LEN);
            const auto valid = [](unsigned slot, bool inserted, const std::string& id) {
                return inserted ? sdCardStore(slot).initialized() && id == sdCardStore(slot).getId() : id.empty();
            };
            if (!record->IsAtEnd() || type != uint32_t(device.device) || timeOffset > UINT64_MAX / 2 ||
                (rate ? remainder >= rate || !hostRate : remainder || hostRate) ||
                !valid(0, card, cardIdentity) || !valid(1, second, secondIdentity) ||
                (card && !target.setStorageSlot(0, true, device.cardProtected)) ||
                (second && !target.setStorageSlot(1, true, device.secondProtected))) {
                loader.NotifyError();
                return;
            }
            target.loadLive(loader);
        }
    };

    static const std::vector<Omap2420::Partition>& partitions() {
        static const std::vector<Omap2420::Partition> layout{
            {"bootloader", 0x0, 0x20000, 0x400}, {"config", 0x20000, 0x60000, 0},
            {"kernel", 0x80000, 0x200000, 0}, {"initfs", 0x280000, 0x400000, 0},
            {"rootfs", 0x680000, 0x0f980000, 0}};
        return layout;
    }
    static constexpr const char* consoleCommand =
        "root=1f03 rootfstype=jffs2 ro init=/linuxrc console=ttyS1,115200n8";
    struct KeyPin {
        uint64_t holdUntil = 0;
        bool held = false;
        bool delivered = false;
    };

    unsigned LinuxKey(unsigned key) const {
        static constexpr unsigned common[] = {0, 62, 64, 65, 66, 103, 108, 105, 106, 28, 0, 63, 0, 0, 0, 0, 1};
        static constexpr unsigned n810Keyboard[] = {
            16,17,18,19,20,21,22,23,24,25,14, 30,31,32,33,34,35,36,37,38,51,96,
            44,45,46,47,48,49,50,39,12,13, 0x1d0,42,127,57,40,52,97,42};
        if (key < std::size(common)) return common[key];
        if (device != deviceTypeNokiaN810 || key - keyIdKeyboard >= std::size(n810Keyboard)) return 0;
        return n810Keyboard[key - keyIdKeyboard];
    }
    void UpdateKey(unsigned key) {
        auto& pin = keys[key];
        const bool down = pin.held || GetTime() < pin.holdUntil;
        if (down == pin.delivered) return;
        pin.delivered = down;
        if (key == keyIdPower) board.setPowerButton(down);
        else board.setKey(LinuxKey(key), down);
    }
    void PumpInput() {
        while (keyEventQueue->GetSize()) {
            const auto event = keyEventQueue->Pop();
            const unsigned key = unsigned(event.key);
            if (key >= keys.size() || (!LinuxKey(key) && event.key != keyIdPower)) continue;
            auto& pin = keys[key];
            pin.held = event.keyDown;
            if (pin.held) pin.holdUntil = GetTime() + 40000000;
            UpdateKey(key);
        }
        for (unsigned i = 0; i < keys.size(); ++i)
            if (keys[i].delivered && !keys[i].held) UpdateKey(i);
        while (penEventQueue->GetSize()) {
            const auto event = penEventQueue->Pop();
            if (event.pointer != PenEvent::Pointer::none) continue;
            pen.push(event.penDown, uint16_t(std::clamp(event.x, 0, 799)),
                     uint16_t(std::clamp(event.y, 0, 479)), event.hostMsec * 1000000);
        }
        pen.pump(GetTime(), [this](bool down, uint16_t x, uint16_t y) {
            // Invert the stock panel's pointercal to get the ADC coordinates.
            const bool n810 = device == deviceTypeNokiaN810;
            const int64_t a = n810 ? 14619 : -15279, b = n810 ? 23 : 105;
            const int64_t d = n810 ? -23 : 51, e = n810 ? -9922 : -9551;
            const int64_t sx = 65536 * int64_t(x) - (n810 ? -3764488 : 56148848);
            const int64_t sy = 65536 * int64_t(y) - (n810 ? 35586968 : 34549448);
            const int64_t determinant = a * e - b * d;
            board.setTouchRaw(unsigned(std::clamp<int64_t>((sx * e - sy * b) / determinant, 0, 4095)),
                              unsigned(std::clamp<int64_t>((a * sy - d * sx) / determinant, 0, 4095)), down);
        });
    }
    void ConfigureConsole() {
        if (std::getenv("FROND_NOKIA_N8X0_UART"))
            board.setConsole({nullptr, nullptr, [](uint_fast16_t byte, void*) {
                std::fputc(byte & 0xff, stderr);
            }, nullptr});
    }
    void SetUsbHostHooks(const UsbHostHooks* hooks) {
        usbHooks = hooks ? *hooks : UsbHostHooks{};
        board.usbPort().SetNotify(usbHooks.pinsChanged, usbHooks.context);
    }
    void UpdateAudioQueue() {
        board.setAudioQueue(pcmEnabled && !pcmSuspended && !audioFenced ? audioQueue : nullptr);
    }

    static uint32_t ReadFmSample(void* context) {
        auto& self = *static_cast<NokiaN8x0Soc*>(context);
        if (self.fmSamples.empty()) return 0;
        const auto* sample = self.fmSamples.data() + self.fmCursor;
        self.fmCursor = (self.fmCursor + 4) % self.fmSamples.size();
        return uint32_t(sample[0]) | uint32_t(sample[1]) << 8 |
            uint32_t(sample[2]) << 16 | uint32_t(sample[3]) << 24;
    }

    DeviceType5 device;
    std::vector<uint8_t> kernel;
    Omap2420 board;
    std::vector<uint32_t> pixels;
    S3cPenPacer pen;
    std::array<KeyPin, keyIdKeyboard + 40> keys{};
    UsbHostHooks usbHooks;
    Pxa270Ohci usbGuestHost{nullptr, {}, {}};
    std::string bluetooth, gpsSource{"off"}, gpsManual;
    std::vector<uint8_t> fmSamples;
    size_t fmCursor = 0;
    unsigned fmFrequency = 0;
    uint64_t timeOffset = 0, remainder = 0, rateBefore = 0, hostRateBefore = 0;
    unsigned shown = 0;
    const AudioInputSource* microphone = nullptr;
    const CameraSource* camera = nullptr;
    bool fast = false, pending = false, usbAttached = false, wifiRequested = false, audioFenced = false;
    bool secondInserted = false, secondProtected = false, cardProtected = false;
    bool slideOpen = false, keyboardLocked = false, cameraOpen = false, cameraTurned = false;
    bool preserveSdOnRemount = false;
    bool headphones = false;
};
