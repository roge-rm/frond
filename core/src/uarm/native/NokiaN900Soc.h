#pragma once

#include "NokiaN900Firmware.h"
#include "s3c2442_pen.h"
#include "SoC.h"
#include "UsbHostBridge.h"
#include "maemo-gpu/host.h"
#include "maemo_gpu_mailbox.h"
#include "savestate/SavestateLoader.h"
#include "soc_OMAP3430.h"
#include "camera_input.h"
#include "audio_queue.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>

#include <SDL_audio.h>

class NokiaN900Soc final : public SoC {
public:
    // The ROM record carries the immutable boot inputs. OneNAND and eMMC use the machine's media files.
    static constexpr char bootMagic[] = "FROND-RX51";
    static constexpr size_t bootHeaderBytes = sizeof bootMagic + 4;

    static std::vector<uint8_t> BootImage(const std::string& hardware, const uint8_t* kernel,
                                          size_t size, const std::vector<uint8_t>& otp) {
        if (!validHardware(hardware) || !kernel || size != nokia770Firmware::kernelLength(kernel, size) ||
            otp.size() != nokiaN900Firmware::otpBytes) return {};
        std::vector<uint8_t> image;
        image.reserve(bootHeaderBytes + size + otp.size());
        image.insert(image.end(), std::begin(bootMagic), std::end(bootMagic));
        image.insert(image.end(), hardware.begin(), hardware.end());
        image.insert(image.end(), kernel, kernel + size);
        image.insert(image.end(), otp.begin(), otp.end());
        return image;
    }

    static size_t KernelSize(const uint8_t* image, size_t size) {
        if (!image || size <= bootHeaderBytes + nokiaN900Firmware::otpBytes ||
            std::memcmp(image, bootMagic, sizeof bootMagic) ||
            !validHardware(std::string(reinterpret_cast<const char*>(image + sizeof bootMagic), 4))) return 0;
        const size_t kernelSize = size - bootHeaderBytes - nokiaN900Firmware::otpBytes;
        return kernelSize == nokia770Firmware::kernelLength(image + bootHeaderBytes, kernelSize) ? kernelSize : 0;
    }

    NokiaN900Soc(Buffer boot, const uint8_t* flash)
        : emmc(std::make_shared<SlotBacking>(1)), pixels(Omap3430::displayWidth * Omap3430::displayHeight) {
        const auto* image = static_cast<const uint8_t*>(boot.data);
        const size_t size = KernelSize(image, boot.size);
        if (!size || !sdCardStore(1).initialized()) throw std::invalid_argument("N900 requires boot files and internal eMMC");
        bootImage.assign(image, image + boot.size);
        kernel.assign(image + bootHeaderBytes, image + bootHeaderBytes + size);
        otp.assign(image + bootHeaderBytes + size, image + boot.size);
        const std::string hardware(reinterpret_cast<const char*>(image + sizeof bootMagic), 4);
        bootConfig = {commandLine, hardware, "1.4.14", uint32_t(std::stoul(hardware, nullptr, 16)), {
            {"bootloader", 0, 0x020000, 0x400}, {"config", 0x020000, 0x060000, 0},
            {"log", 0x080000, 0x040000, 0}, {"kernel", 0x0c0000, 0x200000, 0},
            {"initfs", 0x2c0000, 0x200000, 0}, {"rootfs", 0x4c0000, 0xfb40000, 0}
        }};
#if defined(FROND_MAEMO_GPU) || defined(__ANDROID__)
        bootConfig.saveGraphics = true;
#else
        throw std::runtime_error("Nokia N900 graphics require EGL and OpenGL ES");
#endif
        board = CreateBoard(flash);
        SyncBoard();
        ramSize = Omap3430::ramSize;
        displayConfiguration = deviceConfigurationDisplayConfigForMode(GetDisplayMode());
    }

    bool SetFastEngine(bool enabled) {
        fast = enabled && board->setFast(true);
        if (!enabled) board->setFast(false);
        return enabled == fast;
    }

