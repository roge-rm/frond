#pragma once

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <vector>

#include "DeviceControls.h"
#include "SoC.h"
#include "h4350_doc.h"
#include "p900_image.h"
#include "p900_machine.h"
#include "mmiodev_MemoryStickController.h"
#include "MemoryStickCard.h"
#include "net/SlirpIp.h"
#include "radio/MmsService.h"

class RitaSoc final : public SoC, private HostInfraredPort, private MemoryStickSlot {
   public:
    static std::vector<uint8_t> PackFirmware(DeviceType5 device, p900Image::Firmware parts) {
        auto disk = device == deviceTypeSonyEricssonP800 ? std::move(parts.cDrive)
                  : device == deviceTypeSonyEricssonP910 ? H4350Doc::MakeP910Image(parts.cDrive)
                                                        : H4350Doc::MakeP900Image(parts.cDrive);
        parts.nor.insert(parts.nor.end(), disk.begin(), disk.end());
        return std::move(parts.nor);
    }

    static bool MatchesFirmwareSize(DeviceType5 device, size_t size) {
        return size == NorSize(device) + (device == deviceTypeSonyEricssonP800
                   ? p900Image::p800DriveNorBytes
                   : device == deviceTypeSonyEricssonP910 ? H4350Doc::clieRawBytes : H4350Doc::rawBytes);
    }

    static std::unique_ptr<RitaSoc> Create(DeviceType5 device, std::vector<uint8_t> firmware,
                                           P900Machine::Engine engine) {
        if (!MatchesFirmwareSize(device, firmware.size())) return {};
        auto soc = std::unique_ptr<RitaSoc>(new RitaSoc(device, std::move(firmware), engine));
        auto machine = std::make_unique<P900Machine>(soc->Nor(), core, engine, soc->Ram());
        auto disk = soc->FactoryDisk();
        const bool mounted = device == deviceTypeSonyEricssonP800
                                 ? machine->mountNorDrive(std::move(disk))
                                 : machine->mountDoc(std::move(disk));
        if (!mounted || !machine->init()) return {};
        soc->Replace(std::move(machine));
        return soc;
    }

    ~RitaSoc() override { msCtrlrDestroy(stick); }
    MemoryStickController* GetMemoryStick() override { return stick; }

    DeviceType5 GetDeviceType() override { return device; }
    DisplayMode GetDisplayMode() override { return DisplayMode::mode_208x320; }
    uint64_t CoreHz() const override { return deviceProfile5(device)->cpuHz; }
    uint64_t GetTime() override {
        const auto ticks = machine->elapsed(), hz = CoreHz();
        return ticks / hz * 1'000'000'000 + ticks % hz * 1'000'000'000 / hz;
    }
    uint64_t Run(uint64_t cycles, uint64_t) override {
        uint64_t spent = 0;
        while (spent < cycles) {
            PumpInput();
            const auto start = machine->elapsed();
            if (!machine->run(std::min<uint64_t>(cycles - spent, 65536), UINT32_MAX)) return cycles;
            spent += machine->elapsed() - start;
            if (machine->restartAsked()) RestartFromInput(false);
            if (HostInputPending() && spent >= CoreHz() / 1000) break;
        }
        return spent;
    }

    Buffer GetRomData() override { return {firmware.size(), firmware.data()}; }
    Buffer GetSavestate() override { return {saved.size(), saved.data()}; }
    bool Save() override {
        std::string why;
        if (machine->saveState(saved, why, true)) return true;
        std::cerr << why << '\n';
        return false;
    }
    bool Load(size_t size, void* bytes) override {
        if (!size) return bool(machine);
        std::string why;
        auto next = P900Machine::reopen(Nor(), FactoryDisk(), core, engine,
                                      static_cast<const uint8_t*>(bytes), size, why, Ram(), &machine->hardware(), swapStick);
        if (!next) {
            std::cerr << why << '\n';
            return false;
        }
        if (machine) machine->hardware().infraredReplaced();
        Replace(std::move(next));
        return true;
    }
    void Reset() override { RestartFromInput(false); }
    void HardReset() override { RestartFromInput(true); }

