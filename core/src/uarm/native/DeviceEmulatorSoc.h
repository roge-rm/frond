#pragma once

#include <algorithm>
#include <chrono>
#include <iostream>
#include <vector>

#include "DeviceControls.h"
#include "DeviceEmulatorInstall.h"
#include "SoC.h"
#include "audio_queue.h"
#include "device_emulator_board.h"
#include "s3c2442_pen.h"

namespace deviceEmulator {

class Soc final : public SoC {
   public:
    Soc(std::unique_ptr<Board> board, const ImageProfile& profile, Buffer firmware, uint32_t memory)
        : board(std::move(board)), profile(profile), firmware(firmware), width(profile.width), height(profile.height) {
        ramSize = memory;
        displayConfiguration = deviceConfigurationDisplayConfigForMode(GetDisplayMode());
        displayConfiguration.graffitiHeight = 0;
        this->board->machine().pcmSink = [this](int16_t left, int16_t right, uint32_t gain) {
            if (!audioQueue || !pcmEnabled || pcmSuspended || audioFenced) return;
            const auto scale = [gain](int16_t value) {
                return uint16_t(std::clamp(int64_t(value) * gain / 65536, int64_t(-32768), int64_t(32767)));
            };
            audioQueuePush(audioQueue, uint32_t(scale(left)) | (uint32_t(scale(right)) << 16));
        };
    }

