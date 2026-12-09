#include "soc_TungstenT.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "CPU.h"
#include "audio_queue.h"
#include "MMU.h"
#include "device_configuration.h"
#include "patch_dispatch.h"

namespace {
constexpr uint64_t nsPerSecond = 1000000000;
constexpr uint64_t inputPeriod = Omap1510::cpuHz / 1000;
constexpr uint64_t minimumPenCycles = 20 * inputPeriod;
constexpr uint64_t minimumKeyCycles = 28 * inputPeriod;

// Indexed by column, then row. Unpopulated slots stay open.
constexpr std::array<KeyId, 15> keyMatrix{
    keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4, keyIdSelect,
    keyIdLeft, keyIdDown, keyIdUp, keyIdRight, keyInvalid,
    keyIdPower, keyInvalid, keyInvalid, keyInvalid, keyIdVoice
};

uint32_t Abgr(uint16_t rgb565) {
    const unsigned r = rgb565 >> 11, g = (rgb565 >> 5) & 63, b = rgb565 & 31;
    return 0xff000000 | ((b << 3 | b >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2);
}
}

struct SocTungstenT::SerialPort final : HostUartPort {
    explicit SerialPort(SocTungstenT& soc) : soc(soc) {}
    SocTungstenT& soc;
    Read read = nullptr;
    Write write = nullptr;
    Active active = nullptr;
    Detached detached = nullptr;
    void* context = nullptr;
    mutable unsigned disables = 0;
    mutable bool wasOn = false;

    void Wire() {
        SerialHostHooks hooks{this,
            [](void* p) { auto& port = *static_cast<SerialPort*>(p); return port.read(port.context); },
            [](uint_fast16_t byte, void* p) { auto& port = *static_cast<SerialPort*>(p); port.write(byte, port.context); },
            [](void* p) { auto& port = *static_cast<SerialPort*>(p); return port.active(port.context); }};
        soc.machine->setSerialHooks(false, &hooks);
    }
    bool Attach(Read r, Write w, Active a, Detached d, void* c) override {
        if (context || soc.Halted() || soc.serialCheckpoints) return false;
        read = r;
        write = w;
        active = a;
        detached = d;
        context = c;
        wasOn = ReceiverEnabled();
        Wire();
        return true;
    }
    void Detach() override {
        soc.machine->setSerialHooks(false, nullptr);
        soc.machine->setSerialInputs(0);
        context = nullptr;
    }
    void Replaced() {
        if (!context) return;
        void* peer = context;
        Detach();
        if (detached) detached(peer);
    }
    bool SetInputs(uint8_t asserted) override {
        if (soc.Halted() || soc.serialCheckpoints) return false;
        soc.machine->setSerialInputs(asserted);
        return true;
    }
    bool WantsInput() const override { return soc.machine->serialWantsInput(); }
    bool ReceiverEnabled() const override { return Mode().receive; }
    uint32_t DisableCount() const override {
        const bool on = ReceiverEnabled();
        if (wasOn && !on) ++disables;
        wasOn = on;
        return disables;
    }
    void Kick() override { soc.machine->kickSerial(); }
    HostUartMode Mode() const override { return soc.machine->serialMode(false); }
    bool ModemSide(uint64_t& nowNs, bool& dtr) const override {
        nowNs = soc.GetTime();
        dtr = soc.machine->serialDtr();
        return true;
    }
};

struct SocTungstenT::InfraredPort final : HostInfraredPort {
    explicit InfraredPort(SocTungstenT& soc) : soc(soc) {}
    SocTungstenT& soc;
    SerialHostHooks hooks{};

