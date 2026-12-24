#pragma once

#include <algorithm>
#include <array>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <vector>

#include "DeviceControls.h"
#include "HelenDecoders.h"
#include "SoC.h"
#include "helen_cover.h"
#include "helen_doc_image.h"
#include "helen_keys.h"
#include "helen_machine.h"
#include "nokia_s80_image.h"

// Nokia's Series 80 phones: both screens and their keys, resets and saved machines.
class HelenSoc final : public SoC {
   public:
    // The session's firmware: the ROM's length in four bytes, the ROM and the factory disk.
    static std::vector<uint8_t> PackFirmware(const nokiaS80Image::Firmware& parts) {
        const auto rom = parts.rom();
        const auto disk = HelenDoc::MakeImage(parts.rofs, parts.rofx, parts.user);
        if (disk.empty()) return {};
        std::vector<uint8_t> packed(lengthBytes);
        for (size_t i = 0; i < lengthBytes; ++i) packed[i] = uint8_t(rom.size() >> 8 * i);
        packed.reserve(lengthBytes + rom.size() + disk.size());
        packed.insert(packed.end(), rom.begin(), rom.end());
        packed.insert(packed.end(), disk.begin(), disk.end());
        return packed;
    }

    static bool MatchesFirmware(const std::vector<uint8_t>& packed) {
        const size_t rom = RomSize(packed);
        return rom && packed.size() == lengthBytes + rom + HelenDoc::imageSize;
    }