    bool Restart(bool factory, std::string& error) {
        const auto flip = Flip();
        const auto disk = factory ? FactoryDisk() : std::vector<uint8_t>{};
        auto next = machine->reset(factory ? &disk : nullptr, &error, true);
        if (!next) return false;
        Replace(std::move(next));
        SetFlip(flip);
        return true;
    }

    bool KeyboardAttached() override { return false; }
    bool PowerButtonSupported() const override { return false; }
    bool BatterySupported() const override { return true; }
    bool SetBattery(const BatteryPower& value) override {
        battery = value;
        if (machine) machine->hardware().setBattery(battery);
        return true;
    }
    HostInfraredPort* InfraredHostPort() override { return this; }
    bool SetBluetooth(const std::string& path, std::string& why) override {
        if (path.empty()) {
            machine->hardware().disconnectBluetooth();
            return true;
        }
        return machine->hardware().connectBluetooth(path, why);
    }
    std::string BluetoothState() override { return machine->hardware().bluetoothAttached() ? "on" : "off"; }

    // The radio is switched with Flight mode on the phone itself.
    std::string PhoneState() const {
        const auto& phone = machine->hardware().phoneBaseband();
        return std::string(phone.radioOn() ? "on " : "off ") + (machine->offlineSimPresent() ? "in " : "out ") +
               std::to_string(phone.signalStrength());
    }
    // The card can only go in or out while the radio is off.
    bool SetPhoneSim(bool in) {
        if (machine->hardware().phoneBaseband().radioOn()) return false;
        machine->setOfflineSim(in);
        return true;
    }
    bool SetPhoneSignal(unsigned signal) {
        if (signal > P900Phone::maxSignal) return false;
        machine->hardware().phoneBaseband().setSignal(signal, machine->elapsed());
        return true;
    }

    bool SetMessaging(std::shared_ptr<frondRadio::MessagingRouter> router, std::shared_ptr<frondRadio::MmsService> mms,
                      std::string number, frondRadio::MessagingCapabilities capabilities) {
        messaging = std::move(router);
        messagingMms = std::move(mms);
        messagingNumber = std::move(number);
        messagingCapabilities = capabilities;
        return ConnectPhoneLine();
    }

    bool SetPcLink(bool enabled, std::string& why) {
        if (enabled == bool(pcLink)) return true;
        if (!enabled) {
            machine->disconnectMRouter();
            pcLink.reset();
            return true;
        }
        auto network = std::make_unique<frondNet::SlirpIp>(nullptr, 1500, frondNet::SlirpIp::Mode::mRouter);
        if (!network->Valid()) {
            why = "Could not start the PC link network.";
            return false;
        }
        if (!machine->connectMRouter(*network, true)) {
            why = "The connector is in use.";
            return false;
        }
        pcLink = std::move(network);
        pcUploadsChecked.fill(false);
        return true;
    }
    const char* PcLinkState() const {
        if (!pcLink) return "off";
        return pcLink->MRouterRegistered() ? "connected" : "waiting";
    }
    frondNet::SlirpIp* PcLink() { return pcLink.get(); }
    bool& PcUploadsChecked(char drive) { return pcUploadsChecked[drive - 'A']; }

