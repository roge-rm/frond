#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "SoC.h"
#include "device_profile5.h"
#include "machine_state_archive.h"
#include "nokia_e90_image.h"
#include "nokia_e90_keys.h"
#include "nokia_isi.h"
#include "savestate/SavestateLoader.h"
#include "soc_OMAP2420.h"

// The Nokia E90: its two screens, their keys and the phone side's memory. Its disk is the OneNAND, which
// the session keeps as a file. A session opens where it was saved, or with a cold start if the board couldn't be
// saved as it ran.
class NokiaE90Soc final : public SoC {
   public:
    // The session's firmware: three lengths in four bytes each, then the core and its two boot records.
    static std::vector<uint8_t> PackFirmware(const nokiaE90Image::Firmware& parts) {
        std::vector<uint8_t> packed;
        packed.reserve(headerBytes + parts.core.size() + parts.certificates.size() + parts.protectedApps.size());
        for (const auto* part : {&parts.core, &parts.certificates, &parts.protectedApps})
            for (unsigned i = 0; i < 4; ++i) packed.push_back(uint8_t(part->size() >> 8 * i));
        for (const auto* part : {&parts.core, &parts.certificates, &parts.protectedApps})
            packed.insert(packed.end(), part->begin(), part->end());
        return packed;
    }

    static bool MatchesFirmware(const uint8_t* packed, size_t size) {
        if (!packed || size < headerBytes) return false;
        const size_t core = Length(packed, 0), certificates = Length(packed, 1), apps = Length(packed, 2);
        return core && core <= Omap2420::ramSize && certificates <= Omap2420::certificatesMax &&
               apps <= Omap2420::protectedAppsMax && headerBytes + core + certificates + apps == size;
    }

    // Takes the flash by pointer, or null for one the caller attaches to GetNand(). Throws when the board can't
    // start.
    NokiaE90Soc(std::vector<uint8_t> packed, uint8_t* flash)
        : firmware(std::move(packed)),
          board(Records(firmware), Core(firmware), flash, Omap2420::Engine::exact) {
        cpu = board.cpu();
        nand = board.flashStorage();
        ramSize = Omap2420::ramSize;
        displayConfiguration = deviceConfigurationDisplayConfigForMode(GetDisplayMode());
    }

    bool SetFastEngine(bool enabled) {
        fast = enabled && board.setFast(true);
        if (!enabled) board.setFast(false);
        return enabled == fast;
    }
    // In seconds from 2000.
    void SetClock(uint32_t seconds) { Phone().setClock(seconds, board.cycles()); }
    void ForwardClock(uint64_t seconds) override { Phone().forwardClock(seconds, board.cycles()); }

    DeviceType5 GetDeviceType() override { return deviceTypeNokiaE90; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_800x352; }
    std::optional<FoldView> Fold() const override {
        if (board.e90LidOpen()) return FoldView{true, width, height};
        return FoldView{false, coverWidth, coverHeight};
    }
    void SetFoldOpen(bool open) override {
        if (open == board.e90LidOpen()) return;
        ReleaseKeys();
        board.setE90LidOpen(open);
    }

    void Reset() override { Restart(false); }
    void HardReset() override { Restart(true); }
    bool HardResetSupported() const override { return false; }

    uint64_t CoreHz() const override { return Omap2420::cpuHz; }
    uint64_t GetTime() override {
        return uint64_t(__uint128_t(past + board.cycles()) * 1000000000 / CoreHz());
    }
    uint64_t Run(uint64_t cycles, uint64_t hostRate) override {
        if (!cycles || !hostRate) return 0;
        const uint64_t rate = FollowsCoreClock() ? std::min(hostRate, FollowHz()) : hostRate;
        if (rate != rateBefore || hostRate != hostRateBefore) {
            remainder = 0;
            rateBefore = rate;
            hostRateBefore = hostRate;
        }
        const uint64_t before = past + board.cycles();
        const uint64_t goal = before + std::max<uint64_t>(1, __uint128_t(cycles) * rate / hostRate);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
        do {
            PumpInput();
            board.runUntil(std::min(goal - past, board.cycles() + CoreHz() / 1000));
            if (board.resetRequested()) Restart(false);
        } while (past + board.cycles() < goal && !HostInputPending() && std::chrono::steady_clock::now() < deadline);
        runInstructions = pastInstructions + board.instructions();
        const __uint128_t credit = __uint128_t(past + board.cycles() - before) * hostRate + remainder;
        remainder = uint64_t(credit % rate);
        return uint64_t(credit / rate);
    }