    uint64_t Time() override { return soc.GetTime(); }
    bool SetHooks(const SerialHostHooks* next) override {
        if (next && (soc.Halted() || soc.serialCheckpoints)) return false;
        hooks = next ? *next : SerialHostHooks{};
        soc.machine->setSerialHooks(true, next ? &hooks : nullptr);
        return true;
    }
    bool PowerEnabled() override { return Mode().transmit; }
    bool ReceiveEnabled() override { return Mode().receive; }
    HostUartMode Mode() override { return soc.machine->serialMode(true); }
    void Kick() override { soc.machine->kickSerial(); }
    bool HostIoPaused() override { return soc.Halted() || soc.serialCheckpoints; }
    bool Sleeping() override { return soc.PowerSleeping(); }
    bool KeyboardAttached() override { return false; }
};

// Palm OS looks up the running DAL in the big card database directory.
SocTungstenT::SocTungstenT(const uint8_t* nor, DeviceType5 device)
    : device(device), firmware(nor, nor + Omap1510::flashSize),
      machine(std::make_unique<Omap1510>(firmware.data(), Omap1510::tungstenBootOffset,
                                        deviceProfile5(device)->minRam)) {
    ramSize = deviceProfile5(device)->minRam;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(GetDeviceType(), GetDisplayMode());
    AttachMachine();
}

SocTungstenT::~SocTungstenT() {
    destroyPatchDispatch(patchDispatch);
    std::free(mem);
    std::free(systemState);
    std::free(pacePatch);
}

void SocTungstenT::AttachMachine() {
    cpu = machine->cpu();
    fault = {};
    machine->setTrace([](void* context, const Omap1510::Access& access) {
        if (!access.mapped) static_cast<SocTungstenT*>(context)->fault = access;
    }, this);
    ReleaseInput();
    OnSetAudioQueue(audioQueue);
    machine->setMicrophoneSource(&microphone);
    machine->setMicrophoneFenced(microphoneFences != 0);
}

void SocTungstenT::SetMicrophoneSource(const AudioInputSource* source) {
    machine->setMicrophoneSource(source);
    microphone = source ? *source : AudioInputSource{};
    if (microphoneFences && microphone.fence) microphone.fence(microphone.context, true);
}

void SocTungstenT::DisarmMicrophone() {
    microphoneDisarmPending = microphoneFences != 0;
    if (!microphoneDisarmPending) SetMicrophoneSource(nullptr);
}

void SocTungstenT::FenceMicrophone(bool on) {
    const bool wasFenced = microphoneFences != 0;
    if (on) ++microphoneFences;
    else --microphoneFences;
    const bool fenced = microphoneFences != 0;
    machine->setMicrophoneFenced(fenced);
    if (wasFenced != fenced && microphone.fence) microphone.fence(microphone.context, fenced);
    if (!fenced && microphoneDisarmPending) DisarmMicrophone();
}

std::function<void()> SocTungstenT::CapturePeripheralInput() {
    const bool previous = microphoneDisarmPending;
    const std::weak_ptr<int> lifetime = checkpointLifetime;
    FenceMicrophone(true);
    std::shared_ptr<SocTungstenT> fence(this, [lifetime](SocTungstenT* soc) {
        if (!lifetime.expired()) soc->FenceMicrophone(false);
    });
    return [fence, lifetime, previous] {
        if (!lifetime.expired()) fence->microphoneDisarmPending = previous;
    };
}

HostUartPort* SocTungstenT::SerialHostPort() {
    if (!serialPort) serialPort = std::make_unique<SerialPort>(*this);
    return serialPort.get();
}

HostInfraredPort* SocTungstenT::InfraredHostPort() {
    if (!infraredPort) infraredPort = std::make_unique<InfraredPort>(*this);
    return infraredPort.get();
}

void SocTungstenT::BeginSerialCheckpoint() {
    if (!serialCheckpoints++) machine->setHostIoPaused(true);
}

void SocTungstenT::EndSerialCheckpoint() {
    if (!--serialCheckpoints) machine->setHostIoPaused(false);
}

void SocTungstenT::RestorePeripheralLinks(bool checkpoint) {
    machine->setHostIoPaused(serialCheckpoints != 0);
    if (serialPort && serialPort->context) {
        if (checkpoint) serialPort->Wire();
        else serialPort->Replaced();
    }
    if (infraredPort && infraredPort->hooks.context) {
        auto& hooks = infraredPort->hooks;
        if (!checkpoint && hooks.replaced) hooks.replaced(hooks.context);
        machine->setSerialHooks(true, &hooks);
    }
    GetUsbPort().SetNotify(usbHost.pinsChanged, usbHost.context);
    machine->setUsbCable(usbCable);
    if (!checkpoint && usbHost.replaced) usbHost.replaced(usbHost.context);
}

void SocTungstenT::SetUsbCable(bool attached) {
    usbCable = attached;
    machine->setUsbCable(attached);
}

uint64_t SocTungstenT::ServiceUsb(uint64_t cycle) {
    if (!usbHost.tick || UsbHostIoPaused()) return UINT64_MAX;
    const uint64_t now = GetTime();
    auto wake = usbHost.wake ? usbHost.wake(usbHost.context) : now;
    if (wake <= now) {
        usbHost.tick(usbHost.context, now);
        machine->updateUsbIrqs();
        wake = usbHost.wake ? usbHost.wake(usbHost.context) : UINT64_MAX;
    }
    if (wake == UINT64_MAX) return wake;
    // USB tokens can be due between the 1 ms input polls.
    const auto deadline = uint64_t((__uint128_t(wake) * CoreHz() + nsPerSecond - 1) / nsPerSecond);
    return std::max(cycle + 1, deadline);
}

void SocTungstenT::OnSetAudioQueue(AudioQueue* queue) {
    if (queue) audioQueueClear(queue);
    machine->setAudioQueue(PcmOutputEnabled() && !pcmSuspended && !outputFenced ? queue : nullptr);
}

bool SocTungstenT::EnableFast() { return fast = machine->enableFast(); }

uint64_t SocTungstenT::GetTime() {
    return uint64_t(__uint128_t(machine->cycles()) * nsPerSecond / CoreHz());
}

void SocTungstenT::DumpMMU() {
    mmuDump(cpuGetMMU(cpu));
}

std::string SocTungstenT::StopText() const {
    char text[100];
    std::snprintf(text, sizeof(text), "unmapped I/O %s at 0x%08x (PC 0x%08x)",
                  fault.write ? "write" : "read", fault.address, fault.pc);
    return text;
}

void SocTungstenT::SetKey(KeyId key, bool down) {
    if (key == keyInvalid) return;
    const auto found = std::find(keyMatrix.begin(), keyMatrix.end(), key);
    if (found == keyMatrix.end()) return;
    const unsigned slot = found - keyMatrix.begin();
    machine->setKey(slot % 5, slot / 5, down);
}

void SocTungstenT::JamKey(KeyId key, uint32_t durationMsec) {
    if (jammedKey != key) SetKey(jammedKey, false);
    jammedKey = key;
    jammedKeyAt = machine->cycles();
    releaseJammedKeyAt = jammedKeyAt + durationMsec * inputPeriod;
    SetKey(key, true);
}

void SocTungstenT::PumpInput(uint64_t now) {
    if (jammedKey != keyInvalid && now >= releaseJammedKeyAt) {
        SetKey(jammedKey, false);
        jammedKey = keyInvalid;
    }
    while (keyEventQueue->GetSize()) {
        const auto& event = keyEventQueue->Peek();
        if (event.key <= keyInvalid || event.key >= keyIdCount) {
            keyEventQueue->Pop();
            continue;
        }
        if (keyNextEdge[event.key] > now) break;
        const auto next = keyEventQueue->Pop();
        if (next.key == jammedKey) continue;
        if (next.key == keyIdPower) {
            powerPopped = true;
            powerPoppedAt = GetTime();
        }
        keyNextEdge[next.key] = now + minimumKeyCycles;
        SetKey(next.key, next.keyDown);
    }
    if (!penEventQueue->GetSize() || now < nextPen) return;
    const auto next = penEventQueue->Pop();
    const auto interval = next.penDown && !penDown ? minimumPenCycles : inputPeriod;
    penDown = next.penDown;
    machine->setPen(next.x, next.y, penDown);
    nextPen = now + interval;
}

void SocTungstenT::ReleaseInput() {
    SoC::Reset();
    for (auto key : keyMatrix) SetKey(key, false);
    machine->setPen(0, 0, false);
    keyNextEdge.fill(0);
    jammedKey = keyInvalid;
    nextPen = nextInput = nextFrame = cycleRemainder = 0;
    redraw = true;
    lcdOn = false;
}

uint64_t SocTungstenT::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (Halted() || !maxCycles || !cyclesPerSecond) return maxCycles;
    const uint64_t rate = FollowsCoreClock() ? std::min(cyclesPerSecond, FollowHz()) : cyclesPerSecond;
    const uint64_t before = machine->cycles();
    const auto wanted = std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * rate / cyclesPerSecond));
    const auto started = std::chrono::steady_clock::now();
    do {
        const uint64_t now = machine->cycles();
        if (now >= nextInput) {
            PumpInput(now);
            nextInput = now + inputPeriod;
        }
        const uint64_t end = std::min({before + wanted, nextInput, ServiceUsb(now)});
        machine->runUntil(end);
        runInstructions += machine->cycles() - now;
    } while (!Halted() && machine->cycles() - before < wanted && !HostInputPending() &&
             std::chrono::steady_clock::now() - started < std::chrono::milliseconds(12));

    if (PowerSleeping() && microphone.pull) DisarmMicrophone();
    if (Halted()) return maxCycles;
    const __uint128_t credit = __uint128_t(machine->cycles() - before) * cyclesPerSecond + cycleRemainder;
    cycleRemainder = uint64_t(credit % rate);
    return uint64_t(credit / rate);
}