    DeviceType5 GetDeviceType() override { return deviceTypeNokiaN900; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_800x480; }
    Buffer GetRomData() override { return {bootImage.size(), bootImage.data()}; }
    Buffer GetMemoryData() override { return {0, nullptr}; }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

    void Reset() override { Restart(false); }
    void HardReset() override { Restart(true); }
    bool PowerSleeping() const override { return !board->powered(); }
    void ForwardClock(uint64_t seconds) override { board->forwardClock(seconds); }

    bool Save() override {
        if (!board->canSaveGraphics()) {
            std::cerr << "Nokia N900: the current graphics state is too large to save" << std::endl;
            return false;
        }
        savestate->Reset();
        if (!board->clocks()) return true;
        if (std::any_of(keys.begin(), keys.end(), [](const auto& pin) { return pin.delivered; }) ||
            focus || shutter || powerRestartPending || keyEventQueue->GetSize() || penEventQueue->GetSize() ||
            !pen.empty() || !board->canSaveLive()) return true;
        return savestate->Save(*this);
    }

    template <class S> void Save(S& state) {
        auto* record = state.GetChunk(ChunkType::nokiaN900Machine, 1);
        if (!record) { state.NotifyError(); return; }
        SaveChunkHelper header(*record);
        header.Do64(timeOffset).Do64(remainder).Do64(rateBefore).Do64(hostRateBefore)
            .DoBool(slideOpen).DoBool(cameraCover).DoBool(cardInserted)
            .DoString(cardInserted ? cardId : "", SD_CARD_ID_MAX_LEN)
            .DoString(sdCardStore(1).getId(), SD_CARD_ID_MAX_LEN);
        board->saveLive(state);
    }

    bool Load(size_t bytes, void* data) override {
        if (!bytes) return true;
        if (!data || bytes > (336u << 20)) return false;
        LiveLoad load{*this, CreateBoard(nullptr)};
        SavestateLoader<ChunkType> loader;
        if (!loader.Load(data, bytes, load) || !board->commitLive(*load.target)) return false;
        cpu = board->cpu();
        nand = board->flashStorage();
        board->setFast(fast);
        timeOffset = load.timeOffset;
        remainder = load.remainder;
        rateBefore = load.rate;
        hostRateBefore = load.hostRate;
        slideOpen = load.slide;
        cameraCover = load.cover;
        cardInserted = load.card;
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::memcpy(cardId, load.cardIdentity.data(), load.cardIdentity.size());
        preserveSdOnRemount = cardInserted;
        powerRestartPending = false;
        wifiEnabled = false;
        SyncHost();
        if (usbHooks.replaced) usbHooks.replaced(usbHooks.context);
        OnSetFramebufferDirty();
        return true;
    }

    uint64_t CoreHz() const override { return Omap3430::cpuHz; }
    uint64_t GetTime() override {
        return timeOffset + uint64_t(__uint128_t(board->clocks()) * 1000000000 / CoreHz());
    }
    uint64_t Run(uint64_t cycles, uint64_t hostRate) override {
        if (!cycles || !hostRate) return 0;
        const uint64_t rate = FollowsCoreClock() ? std::min(hostRate, FollowHz()) : hostRate;
        if (rate != rateBefore || hostRate != hostRateBefore) {
            remainder = 0;
            rateBefore = rate;
            hostRateBefore = hostRate;
        }
        const uint64_t before = board->clocks();
        const uint64_t goal = before + std::max<uint64_t>(1, __uint128_t(cycles) * rate / hostRate);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
        const bool wifi = networkSimulation.GetMode() == NetworkSimulation::wireless;
        if (wifi != wifiEnabled) {
            wifiEnabled = wifi;
            board->setWifiNetwork(wifi);
        }
        do {
            PumpInput();
            if (powerRestartPending) break;
            auto next = std::min(goal, board->clocks() + CoreHz() / 1000);
            if (usbHooks.tick) {
                const uint64_t now = GetTime();
                usbHooks.tick(usbHooks.context, now);
                const uint64_t wake = usbHooks.wake(usbHooks.context);
                if (wake != UINT64_MAX) {
                    const uint64_t delay = wake > now ? wake - now : 0;
                    next = std::min(next, board->clocks() + std::max<uint64_t>(1,
                        (__uint128_t(delay) * CoreHz() + 999999999) / 1000000000));
                }
            }
            board->runUntil(next);
        } while (board->clocks() < goal && !HostInputPending() && std::chrono::steady_clock::now() < deadline);
        const __uint128_t credit = __uint128_t(board->clocks() - before) * hostRate + remainder;
        remainder = uint64_t(credit % rate);
        if (powerRestartPending) Restart(true);
        return uint64_t(credit / rate);
    }