    Buffer GetRomData() override { return {firmware.size(), firmware.data()}; }
    Buffer GetMemoryData() override { return {0, nullptr}; }

    // Version 1 of the record is the lid, the clock and the phone side's memory, for a cold start. Version 2 goes
    // on with what is kept outside the board, and the board itself follows.
    bool Save() override {
        savestate->Reset();
        phoneMemory.clear();
        StateWriter writer(phoneMemory);
        Phone().archive(writer);
        live = board.canSaveLive();
        return savestate->Save(*this);
    }
    template <class S> void Save(S& state) {
        auto* record = state.GetChunk(ChunkType::nokiaE90Machine, live ? 2 : 1);
        if (!record) return state.NotifyError();
        const auto clock = Phone().clockAt(board.cycles());
        SaveChunkHelper helper(*record);
        helper.DoBool(board.e90LidOpen()).DoBool(clock.has_value()).Do32(clock.value_or(0))
            .Do32(uint32_t(phoneMemory.size())).DoBuffer(phoneMemory.data(), phoneMemory.size());
        if (!live) return;
        helper.Do64(past).Do64(pastInstructions).Do64(remainder).Do64(rateBefore).Do64(hostRateBefore)
            .Do32(jamKey).Do64(jamEnd).Do64(keyRelease).DoBool(cardInserted)
            .DoString(cardInserted ? cardId : "", SD_CARD_ID_MAX_LEN).Do32(uint32_t(held.size()));
        for (const auto key : held) helper.Do32(key);
        helper.Do32(uint32_t(keyEventQueue->GetSize()));
        for (size_t i = 0; i < keyEventQueue->GetSize(); ++i)
            helper.Do32(keyEventQueue->At(i).key).DoBool(keyEventQueue->At(i).keyDown);
        board.saveLive(state);
    }
    // Nothing of this machine changes until the whole save has been read and checked.
    bool Load(size_t bytes, void* data) override {
        if (!bytes) return true;
        if (!data || bytes > savedMax) return false;
        SavedMachine saved{*this};
        SavestateLoader<ChunkType> loader;
        if (!loader.Load(data, bytes, saved)) return false;
        if (!saved.target) {
            StateReader reader(saved.memory.data(), saved.memory.size());
            Phone().archive(reader);
            if (saved.clockSet) Phone().setClock(saved.clock, board.cycles());
            board.setE90LidOpen(saved.open);
            return true;
        }
        if (!board.commitLive(*saved.target)) return false;
        cpu = board.cpu();
        nand = board.flashStorage();
        SetFastEngine(fast);
        past = saved.past;
        pastInstructions = saved.pastInstructions;
        remainder = saved.remainder;
        rateBefore = saved.rate;
        hostRateBefore = saved.hostRate;
        jamKey = KeyId(saved.jamKey);
        jamEnd = saved.jamEnd;
        keyRelease = saved.keyRelease;
        cardInserted = preserveSdOnRemount = saved.card;
        std::memset(cardId, 0, sizeof cardId);
        std::memcpy(cardId, saved.cardIdentity.data(), saved.cardIdentity.size());
        held = std::move(saved.held);
        keyEventQueue->Clear();
        for (const auto& event : saved.events) keyEventQueue->Push(event);
        // Release held keys after the saved events, without filling the queue with key-ups.
        resumeEvents = saved.events.size();
        runInstructions = pastInstructions + board.instructions();
        shown = board.displayFrames() - 1;
        pending = false;
        framebufferDirty = true;
        Phone().setBattery(battery, board.cycles());
        return true;
    }
    // The saved machine had another card, so it starts again with what it kept.
    void SetSdSwapOnLoad(bool swapped) { coldStart = swapped; }