    static std::unique_ptr<HelenSoc> Create(DeviceType5 device, std::vector<uint8_t> firmware, HelenMachine::Engine engine) {
        if (device != deviceTypeNokia9300 || !MatchesFirmware(firmware)) return {};
        useHelenDecoders();
        auto soc = std::unique_ptr<HelenSoc>(new HelenSoc(device, std::move(firmware), engine));
        auto machine = soc->Fresh();
        if (!machine) return {};
        soc->Replace(std::move(machine));
        return soc;
    }

    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_640x200; }
    std::optional<FoldView> Fold() const override {
        if (Open()) return FoldView{true, width, height};
        return FoldView{false, HelenCover::width, HelenCover::height};
    }
    void SetFoldOpen(bool open) override {
        if (machine->hardware().cycles()) lidWanted = open;
        // Not started yet. The guest finds it this way.
        else machine->hardware().setHelenLid(open);
    }
    uint64_t CoreHz() const override { return deviceProfile5(device)->cpuHz; }
    uint64_t GetTime() override {
        const auto clocks = machine->elapsed(), hz = CoreHz();
        return clocks / hz * 1'000'000'000 + clocks % hz * 1'000'000'000 / hz;
    }
    uint64_t Run(uint64_t cycles, uint64_t) override {
        const auto start = machine->elapsed();
        uint64_t spent = 0;
        while (spent < cycles) {
            PumpInput();
            if (!machine->run(start + std::min<uint64_t>(cycles, spent + CoreHz() / 1000))) return cycles;
            spent = machine->elapsed() - start;
            if (HostInputPending()) break;
        }
        return spent;
    }

    Buffer GetRomData() override { return {firmware.size(), firmware.data()}; }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    bool Save() override {
        std::string why;
        if (machine->saveState(saved, why)) return true;
        std::cerr << why << '\n';
        return false;
    }
    bool Load(size_t size, void* bytes) override {
        if (!size) return bool(machine);
        std::string why;
        auto next = HelenMachine::reopen(HelenMachine::Model::nokia9300, Rom(), engine, FactoryDisk(),
                                         static_cast<const uint8_t*>(bytes), size, why);
        if (!next) {
            std::cerr << why << '\n';
            return false;
        }
        Replace(std::move(next));
        cardInserted = machine->cardPresent();
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
        cardLoaded = cardInserted;
        return true;
    }
    void Reset() override {
        SoC::Reset();
        machine->restart();
        Forget();
    }
    // Back to the factory disk and an empty phone memory.
    void HardReset() override {
        const bool open = Open();
        if (auto next = Fresh()) {
            Replace(std::move(next));
            if (cardInserted) OnSdInsert();
        }
        SetFoldOpen(open);
    }

    bool Halted() const { return machine->fault().size != 0; }
    const HelenMachine& Machine() const { return *machine; }

    AudioInputDemand MicrophoneDemand() override { return machine->microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        machine->setMicrophoneSource(source);
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        machine->setMicrophoneFenced(fenced);
        UpdateAudioQueue();
    }

    bool KeyboardAttached() const override { return false; }
    bool GuestServicesSupported() const override { return false; }
    bool LcdEnabled() override { return true; }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        const bool open = Open();
        const unsigned columns = open ? width : HelenCover::width, rows = open ? height : HelenCover::height;
        if (open != shownOpen) redraw = true;
        shownOpen = open;
        // Off, a screen is black.
        const bool on = open ? machine->hardware().readFrame(panel.data()) : machine->hardware().helenCover().readFrame(panel.data());
        if (!on) panel.fill(0);
        first = rows;
        last = 0;
        for (unsigned y = 0; y < rows; ++y) {
            bool changed = redraw;
            for (unsigned x = 0; x < columns; ++x) {
                const auto i = y * columns + x;
                const uint32_t p = panel[i], r = p >> 11, g = p >> 5 & 63, b = p & 31;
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
        machine->protectCard(enabled);
    }
    void JamKey(KeyId key, uint32_t ms) override {
        Key(key, true);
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
        cardLoaded = false;
        cardInserted = machine->insertCard(cardProtected);
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
    }
    // A saved machine has its card in already.
    void OnSdRemount() override {
        if (cardLoaded) cardLoaded = false;
        else OnSdInsert();
    }
    void OnSdEject() override { machine->ejectCard(); }

   private:
    static constexpr size_t lengthBytes = 4;
    static constexpr unsigned width = helenBoard.screenWidth, height = helenBoard.screenHeight;
    static constexpr uint64_t keyHold = 30'000'000;

    HelenSoc(DeviceType5 device, std::vector<uint8_t> firmware, HelenMachine::Engine engine)
        : device(device), engine(engine), firmware(std::move(firmware)) {
        ramSize = deviceProfile5(device)->minRam;
        displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, GetDisplayMode());
    }

    static size_t RomSize(const std::vector<uint8_t>& packed) {
        size_t size = 0;
        if (packed.size() > lengthBytes)
            for (size_t i = 0; i < lengthBytes; ++i) size |= size_t(packed[i]) << 8 * i;
        return size;
    }
    std::vector<uint8_t> Rom() const {
        const auto at = firmware.begin() + lengthBytes;
        return {at, at + RomSize(firmware)};
    }
    std::vector<uint8_t> FactoryDisk() const { return {firmware.end() - HelenDoc::imageSize, firmware.end()}; }
    std::unique_ptr<HelenMachine> Fresh() const {
        auto next = HelenMachine::create(HelenMachine::Model::nokia9300, Rom(), engine, FactoryDisk());
        // The VirtualSim is in the phone.
        if (next) next->phone().services().setSim(true);
        return next;
    }
    void Forget() {
        jamEnd = keyRelease = 0;
        lidWanted.reset();
        redraw = true;
    }
    void Replace(std::unique_ptr<HelenMachine> next) {
        SoC::Reset();
        machine = std::move(next);
        machine->setMicrophoneSource(microphone);
        machine->setMicrophoneFenced(audioFenced);
        UpdateAudioQueue();
        Forget();
    }

    void UpdateAudioQueue() {
        machine->setAudioQueue(pcmEnabled && !pcmSuspended && !audioFenced ? audioQueue : nullptr);
    }

    bool Open() const { return machine->hardware().helenLidOpen(); }
    void Key(KeyId key, bool down) {
        if (key == keyIdPower) return machine->pressPowerKey(down);
        if (key == keyIdLid) {
            if (down) lidWanted = !lidWanted.value_or(Open());
            return;
        }
        const int number = nokiaS80KeyNumber(key);
        if (number >= 0) machine->hardware().pressHelenKey(unsigned(number), down);
    }
    void PumpInput() {
        const auto now = GetTime();
        if (jamEnd && now >= jamEnd) {
            Key(jamKey, false);
            jamEnd = 0;
        }
        if (lidWanted && machine->hardware().helenKeysWaiting() < 8) {
            if (*lidWanted != Open()) machine->hardware().setHelenLid(*lidWanted);
            lidWanted.reset();
        }
        // The controller holds 16 changes. The guest reads them within a few milliseconds.
        while (keyEventQueue->GetSize() && machine->hardware().helenKeysWaiting() < 8) {
            const auto event = keyEventQueue->Peek();
            const int number = nokiaS80KeyNumber(event.key);
            const bool inLid = number >= 0 && HelenKeys::inLid(unsigned(number));
            if (now < keyRelease && (inLid || !event.keyDown)) break;
            keyEventQueue->Pop();
            if (inLid || event.keyDown) keyRelease = now + keyHold;
            Key(event.key, event.keyDown);
        }
        while (penEventQueue->GetSize()) penEventQueue->Pop();
    }

    DeviceType5 device;
    HelenMachine::Engine engine;
    std::vector<uint8_t> firmware, saved;
    std::unique_ptr<HelenMachine> machine;
    std::array<uint16_t, width * height> panel{};
    std::array<uint32_t, width * height> pixels{};
    KeyId jamKey = keyInvalid;
    uint64_t jamEnd = 0, keyRelease = 0;
    std::optional<bool> lidWanted;
    bool redraw = true, shownOpen = true;
    const AudioInputSource* microphone = nullptr;
    bool audioFenced = false;
    bool cardProtected = false, cardLoaded = false;
};