    RitaBoard::Flip Flip() const { return machine->hardware().flipState(); }
    void SetFlip(RitaBoard::Flip flip) {
        if (flip == Flip()) return;
        if (penHeld) machine->hardware().setTouch(penX, penY, false);
        penHeld = false;
        machine->hardware().setFlip(flip);
        redraw = true;
    }
    unsigned ShownHeight() const {
        return Flip() == RitaBoard::Flip::closed
               ? (device == deviceTypeSonyEricssonP800 ? 144 : 208) : RitaBoard::displayHeight;
    }
    bool PenPanel(int& left, int& top, int& right, int& bottom) const override {
        left = top = 0;
        right = RitaBoard::displayWidth - 1;
        bottom = ShownHeight() - 1;
        return true;
    }
    bool LcdEnabled() override { return true; }
    const P900Machine& Machine() const { return *machine; }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last) override {
        const auto& panel = machine->hardware().panelFrame();
        first = RitaBoard::displayHeight;
        last = 0;
        for (unsigned y = 0; y < RitaBoard::displayHeight; ++y) {
            bool changed = redraw;
            for (unsigned x = 0; x < RitaBoard::displayWidth; ++x) {
                const auto i = y * RitaBoard::displayWidth + x;
                const auto raw = uint16_t(panel[2 * i]) | uint16_t(panel[2 * i + 1]) << 8;
                const auto rgb = machine->hardware().panelPixelRgb(raw);
                const uint32_t rgba = 0xff000000u | uint32_t(rgb[2]) << 16 | uint32_t(rgb[1]) << 8 | rgb[0];
                changed |= rgba != pixels[i];
                pixels[i] = rgba;
            }
            if (changed) {
                first = std::min(first, y);
                last = y;
            }
        }
        ClearFramebufferDirty();
        return first <= last ? pixels.data() : nullptr;
    }
    void ResetPendingFrame() override { redraw = false; }
    void JamKey(KeyId key, uint32_t ms) override {
        Key(key, true);
        jamKey = key;
        jamEnd = GetTime() + uint64_t(std::max(ms, 16u)) * 1'000'000;
    }
    void SetAudioOutputFenced(bool fenced) override {
        audioFenced = fenced;
        machine->hardware().setMicrophoneFenced(fenced);
        UpdateAudio();
    }
    AudioInputDemand MicrophoneDemand() override { return machine->hardware().microphoneDemand(); }
    void SetMicrophoneSource(const AudioInputSource* source) override {
        microphone = source;
        machine->hardware().setMicrophone(source);
    }

    bool GuestServicesSupported() const override { return false; }
    bool PrepareM68kSupport() override { return false; }
    bool RunToPaceSyscall(uint16_t, uint64_t, uint64_t) override { return false; }
    bool ExecuteInjected(uint64_t, uint64_t) override { return false; }
    void DumpMMU() override {}
    void SuspendTimerInterrupts(bool) override {}

   protected:
    void OnSetFramebufferDirty() override { redraw = true; }
    bool OnSleep() override { return false; }
    void OnWakeup() override {}
    void OnSetAudioQueue(AudioQueue*) override { UpdateAudio(); }
    void OnSetPcmOutputEnabled() override { UpdateAudio(); }
    void OnSetPcmSuspended() override { UpdateAudio(); }
    void OnSdInsert() override {}
    void OnSdRemount() override {}
    void OnSdEject() override {}

   private:
    RitaSoc(DeviceType5 device, std::vector<uint8_t> firmware, P900Machine::Engine engine)
        : device(device), engine(engine), firmware(std::move(firmware)) {
        ramSize = deviceProfile5(device)->minRam;
        displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, GetDisplayMode());
    }

    static constexpr auto core = P900Machine::Core::arm926ejs;
    static size_t NorSize(DeviceType5 device) { return deviceProfile5(device)->norSize; }
    P900Machine::RamSize Ram() const {
        return device == deviceTypeSonyEricssonP910 ? P900Machine::RamSize::mib32 : P900Machine::RamSize::mib16;
    }
    std::vector<uint8_t> Nor() const { return {firmware.begin(), firmware.begin() + NorSize(device)}; }
    std::vector<uint8_t> FactoryDisk() const { return {firmware.begin() + NorSize(device), firmware.end()}; }
    void RestartFromInput(bool factory) {
        std::string error;
        if (!Restart(factory, error)) std::cerr << error << '\n';
    }
    void Replace(std::unique_ptr<P900Machine> next) {
        SoC::Reset();
        if (machine) next->hardware().moveBluetoothFrom(machine->hardware());
        machine = std::move(next);
        ConnectPhoneLine();
        pcUploadsChecked.fill(false);
        if (pcLink) {
            pcLink->Reset();
            if (!pcLink->Valid() || !machine->connectMRouter(*pcLink, true)) pcLink.reset();
        }
        if (infraredHooks.read) Infrared().SetHooks(&infraredHooks);
        penHeld = false;
        jamEnd = keyRelease = 0;
        redraw = true;
        SetBattery(battery);
        machine->hardware().setMicrophoneFenced(audioFenced);
        machine->hardware().setMicrophone(microphone);
        UpdateAudio();
    }
    bool ConnectPhoneLine() {
        // Another Frond on this computer to call, as ports MINE:THEIRS.
        if (const auto ports = std::getenv("FROND_P900_GSM_LINK"); ports && machine) {
            auto& line = machine->hardware().phoneBaseband().phoneLine();
            line.SetLink({});
            line.SetLink(frondRadio::CellularLink::Local(ports));
            if (!line.Linked()) std::fprintf(stderr, "The phone could not open its local link\n");
        }
        if (machine && messagingMms) machine->hardware().phoneBaseband().dataPort().setMms(messagingMms, messagingNumber);
        return machine && messaging &&
               machine->hardware().phoneBaseband().phoneLine().SetMessaging(messaging, messagingNumber, messagingCapabilities);
    }
    // Host endpoints keep this port across resets and session loads.
    HostInfraredPort& Infrared() const { return *machine->hardware().infraredPort(); }
    uint64_t Time() override { return Infrared().Time(); }
    bool SetHooks(const SerialHostHooks* hooks) override {
        if (!Infrared().SetHooks(hooks)) return false;
        infraredHooks = hooks ? *hooks : SerialHostHooks{};
        return true;
    }
    bool PowerEnabled() override { return Infrared().PowerEnabled(); }
    bool ReceiveEnabled() override { return Infrared().ReceiveEnabled(); }
    HostUartMode Mode() override { return Infrared().Mode(); }
    bool PreserveStreamOnModeChange() const override { return Infrared().PreserveStreamOnModeChange(); }
    void Kick() override { Infrared().Kick(); }
    bool HostIoPaused() override { return Infrared().HostIoPaused(); }
    bool Sleeping() override { return Infrared().Sleeping(); }

    MemoryStickCard* classicMemoryStick() override { return machine->hardware().classicMemoryStick(); }
    MemoryStickProCard* memoryStickProCard() override { return machine->hardware().memoryStickProCard(); }
    bool memoryStickInserted() const override { return machine->hardware().memoryStickInserted(); }
    bool attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted) override {
        if (!machine->hardware().attachMemoryStick(std::move(card), inserted)) return false;
        PcUploadsChecked('D') = false;
        return true;
    }
    bool attachMemoryStickPro(MsProStore&& store, bool inserted, bool protect) override {
        if (!machine->hardware().attachMemoryStickPro(std::move(store), inserted, protect)) return false;
        PcUploadsChecked('D') = false;
        return true;
    }
    bool setMemoryStickInserted(bool inserted) override {
        PcUploadsChecked('D') = false;
        return machine->hardware().setMemoryStickInserted(inserted);
    }
    void detachMemoryStick() override {
        PcUploadsChecked('D') = false;
        machine->hardware().detachMemoryStick();
    }
    void swapMemoryStickOnLoad(bool swap) override { swapStick = swap; }
    void finishMemoryStickSwap() override {
        machine->hardware().finishMemoryStickSwap();
        swapStick = false;
    }

    void UpdateAudio() {
        if (machine) machine->hardware().setAudioQueue(pcmEnabled && !pcmSuspended && !audioFenced ? audioQueue : nullptr);
    }
    void Key(KeyId key, bool down) {
        static constexpr uint8_t face[] = {0xb3, 0xa7, 0xae, 0xad, '1','2','3','4','5','6','7','8','9',0x85,'0',0x7f};
        static constexpr uint8_t thumb[] = {
            'Q','W','E','R','T','Y','U','I','O','P', 'A','S','D','F','G','H','J','K','L',0x01,
            0x79,'Z','X','C','V','B','N','M',0x7a,0x03,0x12,0x05,0x19};
        auto& board = machine->hardware();
        if (key == keyIdLid) {
            if (down) SetFlip(Flip() == RitaBoard::Flip::closed ? RitaBoard::Flip::open : RitaBoard::Flip::closed);
        } else if (key == keyIdJogUp || key == keyIdJogDown) {
            if (down) board.jogStep(key == keyIdJogDown);
        } else if (key == keyIdJogPress) board.setJogPressed(down);
        else if (key == keyIdBack && Flip() == RitaBoard::Flip::closed) board.setFlipKey(0xa7, down);
        else if (key >= p900Key(0) && key < p900Key(p900KeyCount) && Flip() == RitaBoard::Flip::closed)
            board.setFlipKey(face[key - p900Key(0)], down);
        else if (device == deviceTypeSonyEricssonP910 && key >= p910ThumbKey(0) && key < p910ThumbKey(p910ThumbKeyCount))
            board.setFlipKey(thumb[key - p910ThumbKey(0)], down);
    }
    void PumpInput() {
        const auto now = GetTime();
        if (jamEnd && now >= jamEnd) {
            Key(jamKey, false);
            jamEnd = 0;
        }
        while (keyEventQueue->GetSize()) {
            const auto event = keyEventQueue->Peek();
            if (!event.keyDown && event.key != keyIdLid && now < keyRelease) break;
            keyEventQueue->Pop();
            if (event.keyDown && event.key != keyIdLid) keyRelease = now + 16'000'000;
            Key(event.key, event.keyDown);
        }
        while (penEventQueue->GetSize()) {
            const auto event = penEventQueue->Peek();
            if (penHeld && !event.penDown && now < penRelease) break;
            penEventQueue->Pop();
            if (event.penDown && (event.x < 0 || event.x >= int(RitaBoard::displayWidth) ||
                                  event.y < 0 || event.y >= int(ShownHeight()))) continue;
            if (event.penDown) {
                if (!penHeld) penRelease = now + 16'000'000;
                penX = event.x;
                penY = event.y;
            }
            machine->hardware().setTouch(penX, penY, event.penDown);
            penHeld = event.penDown;
        }
    }

    DeviceType5 device;
    P900Machine::Engine engine;
    // The session's firmware field holds the merged core followed by the factory C: image.
    std::vector<uint8_t> firmware, saved;
    std::unique_ptr<frondNet::SlirpIp> pcLink;
    std::shared_ptr<frondRadio::MessagingRouter> messaging;
    std::shared_ptr<frondRadio::MmsService> messagingMms;
    std::string messagingNumber;
    frondRadio::MessagingCapabilities messagingCapabilities;
    std::array<bool, 26> pcUploadsChecked{};
    std::unique_ptr<P900Machine> machine;
    MemoryStickController* stick = msCtrlrInitForSlot(*this);
    bool swapStick = false;
    SerialHostHooks infraredHooks{};
    std::array<uint32_t, RitaBoard::displayWidth * RitaBoard::displayHeight> pixels{};
    KeyId jamKey = keyInvalid;
    uint64_t jamEnd = 0, penRelease = 0, keyRelease = 0;
    int penX = 0, penY = 0;
    bool redraw = true, penHeld = false, audioFenced = false;
    const AudioInputSource* microphone = nullptr;
};