uint32_t* SocTungstenT::GetPendingFrame(uint32_t& first, uint32_t& last) {
    const auto now = machine->cycles();
    if (!redraw && now < nextFrame) return nullptr;
    nextFrame = now + CoreHz() / 120;
    lcdOn = machine->readFrame(rgb565.data());
    if (!lcdOn) rgb565.fill(0);
    first = height;
    last = 0;
    for (unsigned y = 0; y < height; ++y) {
        bool dirty = redraw;
        for (unsigned x = 0; x < width; ++x) {
            const unsigned at = y * width + x;
            const uint32_t pixel = Abgr(rgb565[at]);
            dirty |= pixel != pixels[at];
            pixels[at] = pixel;
        }
        if (dirty) {
            first = std::min(first, y);
            last = y;
        }
    }
    redraw = false;
    return first <= last ? pixels.data() : nullptr;
}

void SocTungstenT::SetSdWriteProtect(bool on) {
    sdProtected = on;
    machine->setSdWriteProtect(on);
}

void SocTungstenT::OnSdInsert() {
    std::strncpy(cardId, sdCardGetId(), sizeof(cardId) - 1);
    machine->setSdCard(true);
}

void SocTungstenT::OnSdRemount() { machine->setSdWriteProtect(sdProtected); }

void SocTungstenT::OnSdEject() {
    cardId[0] = '\0';
    machine->setSdCard(false);
}