    void JamKey(KeyId key, uint32_t milliseconds) override {
        const unsigned i = unsigned(key);
        if (!SupportedKey(i)) return;
        keys[i].holdUntil = GetTime() + uint64_t(milliseconds) * 1000000;
        UpdateKey(i);
    }

    bool LcdEnabled() override { return board->displayBrightness() != 0; }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        if (!pending && (!LcdEnabled() || shown == board->displayFrameNumber())) return nullptr;
        if (!pending) {
            const auto& source = board->displayPixels();
            if (source.size() != pixels.size()) return nullptr;
            std::transform(source.begin(), source.end(), pixels.begin(), [](uint32_t argb) {
                return 0xff000000u | (argb & 0xffu) << 16 | (argb & 0xff00u) | (argb >> 16 & 0xffu);
            });
            shown = board->displayFrameNumber();
            pending = true;
        }
        first = 0;
        last = Omap3430::displayHeight - 1;
        return pixels.data();
    }
    void ResetPendingFrame() override { pending = false; }

    bool HeadphonesSupported() const override { return true; }
    bool HeadphonesIn() const override { return headphones; }
    bool SetHeadphones(bool inserted) override {
        headphones = inserted;
        board->setHeadphones(inserted);
        return true;
    }

    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        board->setBatteryLevel(value.Percent());
        ApplyUsbCable();
        return true;
    }

    bool SetBluetooth(const std::string& endpoint, std::string& error) override {
        if (!board->setBluetooth(endpoint, error)) return false;
        bluetooth = endpoint;
        return true;
    }
    std::string BluetoothState() override { return board->bluetoothStatus(); }

    AudioInputDemand MicrophoneDemand() override { return board->audioInputDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        board->setAudioInputSource(source);
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        board->fenceAudioInput(fenced);
        board->fenceCameraSource(fenced);
        UpdateAudioQueue();
    }

    bool SetSlideOpen(bool open) {
        slideOpen = open;
        board->setSlideOpen(open);
        return true;
    }
    bool SetCameraCover(bool open) {
        cameraCover = open;
        board->setCameraCover(open);
        return true;
    }
    bool SlideOpen() const { return slideOpen; }
    bool CameraCoverOpen() const { return cameraCover; }
    void SetCameraSource(const CameraSource* source) {
        camera = source;
        const auto input = source ? *source : CameraSource{};
        board->setCameraSource(0, input);
        board->setCameraSource(1, input);
    }

    bool AttachUsbStorage(UsbHostBridge& bridge, std::string& error) {
        UsbHostBridge::Backend backend{};
        backend.port = [this] { return board->usbPort(); };
        backend.cable = [this](bool on) { usbAttached = on; ApplyUsbCable(); };
        backend.attached = [this] { return usbAttached; };
        backend.defaultCable = [] { return false; };
        backend.paused = [] { return false; };
        backend.time = [this] { return GetTime(); };
        backend.kick = [] {};
        backend.mode = UsbBusHost::Mode::storageProbe;
        backend.hooks = [this](const UsbHostHooks* hooks) {
            usbHooks = hooks ? *hooks : UsbHostHooks{};
            board->usbPort().SetNotify(usbHooks.pinsChanged, usbHooks.context);
        };
        return bridge.Start(std::move(backend), {}, error);
    }

    bool SetFmStation(unsigned hz, const std::string& file) {
        if (file.empty()) {
            fmSamples.clear();
            fmFrequency = 0;
            fmOffset = 0;
            board->setFmStation(0);
            board->setFmInput(nullptr, nullptr);
            return true;
        }
        if (hz < 76000000 || hz > 108000000 || hz % 1000) return false;
        SDL_AudioSpec format{};
        uint8_t* bytes = nullptr;
        uint32_t size = 0;
        if (!SDL_LoadWAV(file.c_str(), &format, &bytes, &size)) return false;
        const std::unique_ptr<uint8_t, decltype(&SDL_FreeWAV)> wave(bytes, SDL_FreeWAV);
        if (format.freq != 44100 || format.channels != 2 || format.format != AUDIO_S16LSB || !size || size % 4)
            return false;
        fmSamples.assign(bytes, bytes + size);
        fmFrequency = hz;
        fmOffset = 0;
        ConnectFm();
        return true;
    }
    unsigned FmFrequency() const { return fmFrequency; }

    bool HasSecondSdSlot() const override { return true; }
    bool Sd2Inserted() const override { return sdCardStore(1).initialized(); }
    bool Sd2Insert() override { return Sd2Inserted(); }
    void Sd2Eject() override {}
    void SetSd2WriteProtect(bool) override {}
    void SetSdWriteProtect(bool enabled) override {
        cardProtected = enabled;
        board->setMicroSdWriteProtect(enabled);
    }

    void SetAcceleration(int x, int y, int z) { board->setAcceleration(x, y, z); }
    void SetAmbientLight(uint16_t broad, uint16_t infrared) { board->setAmbientLight(broad, infrared); }
    void SetProximity(bool near) { board->setProximity(near); }