    Board& Hardware() { return *board; }
    bool SetFolderShare(const std::filesystem::path& path, std::string& why) {
        if (!board->setCardFolder(path, why)) return false;
        folderShare = path;
        return true;
    }
    void SetFolderStore(std::unique_ptr<FolderFs> store, const std::string& label) {
        board->setCardStore(std::move(store));
        folderShare = label;
    }
    bool InstallCab(const std::filesystem::path& path, std::string& why) {
        FolderFs* store = board->cardStore();
        if (!store) {
            why = "Set a folder share for this machine first.";
            return false;
        }
        const auto staging = store->reopen();
        if (!staging) {
            why = "Could not open the storage card folder";
            return false;
        }
        if (!stageCardInstall(*staging, path, why)) return false;
        // Mount the store again so a folder replaced on the host is picked up, and the card drops its old listings.
        if (auto fresh = store->reopen())
            board->setCardStore(std::move(fresh));
        else
            board->reinsertCard();
        return true;
    }
    void Reset() override { board->softReset(); ResetHost(); }
    void HardReset() override { board->hardReset(); ResetHost(); }
    bool Save() override {
        std::string why;
        if (board->saveState(saved, why)) return true;
        std::cerr << why << std::endl;
        return false;
    }
    bool Load(size_t size, void* bytes) override {
        if (!size) return true;
        std::string why;
        if (!board->loadState(static_cast<const uint8_t*>(bytes), size, why)) {
            std::cerr << why << std::endl;
            return false;
        }
        ResetHost();
        return true;
    }
    Buffer GetRomData() override { return firmware; }
    std::string ProfileRecord() const override { return profile.os == Os::custom ? profile.id : ""; }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    DeviceType5 GetDeviceType() override { return deviceTypeMicrosoftDeviceEmulator; }
    DisplayMode GetDisplayMode() override { return ImageDisplayMode(profile); }
    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}
    uint64_t CoreHz() const override { return 203000000; }
    uint64_t GetTime() override { return board->machine().nanoseconds(); }
    void SetClockMultiplier(uint32_t num, uint32_t den) override {
        SoC::SetClockMultiplier(num, den);
        board->machine().setClockMultiplier(ClockMultiplierNum(), ClockMultiplierDen());
    }
    uint64_t Run(uint64_t cycles, uint64_t hz) override {
        if (!cycles || !hz || halted) return cycles;
        const uint64_t before = GetTime();
        const uint64_t wanted = std::max<uint64_t>(1, uint64_t(__uint128_t(cycles) * 1000000000 / hz));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
        do {
            PumpInput();
            const uint64_t ns = std::min<uint64_t>(1000000, wanted - (GetTime() - before));
            const auto stop = board->machine().run(std::max<uint64_t>(1, ns * FollowHz() / 1000000000));
            if (stop != S3c2442Stop::budget) {
                std::cerr << "Microsoft Device Emulator: " << board->machine().stopText() << std::endl;
                halted = true;
                return cycles;
            }
        } while (GetTime() - before < wanted && !HostInputPending() && std::chrono::steady_clock::now() < deadline);
        runInstructions = board->machine().retired();
        const __uint128_t credit = __uint128_t(GetTime() - before) * hz + cycleRemainder;
        cycleRemainder = uint64_t(credit % 1000000000);
        return uint64_t(credit / 1000000000);
    }
    void JamKey(KeyId key, uint32_t durationMs) override {
        if (board->setKey(key, true)) jams.push_back({key, GetTime() + uint64_t(durationMs) * 1000000});
    }
    bool PenPanel(int& left, int& top, int& right, int& bottom) const override {
        left = top = 0;
        right = int(width) - 1;
        bottom = int(height) - 1;
        return true;
    }
    bool PowerSleeping() const override { return board->machine().asleep(); }
    uint64_t PowerWakes() const override { return board->machine().wakeCount(); }
    bool LcdEnabled() override { return !PowerSleeping() && board->machine().lcd.enabled() && board->machine().backlightLevel() > 0; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        board->setBattery(value);
        return true;
    }
    Attention GuestAttention() override {
        const auto lamps = board->notificationLeds();
        return {uint8_t(lamps[0] ? ledGreen : 0), lamps[1]};
    }
    AudioInputDemand MicrophoneDemand() override { return board->microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        board->machine().disarmMicrophone();
        board->machine().microphone = source;
    }
    void SetAudioOutputFenced(bool fenced) override { audioFenced = fenced; }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        if (pending) { first = 0; last = height - 1; return frame.data(); }
        if (!LcdEnabled() || GetTime() < scanAt) return nullptr;
        scanAt = GetTime() + 16666667;
        std::string why;
        const auto oldWidth = width, oldHeight = height;
        if (!board->screen(scan, width, height, why, true) ||
            (width == oldWidth && height == oldHeight && scan == frame)) return nullptr;
        frame.swap(scan);
        pending = true;
        first = 0;
        last = height - 1;
        return frame.data();
    }
    void ResetPendingFrame() override { pending = false; }
    DeviceEmulatorSkin Skin() const {
        const auto kind = profile.edition == Edition::standard ? DeviceEmulatorKind::smartphone :
                          profile.model == Model::phone ? DeviceEmulatorKind::pocketPcPhone :
                                                        DeviceEmulatorKind::pocketPc;
        return {kind, int(width), int(height), bar};
    }
    // The machine's Button bar setting (--mde-bar).
    void SetBar(DeviceEmulatorBar value) { bar = value; }

   protected:
    void OnSetFramebufferDirty() override {}
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override {}
    void OnSetPcmOutputEnabled() override {}
    void OnSetPcmSuspended() override {}
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    void ResetHost() {
        board->setBattery(battery);
        board->machine().disarmMicrophone();
        if (!RestoringCheckpoint()) {
            penPacer.clear(board->machine());
            keyEventQueue->Clear();
            penEventQueue->Clear();
            jams.clear();
        }
        frame.clear();
        scanAt = cycleRemainder = 0;
        halted = pending = false;
    }

    void PumpInput() {
        for (auto it = jams.begin(); it != jams.end();) {
            if (GetTime() >= it->until && board->setKey(it->key, false)) it = jams.erase(it);
            else ++it;
        }
        while (keyEventQueue->GetSize()) {
            const auto& key = keyEventQueue->Peek();
            if (!board->setKey(key.key, key.keyDown) && board->machine().spiKeyboard.pending()) break;
            keyEventQueue->Pop();
        }
        while (penEventQueue->GetSize()) {
            const auto pen = penEventQueue->Pop();
            penPacer.push(pen.penDown, uint16_t(std::max(pen.x, 0)), uint16_t(std::max(pen.y, 0)),
                          pen.hostMsec * 1000000);
        }
        penPacer.pump(GetTime(), [this](bool down, uint16_t x, uint16_t y) { board->setStylus(down, x, y); });
    }

    struct Jam { KeyId key; uint64_t until; };
    std::unique_ptr<Board> board;
    const ImageProfile& profile;
    DeviceEmulatorBar bar = DeviceEmulatorBar::phone;
    std::filesystem::path folderShare;
    Buffer firmware;
    std::vector<uint8_t> saved;
    std::vector<uint32_t> frame, scan;
    std::vector<Jam> jams;
    S3cPenPacer penPacer;
    unsigned width, height;
    uint64_t scanAt = 0, cycleRemainder = 0;
    bool pending = false, halted = false, audioFenced = false;
};

}  // namespace deviceEmulator