    bool KeyboardAttached() const override { return false; }
    bool GuestServicesSupported() const override { return false; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        Phone().setBattery(value, board.cycles());
        return true;
    }

    bool LcdEnabled() override { return true; }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        const bool open = board.e90LidOpen();
        // Off, a screen is black.
        const bool on = open ? board.displayVisible() : board.coverVisible();
        const bool sameScreen = open == shownOpen && on == shownOn;
        if (!pending && !framebufferDirty && sameScreen && shown == board.displayFrames()) return nullptr;
        if (!pending || !sameScreen) {
            const unsigned count = open ? width * height : coverWidth * coverHeight;
            const auto* source = open ? board.displayPixels() : board.coverPixels();
            for (unsigned i = 0; i < count; ++i) {
                const uint32_t p = on ? source[i] : 0, r = p >> 11, g = p >> 5 & 63, b = p & 31;
                pixels[i] = 0xff000000u | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | r << 3 | r >> 2;
            }
            pending = true;
            shown = board.displayFrames();
            shownOpen = open;
            shownOn = on;
            ClearFramebufferDirty();
        }
        first = 0;
        last = (shownOpen ? height : coverHeight) - 1;
        return pixels.data();
    }
    void ResetPendingFrame() override { pending = false; }

    void SetSdWriteProtect(bool enabled) override {
        cardProtected = enabled;
        board.setStorageWriteProtect(0, enabled);
    }
    void JamKey(KeyId key, uint32_t ms) override {
        if (jamEnd) Key(jamKey, false);
        Key(key, true);
        jamKey = key;
        jamEnd = GetTime() + uint64_t(std::max(ms, 40u)) * 1'000'000;
    }

    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

   protected:
    void OnSetFramebufferDirty() override { framebufferDirty = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override {}
    void OnSetPcmOutputEnabled() override {}
    void OnSetPcmSuspended() override {}
    void OnSdInsert() override {
        cardInserted = board.setStorageSlot(0, true, cardProtected);
        std::memset(cardId, 0, sizeof cardId);
        if (cardInserted) std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
    }
    void OnSdRemount() override {
        if (preserveSdOnRemount) preserveSdOnRemount = false;
        else OnSdInsert();
    }
    void OnSdEject() override {
        cardInserted = false;
        std::memset(cardId, 0, sizeof cardId);
        board.setStorageSlot(0, false, cardProtected);
    }

   private:
    static constexpr size_t headerBytes = 12, savedMax = 140u << 20, phoneMemoryMax = 32u << 20;
    static constexpr unsigned width = 800, height = 352, coverWidth = 240, coverHeight = 320;
    // The cover keypad is scanned, and its driver waits for a key to settle.
    static constexpr uint64_t keyHold = 60'000'000;
    static constexpr size_t heldMax = 256;

    static size_t Length(const uint8_t* packed, unsigned part) {
        size_t size = 0;
        for (unsigned i = 0; i < 4; ++i) size |= size_t(packed[part * 4 + i]) << 8 * i;
        return size;
    }
    static std::vector<uint8_t> Core(const std::vector<uint8_t>& packed) {
        const auto at = packed.begin() + headerBytes;
        return {at, at + Length(packed.data(), 0)};
    }
    static Omap2420::SymbianCore Records(const std::vector<uint8_t>& packed) {
        const auto certificates = packed.begin() + headerBytes + Length(packed.data(), 0);
        const auto apps = certificates + Length(packed.data(), 1);
        // The VirtualSim is in the phone.
        return {true, {certificates, apps}, {apps, packed.end()}};
    }

    static bool Known(uint32_t key) {
        return key == keyIdPower || NokiaE90Keys::number(KeyId(key)) != NokiaE90Keys::none;
    }

    struct SavedMachine {
        const NokiaE90Soc& device;
        bool open = true, clockSet = false, card = false;
        uint32_t clock = 0, jamKey = 0;
        std::vector<uint8_t> memory{};
        uint64_t past = 0, pastInstructions = 0, remainder = 0, rate = 0, hostRate = 0, jamEnd = 0, keyRelease = 0;
        std::string cardIdentity{};
        std::vector<KeyId> held{};
        std::vector<KeyEvent> events{};
        std::unique_ptr<Omap2420> target{};  // Null for a cold start.

        void Load(SavestateLoader<ChunkType>& loader) {
            uint32_t version = 0, size = 0;
            auto* record = loader.GetChunkOrFail(ChunkType::nokiaE90Machine, 2, "Nokia E90 session", version);
            if (!record || !version) return loader.NotifyError();
            LoadChunkHelper helper(*record);
            helper.DoBool(open).DoBool(clockSet).Do32(clock).Do32(size);
            if (record->HasError() || size > phoneMemoryMax) return loader.NotifyError();
            memory.resize(size);
            helper.DoBuffer(memory.data(), size);
            StateReader reader(memory.data(), memory.size());
            NokiaIsi check(Omap2420::cpuHz);
            check.archive(reader);
            if (record->HasError() || !reader.complete()) return loader.NotifyError();
            if (version == 1 || device.coldStart) {
                if (version == 1 && !record->IsAtEnd()) loader.NotifyError();
                return;
            }
            uint32_t keys = 0, queued = 0;
            helper.Do64(past).Do64(pastInstructions).Do64(remainder).Do64(rate).Do64(hostRate).Do32(jamKey)
                .Do64(jamEnd).Do64(keyRelease).DoBool(card).DoString(cardIdentity, SD_CARD_ID_MAX_LEN).Do32(keys);
            bool known = !jamEnd || Known(jamKey);
            if (record->HasError() || keys > heldMax) return loader.NotifyError();
            for (uint32_t i = 0; i < keys; ++i) {
                uint32_t key = 0;
                helper.Do32(key);
                known &= Known(key);
                held.push_back(KeyId(key));
            }
            helper.Do32(queued);
            if (record->HasError() || queued > device.keyEventQueue->Capacity()) return loader.NotifyError();
            for (uint32_t i = 0; i < queued; ++i) {
                uint32_t key = 0;
                bool down = false;
                helper.Do32(key).DoBool(down);
                events.push_back(down ? KeyEvent::KeyDown(KeyId(key)) : KeyEvent::KeyUp(KeyId(key)));
            }
            const bool cardIn = sdCardInitialized() && cardIdentity == sdCardGetId();
            if (!record->IsAtEnd() || !known || past > UINT64_MAX / 8 ||
                (rate ? remainder >= rate || !hostRate : remainder || hostRate) ||
                (card ? !cardIn : !cardIdentity.empty())) return loader.NotifyError();
            target = std::make_unique<Omap2420>(Records(device.firmware), Core(device.firmware),
                                                static_cast<uint8_t*>(nullptr), Omap2420::Engine::exact);
            if (card && !target->setStorageSlot(0, true, device.cardProtected)) return loader.NotifyError();
            target->loadLive(loader);
            const uint64_t now = uint64_t(__uint128_t(past + target->cycles()) * 1000000000 / Omap2420::cpuHz);
            if (jamEnd > now + UINT32_MAX * uint64_t(1'000'000) || keyRelease > now + keyHold) loader.NotifyError();
        }
    };

    NokiaIsi& Phone() const { return *board.e90Phone(); }
    void Restart(bool powerCycle) {
        SoC::Reset();
        past += board.cycles();
        pastInstructions += board.instructions();
        board.rebootSymbian(Records(firmware), Core(firmware), powerCycle);
        cpu = board.cpu();
        jamEnd = keyRelease = 0;
        held.clear();
        resumeEvents.reset();
        pending = false;
        framebufferDirty = true;
        Phone().setBattery(battery, board.cycles());
    }

    void Key(KeyId key, bool down) {
        held.erase(std::remove(held.begin(), held.end(), key), held.end());
        if (down && Known(key)) held.push_back(key);
        if (key == keyIdPower) return Phone().powerKey(down, board.cycles());
        const auto number = NokiaE90Keys::number(key);
        if (number == NokiaE90Keys::none) return;
        if (number < NokiaE90Keys::matrix) {
            // The guest leaves the inner keyboard alone while the lid is shut.
            if (board.e90LidOpen()) board.setE90InnerKey(number, down);
            return;
        }
        const unsigned place = number - NokiaE90Keys::matrix;
        board.setE90CoverKey(place / NokiaE90Keys::matrixColumns, place % NokiaE90Keys::matrixColumns, down);
    }
    void ReleaseKeys() {
        for (unsigned row = 0; row < 7; ++row)
            for (unsigned column = 0; column < NokiaE90Keys::matrixColumns; ++column)
                board.setE90CoverKey(row, column, false);
        held.erase(std::remove_if(held.begin(), held.end(), [](KeyId key) {
            const auto number = NokiaE90Keys::number(key);
            return number >= NokiaE90Keys::matrix && number != NokiaE90Keys::none;
        }), held.end());
    }
    void PumpInput() {
        const auto now = GetTime();
        if (jamEnd && now >= jamEnd) {
            Key(jamKey, false);
            jamEnd = 0;
        }
        // The controller holds 16 changes, which the guest reads within a few milliseconds.
        while (resumeEvents || keyEventQueue->GetSize()) {
            const bool releasing = resumeEvents && (!*resumeEvents || !keyEventQueue->GetSize());
            if (releasing && (held.empty() || (held.size() == 1 && jamEnd && held.front() == jamKey))) {
                resumeEvents.reset();
                continue;
            }
            const auto event = releasing
                ? KeyEvent::KeyUp(jamEnd && held.front() == jamKey ? held.back() : held.front())
                : keyEventQueue->Peek();
            const auto number = NokiaE90Keys::number(event.key);
            const bool scanned = number >= NokiaE90Keys::matrix && number != NokiaE90Keys::none;
            if (number < NokiaE90Keys::matrix && !board.e90InnerKeyRoom()) break;
            if (now < keyRelease && (scanned || !event.keyDown)) break;
            if (!releasing) {
                keyEventQueue->Pop();
                if (resumeEvents) --*resumeEvents;
            }
            if (event.key == keyIdLid) {
                if (event.keyDown) SetFoldOpen(!board.e90LidOpen());
                continue;
            }
            if (scanned || event.keyDown) keyRelease = now + keyHold;
            Key(event.key, event.keyDown);
        }
        while (penEventQueue->GetSize()) penEventQueue->Pop();
    }

    std::vector<uint8_t> firmware, phoneMemory;
    std::optional<size_t> resumeEvents;
    std::vector<KeyId> held;  // Keys the guest has seen go down and not up.
    Omap2420 board;
    std::array<uint32_t, width * height> pixels{};
    KeyId jamKey = keyInvalid;
    uint64_t jamEnd = 0, keyRelease = 0;
    // Clocks and instructions before the last restart.
    uint64_t past = 0, pastInstructions = 0;
    uint64_t remainder = 0, rateBefore = 0, hostRateBefore = 0;
    unsigned shown = 0;
    bool fast = false, pending = false, shownOpen = true, shownOn = false, cardProtected = false;
    bool live = false, coldStart = false, preserveSdOnRemount = false;
};