protected:
    void OnSetFramebufferDirty() override { shown = board->displayFrameNumber() - 1; pending = false; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudioQueue(); }
    void OnSetPcmOutputEnabled() override { UpdateAudioQueue(); }
    void OnSetPcmSuspended() override { UpdateAudioQueue(); }
    void OnSdInsert() override {
        cardInserted = sdCardStore(0).initialized() && board->setMicroSd(std::make_shared<SlotBacking>(0), cardProtected);
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::strncpy(cardId, sdCardGetId(), sizeof cardId - 1);
        board->setMicroSdCover(!cardInserted);
    }
    void OnSdRemount() override {
        if (preserveSdOnRemount) preserveSdOnRemount = false;
        else OnSdInsert();
    }
    void OnSdEject() override {
        cardInserted = false;
        std::memset(cardId, 0, sizeof cardId);
        board->setMicroSd(nullptr);
        board->setMicroSdCover(true);
    }

private:
    class SlotBacking final : public CardBacking {
    public:
        explicit SlotBacking(unsigned slot) : card(sdCardStore(slot)) {}
        uint64_t Size() const override { return uint64_t(card.sectorCount()) * SD_SECTOR_SIZE; }
        std::shared_ptr<const CardSnapshot> Snapshot() override { return card.snapshot(); }
        bool Commit() override { return false; }
        bool Rollback() override { return false; }
        bool Restore(const CardSnapshot&) override { return false; }
        bool Compact() override { return false; }
        bool ForEachOverlay(const OverlayFn&) const override { return false; }
        uint32_t LiveGenerations() const override { return 0; }
    protected:
        bool ReadBytes(size_t offset, size_t length, void* dest) const override { return card.readBytes(offset, length, dest); }
        bool WriteBytes(size_t offset, size_t length, const void* src) override { return card.writeBytes(offset, length, src); }
    private:
        SdCardStore& card;
    };

    struct LiveLoad {
        const NokiaN900Soc& device;
        std::unique_ptr<Omap3430> target;
        uint64_t timeOffset = 0, remainder = 0, rate = 0, hostRate = 0;
        bool slide = false, cover = false, card = false;
        std::string cardIdentity{};

        void Load(SavestateLoader<ChunkType>& loader) {
            uint32_t version = 0;
            auto* record = loader.GetChunkOrFail(ChunkType::nokiaN900Machine, 1, "Nokia N900 session", version);
            if (!record || version != 1) { loader.NotifyError(); return; }
            LoadChunkHelper header(*record);
            std::string emmcIdentity;
            header.Do64(timeOffset).Do64(remainder).Do64(rate).Do64(hostRate)
                .DoBool(slide).DoBool(cover).DoBool(card)
                .DoString(cardIdentity, SD_CARD_ID_MAX_LEN).DoString(emmcIdentity, SD_CARD_ID_MAX_LEN);
            if (!record->IsAtEnd() || timeOffset > UINT64_MAX / 2 ||
                (rate ? remainder >= rate || !hostRate : remainder || hostRate)) {
                std::cerr << "Nokia N900 saved clock state is invalid\n";
                loader.NotifyError();
                return;
            }
            if (emmcIdentity.empty() || emmcIdentity != sdCardStore(1).getId() ||
                (card ? cardIdentity.empty() || cardIdentity != sdCardStore(0).getId() : !cardIdentity.empty()) ||
                (card && !target->setMicroSd(std::make_shared<SlotBacking>(0), device.cardProtected))) {
                std::cerr << "Nokia N900 saved storage does not match the machine\n";
                loader.NotifyError();
                return;
            }
            target->loadLive(loader);
        }
    };

    static constexpr char commandLine[] =
        "init=/sbin/preinit ubi.mtd=rootfs root=ubi0:rootfs rootfstype=ubifs "
        "rootflags=bulk_read,no_chk_data_crc rw console=ttyMTD,log console=tty0 "
        "snd-soc-rx51.hp_lim=42 snd-soc-tlv320aic3x.hp_dac_lim=6";

    static bool validHardware(const std::string& hardware) {
        return hardware.size() == 4 && std::all_of(hardware.begin(), hardware.end(),
            [](char c) { return c >= '0' && c <= '9'; });
    }

    static std::unique_ptr<maemo_gpu::Renderer> MakeRenderer() {
#if defined(FROND_MAEMO_GPU) || defined(__ANDROID__)
        return maemo_gpu::createHostRenderer();
#else
        return nullptr;
#endif
    }

    std::unique_ptr<Omap3430> CreateBoard(const uint8_t* flash) const {
        std::vector<uint8_t> image;
        if (flash) image.assign(flash, flash + nokiaN900OneNandBytes5);
        return std::make_unique<Omap3430>(kernel, std::move(image), otp, emmc, bootConfig, MakeRenderer());
    }

    void Restart(bool powerCycle) {
        SoC::Reset();
        timeOffset = GetTime();
        board->reboot(kernel, bootConfig, fast, powerCycle, MakeRenderer());
        remainder = rateBefore = hostRateBefore = 0;
        keys.fill({});
        pen = {};
        focus = shutter = false;
        powerRestartPending = false;
        wifiEnabled = false;
        if (cardInserted) OnSdInsert();
        else board->setMicroSdCover(true);
        SyncBoard();
        if (usbHooks.replaced) usbHooks.replaced(usbHooks.context);
    }

    void SyncBoard() {
        cpu = board->cpu();
        nand = board->flashStorage();
        SetSlideOpen(slideOpen);
        SetCameraCover(cameraCover);
        SyncHost();
        OnSetFramebufferDirty();
    }

    void ApplyUsbCable() {
        board->setUsbCable(usbAttached ? Omap3430::UsbCable::data :
                          battery.ExternalPower() ? Omap3430::UsbCable::charger : Omap3430::UsbCable::none);
    }

    void SyncHost() {
        if (std::getenv("FROND_NOKIA_N900_UART"))
            board->setSerial({nullptr, nullptr, [](uint_fast16_t byte, void*) { std::fputc(byte & 0xff, stderr); }, nullptr});
        SetHeadphones(headphones);
        SetMicrophoneSource(microphone);
        SetCameraSource(camera);
        SetAudioOutputFenced(audioFenced);
        ApplyUsbCable();
        ConnectFm();
        board->usbPort().SetNotify(usbHooks.pinsChanged, usbHooks.context);
        if (!bluetooth.empty()) {
            std::string error;
            board->setBluetooth(bluetooth, error);
        }
    }

    void UpdateAudioQueue() {
        board->setAudioQueue(pcmEnabled && !pcmSuspended && !audioFenced ? audioQueue : nullptr);
    }

    void ConnectFm() {
        if (fmSamples.empty()) return;
        board->setFmStation(fmFrequency / 1000);
        board->setFmInput(this, [](void* context, unsigned rate) {
            auto& self = *static_cast<NokiaN900Soc*>(context);
            if (!rate || self.fmSamples.empty()) return 0u;
            const auto* sample = self.fmSamples.data() + size_t(self.fmOffset / 65536) * 4;
            const uint64_t step = (44100ull * 65536 + rate / 2) / rate;
            self.fmOffset = (self.fmOffset + step) % (uint64_t(self.fmSamples.size() / 4) * 65536);
            return uint32_t(sample[0]) | uint32_t(sample[1]) << 8 | uint32_t(sample[2]) << 16 | uint32_t(sample[3]) << 24;
        });
    }

    static unsigned LinuxKey(unsigned key) {
        constexpr unsigned keyboard[] = {
            29,16,17,18,19,20,21,22,23,24,25,51,14, 100,30,31,32,33,34,35,36,37,38,52,103,28,
            42,44,45,46,47,48,49,50,57,105,108,106};
        if (key >= keyIdKeyboard && key < keyIdKeyboard + std::size(keyboard))
            return keyboard[key - keyIdKeyboard];
        switch (key) {
            case keyIdUp: return 103;
            case keyIdDown: return 108;
            case keyIdLeft: return 105;
            case keyIdRight: return 106;
            case keyIdSelect: return 28;
            case keyIdHard1: case keyIdVolumeDown: return 66;
            case keyIdHard2: case keyIdVolumeUp: return 65;
            default: return 0;
        }
    }
    static bool SupportedKey(unsigned key) {
        return key == keyIdPower || key == keyIdHard3 || key == keyIdHard4 || key == keyIdCapture || LinuxKey(key);
    }

    void UpdateKey(unsigned key) {
        auto& pin = keys[key];
        const bool down = pin.held || GetTime() < pin.holdUntil;
        if (down == pin.delivered) return;
        pin.delivered = down;
        if (key == keyIdPower) {
            if (down && !board->powered()) powerRestartPending = true;
            else board->setPowerButton(down);
        } else if (key == keyIdHard3 || key == keyIdHard4 || key == keyIdCapture) {
            focus = keys[keyIdHard3].delivered;
            shutter = keys[keyIdHard4].delivered || keys[keyIdCapture].delivered;
            board->setCameraButton(focus, shutter);
        } else board->setKey(LinuxKey(key), down);
    }

    void PumpInput() {
        while (keyEventQueue->GetSize()) {
            const auto event = keyEventQueue->Pop();
            const unsigned key = unsigned(event.key);
            if (!SupportedKey(key)) continue;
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
            // Stock Xorg rotates the TSC2005 Y axis and uses the usable ADC area.
            board->setTouchRaw(300 + (3560u * x + 399) / 799, 3840 - (3612u * y + 239) / 479, down);
        });
    }

    struct KeyPin { uint64_t holdUntil = 0; bool held = false, delivered = false; };

    std::vector<uint8_t> bootImage, kernel, otp;
    Omap3430::BootConfig bootConfig{};
    std::shared_ptr<SlotBacking> emmc;
    std::unique_ptr<Omap3430> board;
    std::vector<uint32_t> pixels;
    std::array<KeyPin, keyIdCapture + 1> keys{};
    S3cPenPacer pen;
    UsbHostHooks usbHooks{};
    std::string bluetooth;
    const AudioInputSource* microphone = nullptr;
    const CameraSource* camera = nullptr;
    std::vector<uint8_t> fmSamples;
    uint64_t timeOffset = 0, remainder = 0, rateBefore = 0, hostRateBefore = 0, shown = 0, fmOffset = 0;
    unsigned fmFrequency = 0;
    bool pending = false, fast = false, slideOpen = false, cameraCover = false, focus = false, shutter = false;
    bool audioFenced = false, headphones = false, wifiEnabled = false, usbAttached = false, powerRestartPending = false;
    bool cardProtected = false, preserveSdOnRemount = false;
};