void SocTungstenT::Reset() {
    auto reset = std::make_unique<Omap1510>(firmware.data(), Omap1510::tungstenBootOffset, ramSize);
    std::memcpy(reset->sdram(), machine->sdram(), ramSize);
    reset->preserveRtcFrom(*machine);
    if (!machine->sliderOpen()) reset->setSliderOpen(false);
    reset->preserveBluetoothFrom(*machine, false);
    if (fast) reset->enableFast();
    DisarmMicrophone();
    machine = std::move(reset);
    AttachMachine();
    if (cardInserted) OnSdInsert();
    machine->setSdWriteProtect(sdProtected);
    RestorePeripheralLinks(false);
}

bool SocTungstenT::SliderOpen() const { return machine->sliderOpen(); }

void SocTungstenT::SetSliderOpen(bool open) {
    if (machine->sliderOpen() != open) machine->setSliderOpen(open);
}

void SocTungstenT::HardReset() {
    Reset();
    JamKey(keyIdPower, 9000);
}

bool SocTungstenT::Save() {
    if (Halted()) return false;
    return savestate->Save(*machine);
}

bool SocTungstenT::Load(size_t size, void* data) {
    if (!size) return true;
    auto restored = std::make_unique<Omap1510>(firmware.data(), Omap1510::tungstenBootOffset, ramSize);
    std::memcpy(restored->sdram(), machine->sdram(), ramSize);
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(data, size, *restored)) return false;
    if (fast) restored->enableFast();
    const bool checkpoint = RestoringCheckpoint();
    restored->preserveBluetoothFrom(*machine, checkpoint);
    if (checkpoint) restored->preserveSerialPeerFrom(*machine);
    else DisarmMicrophone();
    machine = std::move(restored);
    AttachMachine();
    cardInserted = machine->sdInserted();
    std::strncpy(cardId, machine->sdIdentity(), sizeof(cardId) - 1);
    machine->setSdWriteProtect(sdProtected);
    RestorePeripheralLinks(checkpoint);
    return true;
}

bool SocTungstenT::SetBluetooth(const std::string& path, std::string& error) {
    if (serialCheckpoints) {
        error = "Bluetooth cannot change during temporary guest work.";
        return false;
    }
    return machine->setBluetooth(path, error);
}
