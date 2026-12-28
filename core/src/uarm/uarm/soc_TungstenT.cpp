#include "soc_TungstenT.h"
#include "radio/GsmModem.h"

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
#include "syscall_dispatch.h"
#include "treo600_import.h"

namespace {
constexpr uint64_t nsPerSecond = 1000000000;
constexpr unsigned minimumPenMs = 20, minimumKeyMs = 28, optionMs = 60, optionLateMs = 240;

// Indexed by column, then row. Unpopulated slots stay open.
using KeyMatrix = std::array<KeyId, 15>;
constexpr KeyMatrix sliderKeys{
    keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4, keyIdSelect,
    keyIdLeft, keyIdDown, keyIdUp, keyIdRight, keyInvalid,
    keyIdPower, keyInvalid, keyInvalid, keyInvalid, keyIdVoice
};
constexpr KeyMatrix tungstenEKeys{
    keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4, keyIdPower,
    keyIdLeft, keyIdDown, keyIdUp, keyIdRight, keyIdSelect,
    keyInvalid, keyInvalid, keyInvalid, keyInvalid, keyInvalid
};

constexpr KeyMatrix zire21Keys{
    keyInvalid, keyIdHard1, keyIdHard2, keyIdPower, keyInvalid,
    keyInvalid, keyIdDown, keyIdUp, keyInvalid, keyInvalid,
    keyInvalid, keyInvalid, keyInvalid, keyInvalid, keyInvalid
};
constexpr KeyMatrix zire71Keys{
    keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4, keyIdPower,
    keyIdLeft, keyIdDown, keyIdUp, keyIdRight, keyIdSelect,
    keyIdCapture, keyInvalid, keyInvalid, keyInvalid, keyInvalid
};

// The Treo 600's 6x8 matrix, by column. The fourth application key isn't fitted.
constexpr std::array<KeyId, 48> treo600Keys{
    treoKey(8), treoKey(9), keyIdHard1, keyIdHard2, keyIdHard3, keyIdHard4, keyIdPower, keyIdHome,
    keyIdLeft, keyIdRight, keyIdUp, keyIdDown, keyIdSelect, keyIdVolumeUp, keyIdVolumeDown, keyInvalid,
    treoKey(20), treoKey(30), treoKey(31), treoKey(32), treoKey(35), treoKey(28), treoKey(29), treoKey(19),
    treoKey(18), treoKey(21), treoKey(22), treoKey(23), treoKey(24), treoKey(25), treoKey(26), treoKey(27),
    treoKey(10), treoKey(11), treoKey(12), treoKey(13), treoKey(14), treoKey(15), treoKey(16), treoKey(17),
    treoKey(0), treoKey(1), treoKey(2), treoKey(3), treoKey(4), treoKey(5), treoKey(6), treoKey(7)
};

struct KeyTable { const KeyId* keys; unsigned rows, columns; };
KeyTable keysFor(DeviceType5 device) {
    switch (device) {
        case deviceTypePalmTungstenE: return {tungstenEKeys.data(), 5, 3};
        case deviceTypePalmZire21: return {zire21Keys.data(), 5, 3};
        case deviceTypePalmZire71: return {zire71Keys.data(), 5, 3};
        case deviceTypePalmTreo600: return {treo600Keys.data(), 8, 6};
        default: return {sliderKeys.data(), 5, 3};
    }
}

// Offsets in the NOR of the DAL's doze and of the Thumb address in the idle loop it returns to. The T2's NOR has an
// unused copy of the DAL at its start.
struct IdleSites { uint32_t doze, idleReturn; };
IdleSites idleSitesFor(DeviceType5 device) {
    switch (device) {
        case deviceTypeTungstenT: return {0x1a9f0, 0x9495};
        case deviceTypeTungstenT2: return {0x1fe470, 0x1ed0c1};
        case deviceTypePalmTungstenE: return {0xa77cc, 0x8136d};
        case deviceTypePalmZire21: return {0xa2a6c, 0x80bc1};
        case deviceTypePalmZire71: return {0xa6b64, 0x8137d};
        // In the ROM its flash unpacks to.
        case deviceTypePalmTreo600: return {0x952ac, 0x66509};
        default: return {};
    }
}

const Omap1510Board& boardFor(DeviceType5 device) {
    switch (device) {
        case deviceTypePalmTungstenE: return tungstenEBoard;
        case deviceTypePalmZire21: return zire21Board;
        case deviceTypePalmZire71: return zire71Board;
        case deviceTypePalmTreo600: return treo600Board;
        case deviceTypeTungstenT2: return tungstenT2Board;
        default: return tungstenTBoard;
    }
}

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
        if (next && (soc.Halted() || soc.serialCheckpoints || soc.irKeyboard.Attached() || soc.irKeyboard.Pending())) return false;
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
    bool KeyboardAttached() override { return soc.irKeyboard.Attached(); }
};

// Palm OS runs the NOR from flashVirtualBase once the MMU is on. The NOR past the image is blank.
SocTungstenT::SocTungstenT(const uint8_t* nor, DeviceType5 device)
    : device(device), board(boardFor(device)),
      flashVirtualBase(board.flashBase), norBytes(deviceProfile5(device)->norSize), firmware(nor, nor + norBytes) {
    firmware.resize(Omap1510::flashSize, 0xff);
    machine = NewMachine();
    ramSize = deviceProfile5(device)->minRam;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(GetDeviceType(), GetDisplayMode());
    if (board.treo600) unpackedRom = treo600Firmware::RomImage(nor, norBytes);
    if (!paceDiscoverZodiac(&paceSites, flashVirtualBase, Rom().data(), board.treo600 ? unpackedRom.size() : norBytes)) paceSites = {};
    AttachMachine();
    syscallDispatch = initSyscallDispatch(this);
}

std::unique_ptr<Omap1510> SocTungstenT::NewMachine() { return std::make_unique<Omap1510>(firmware.data(), board); }

SocTungstenT::~SocTungstenT() {
    if (capture) std::fclose(capture);
    if (captureQueue) audioQueueDestroy(captureQueue);
    if (syscallDispatch) destroySyscallDispatch(syscallDispatch);
    destroyPatchDispatch(patchDispatch);
    std::free(mem);
    std::free(systemState);
    std::free(pacePatch);
}

// checkpoint: a guest call's checkpoint coming back, which keeps the saved keys and pen and the input pacing
// (CapturePeripheralInput has put that back).
void SocTungstenT::AttachMachine(bool checkpoint) {
    // A new machine (reset, load, checkpoint restore) ends any guest call and maps the ROM again.
    guestCall = paceMapped = false;
    cpu = machine->cpu();
    fault = {};
    machine->setTrace([](void* context, const Omap1510::Access& access) {
        if (!access.mapped) static_cast<SocTungstenT*>(context)->fault = access;
    }, this);
    if (!checkpoint) ReleaseInput();
    OnSetAudioQueue(audioQueue);
    machine->setMicrophoneSource(&microphone);
    machine->setMicrophoneFenced(microphoneFences != 0);
    machine->setCameraSource(&camera, microphoneFences != 0);
    machine->setHeadphones(headphones);
    machine->setBattery(battery.Percent(), battery.ExternalPower());
}

bool SocTungstenT::SetHeadphones(bool in) {
    if (!board.jack) return false;
    headphones = in;
    machine->setHeadphones(in);
    return true;
}

bool SocTungstenT::SetHoldSwitch(bool on) {
    if (!board.treo600) return false;
    machine->setSilent(on);
    return true;
}

bool SocTungstenT::SetBattery(const BatteryPower& value) {
    if (!board.battery) return false;
    battery = value;
    machine->setBattery(battery.Percent(), battery.ExternalPower());
    return true;
}

void SocTungstenT::SetMicrophoneSource(const AudioInputSource* source) {
    machine->setMicrophoneSource(source);
    microphone = source ? *source : AudioInputSource{};
    if (microphoneFences && microphone.fence) microphone.fence(microphone.context, true);
}

void SocTungstenT::SetCameraSource(const CameraSource* source) {
    if (camera.disarm) camera.disarm(camera.context);
    camera = source ? *source : CameraSource{};
    if (microphoneFences && camera.fence) camera.fence(camera.context, true);
    machine->setCameraSource(&camera, microphoneFences != 0);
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
    machine->setCameraSource(&camera, fenced);
    if (wasFenced != fenced && camera.fence) camera.fence(camera.context, fenced);
    if (!fenced && microphoneDisarmPending) DisarmMicrophone();
}

std::function<void()> SocTungstenT::CapturePeripheralInput() {
    const bool previous = microphoneDisarmPending;
    const std::weak_ptr<int> lifetime = checkpointLifetime;
    FenceMicrophone(true);
    std::shared_ptr<SocTungstenT> fence(this, [lifetime](SocTungstenT* soc) {
        if (!lifetime.expired()) soc->FenceMicrophone(false);
    });
    return [fence, lifetime, previous, edges = keyNextEdge, option = optionSettled, pen = nextPen, input = nextInput, frame = nextFrame,
            remainder = cycleRemainder, lcd = lcdOn] {
        if (lifetime.expired()) return;
        auto& soc = *fence;
        soc.microphoneDisarmPending = previous;
        soc.keyNextEdge = edges;
        soc.optionSettled = option;
        soc.nextPen = pen;
        soc.nextInput = input;
        soc.nextFrame = frame;
        soc.cycleRemainder = remainder;
        soc.lcdOn = lcd;
        soc.redraw = true;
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

void SocTungstenT::AttachKeyboard(bool value) {
    if (!deviceProfileRuns5(*deviceProfile5(device), DeviceHardware5::infraredKeyboard)) return;
    if (value && infraredPort && infraredPort->hooks.context) return;
    irKeyboard.Attach(value);
}

bool SocTungstenT::KeyboardKey(uint8_t code, bool down) {
    // A press only reaches a listening receiver; a release always goes, so no key stays held.
    return (!down || machine->serialMode(true).receive) && irKeyboard.Key(code, down);
}

// Runs on the 1 ms input poll. A packet is handed over whole, at the keyboard's own pace.
void SocTungstenT::ServiceKeyboard() {
    if (!irKeyboard.Pending() || !machine->infraredKeyboardReady()) return;
    const uint64_t now = GetTime();
    uint8_t packet[6]{};
    for (unsigned i = 0; i < 6; ++i) {
        // 11 bits a byte at 9600 baud.
        const auto byte = irKeyboard.Read(now + i * 1145834);
        if (byte > 0xff) return;
        packet[i] = uint8_t(byte);
    }
    machine->receiveInfraredKeyboard(packet);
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
    if (capture) queue = captureQueue;
    else if (!PcmOutputEnabled() || pcmSuspended || outputFenced) queue = nullptr;
    machine->setAudioQueue(queue);
}

bool SocTungstenT::SetPcmCapture(const std::string& path) {
    DrainCapture();
    if (capture) std::fclose(capture);
    capture = path.empty() ? nullptr : std::fopen(path.c_str(), "wb");
    captureFrames = captureLoud = capturePeak = 0;
    if (capture && !captureQueue) captureQueue = audioQueueCreate(1 << 16);
    OnSetAudioQueue(audioQueue);
    return path.empty() || capture;
}

std::string SocTungstenT::PcmCaptureSummary() const {
    return std::to_string(captureFrames) + " frames, " + std::to_string(captureLoud) + " not silent, peak " +
           std::to_string(capturePeak);
}

void SocTungstenT::DrainCapture() {
    if (!capture) return;
    std::array<uint32_t, 1024> frames;
    while (const size_t count = audioQueuePopChunk(captureQueue, frames.data(), frames.size())) {
        std::fwrite(frames.data(), sizeof(uint32_t), count, capture);
        captureFrames += count;
        for (size_t i = 0; i < count; ++i) {
            const int l = int16_t(frames[i]), r = int16_t(frames[i] >> 16);
            const unsigned peak = unsigned(std::max(std::abs(l), std::abs(r)));
            captureLoud += peak != 0;
            capturePeak = std::max(capturePeak, peak);
        }
    }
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
    if (key == keyIdHold && board.treo600) return machine->setSilent(down);
    const auto table = keysFor(device);
    const unsigned count = table.rows * table.columns;
    const unsigned slot = std::find(table.keys, table.keys + count, key) - table.keys;
    if (slot < count) machine->setKey(slot % table.rows, slot / table.rows, down);
}

void SocTungstenT::JamKey(KeyId key, uint32_t durationMsec) {
    if (jammedKey != key) SetKey(jammedKey, false);
    jammedKey = key;
    jammedKeyAt = machine->cycles();
    releaseJammedKeyAt = jammedKeyAt + durationMsec * (CoreHz() / 1000);
    SetKey(key, true);
}

void SocTungstenT::PumpInput(uint64_t now) {
    const uint64_t inputPeriod = CoreHz() / 1000;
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
        // The Treo 600's ROM takes longer to see Option for A and Z, the & and * keys.
        const bool late = event.key == treoKey(10) || event.key == treoKey(21);
        const uint64_t settled = optionSettled && late ? optionSettled + (optionLateMs - optionMs) * inputPeriod : optionSettled;
        if (keyNextEdge[event.key] > now || (event.keyDown && settled > now)) break;
        const auto next = keyEventQueue->Pop();
        if (next.key == jammedKey) continue;
        if (next.key == keyIdPower) {
            powerPopped = true;
            powerPoppedAt = GetTime();
        }
        // The Treo 600's driver only counts Option for a key that goes down after it, so that key
        // waits and is then held for as long.
        const bool option = board.treo600 && next.keyDown && next.key == treoKey(20);
        const bool waited = optionSettled && next.keyDown;
        // Keep the wake key down through the first half second, even if the DSP is still awake.
        const bool wake = next.keyDown && board.tungstenT && !machine->lcdEnabled();
        const unsigned holdMs = wake ? 500 : (option || waited ? optionMs : minimumKeyMs);
        keyNextEdge[next.key] = now + holdMs * inputPeriod;
        if (next.keyDown) optionSettled = option ? keyNextEdge[next.key] : 0;
        SetKey(next.key, next.keyDown);
    }
    if (!penEventQueue->GetSize() || now < nextPen) return;
    const auto next = penEventQueue->Pop();
    const auto interval = next.penDown && !penDown ? minimumPenMs * inputPeriod : inputPeriod;
    penDown = next.penDown;
    machine->setPen(next.x, next.y, penDown);
    nextPen = now + interval;
}

void SocTungstenT::ReleaseInput() {
    SoC::Reset();
    const auto table = keysFor(device);
    for (unsigned slot = 0; slot < table.rows * table.columns; ++slot) SetKey(table.keys[slot], false);
    machine->setPen(0, 0, false);
    keyNextEdge.fill(0);
    optionSettled = 0;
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
            nextInput = now + CoreHz() / 1000;
            ServiceKeyboard();
        }
        const uint64_t end = std::min({before + wanted, nextInput, ServiceUsb(now)});
        machine->runUntil(end);
        runInstructions += machine->cycles() - now;
        DrainCapture();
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
    if (machine->sameFrame(lastFrame) && !redraw) return nullptr;
    lcdOn = machine->readFrame(rgb565.data());
    if (!lcdOn) rgb565.fill(0);
    const unsigned side = board.screen;
    first = side;
    last = 0;
    for (unsigned y = 0; y < side; ++y) {
        bool dirty = redraw;
        for (unsigned x = 0; x < side; ++x) {
            const unsigned at = y * side + x;
            const uint32_t pixel = Abgr(rgb565[y * width + x]);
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

void SocTungstenT::OnSdRemount() {
    machine->remountSd();
    machine->setSdWriteProtect(sdProtected);
}

void SocTungstenT::OnSdEject() {
    cardId[0] = '\0';
    machine->setSdCard(false);
}

bool SocTungstenT::SetTreoMessaging(std::shared_ptr<frondRadio::MessagingRouter> router,
                                    std::shared_ptr<frondRadio::MmsService> mms, std::string_view number,
                                    frondRadio::MessagingCapabilities capabilities) {
    return machine->SetTreoMessaging(std::move(router), std::move(mms), number, capabilities);
}

std::string SocTungstenT::PhoneState() const {
    auto* modem = machine->phone();
    if (!modem) return "unavailable";
    return std::string(modem->Powered() ? "on" : "off") + (modem->SimInserted() ? " in " : " out ") +
           std::to_string(modem->Signal());
}

bool SocTungstenT::SetPhonePower(bool on) {
    if (!machine->phone()) return false;
    if (machine->phone()->Powered() != on) JamKey(keyIdPower, 2600);
    return true;
}

bool SocTungstenT::SetPhoneSim(bool in) { return machine->phone() && machine->phone()->SetSim(in); }

bool SocTungstenT::SetPhoneSignal(unsigned signal) {
    if (!machine->phone() || signal > 31) return false;
    machine->phone()->SetSignal(signal);
    return true;
}

void SocTungstenT::Reset() {
    auto reset = NewMachine();
    std::memcpy(reset->sdram(), machine->sdram(), ramSize);
    reset->preserveSramFrom(*machine);
    reset->setWarmReset();
    reset->preserveRtcFrom(*machine);
    reset->setSliderOpen(machine->sliderOpen());
    reset->setSilent(machine->silent());
    reset->preservePhoneFrom(*machine, false, true);
    reset->preserveBluetoothFrom(*machine, false);
    if (fast) reset->enableFast();
    DisarmMicrophone();
    machine = std::move(reset);
    irKeyboard.Reset();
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
    if (Halted() || syscallDispatchInProgress(syscallDispatch)) return false;
    // The keyboard is only saved while it's in use, so other sessions stay as they were.
    struct {
        Omap1510& machine;
        IrKeyboard& keyboard;
        void Save(Savestate<ChunkType>& state) { machine.Save(state); if (!keyboard.Idle()) keyboard.Save(state); }
        void Save(SavestateProbe<ChunkType>& state) { machine.Save(state); if (!keyboard.Idle()) keyboard.Save(state); }
    } state{*machine, irKeyboard};
    return savestate->Save(state);
}

bool SocTungstenT::Load(size_t size, void* data) {
    if (!size) return true;
    auto restored = NewMachine();
    std::memcpy(restored->sdram(), machine->sdram(), ramSize);
    SavestateLoader<ChunkType> loader;
    IrKeyboard keyboard;
    struct {
        Omap1510& machine;
        IrKeyboard& keyboard;
        void Load(SavestateLoader<ChunkType>& state) { machine.Load(state); keyboard.Load(state); }
    } state{*restored, keyboard};
    if (!loader.Load(data, size, state)) return false;
    if (fast) restored->enableFast();
    const bool checkpoint = RestoringCheckpoint();
    restored->preservePhoneFrom(*machine, checkpoint, false);
    restored->preserveBluetoothFrom(*machine, checkpoint);
    if (checkpoint) restored->preserveSerialPeerFrom(*machine);
    else DisarmMicrophone();
    machine = std::move(restored);
    irKeyboard = keyboard;
    AttachMachine(checkpoint);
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

bool SocTungstenT::PrepareM68kSupport() {
    if (!paceSites.entry || Halted() || PowerSleeping()) return false;
    if (paceMapped) return true;
    // The PACE code as the guest sees it: the MMU maps the NOR at flashVirtualBase once Palm OS runs.
    const uint32_t first = paceSites.entry, last = paceSites.calloutSyscall + 4;
    std::vector<uint8_t> code(last - first);
    paceMapped = cpuInspectRead(cpu, first, code.data(), uint32_t(code.size())) &&
                 !std::memcmp(code.data(), Rom().data() + (first - flashVirtualBase), code.size());
    return paceMapped;
}

bool SocTungstenT::GuestRegisters(uint32_t (&registers)[16], uint32_t* cpsr) const {
    if (Halted()) return false;
    std::memcpy(registers, cpuGetRegisters(cpu), sizeof(registers));
    if (cpuIsThumb(cpu)) registers[15] |= 1;
    if (cpsr) *cpsr = cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR);
    return true;
}

bool SocTungstenT::SetGuestRegister(unsigned reg, uint32_t value) {
    if (Halted() || !guestCall || cpuIsThumb(cpu) || reg > ARM_REG_NUM_CPSR) return false;
    // The call sites and the return stop are ARM. Flags and interrupt masks go back in the same mode.
    if (reg == ARM_REG_NUM_CPSR) {
        const uint32_t current = cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR);
        if ((value & 0x3f) != (current & 0x3f)) return false;
    } else if (reg == 15 && (value & 3)) {
        return false;
    }
    cpuSetReg(cpu, reg, value);
    return true;
}

bool SocTungstenT::AccessGuest(uint32_t address, void* data, uint32_t size, bool write) {
    if (!size) return true;
    if (Halted() || !data || !guestCall ||
        !(write ? cpuInspectWritableRamRange(cpu, address, size, true) : cpuInspectRamRange(cpu, address, size)))
        return false;
    auto* bytes = static_cast<uint8_t*>(data);
    for (uint32_t i = 0; i < size;) {
        const uint32_t at = address + i;
        const uint_fast8_t width = !(at & 3) && size - i >= 4 ? 4 : !(at & 1) && size - i >= 2 ? 2 : 1;
        if (!cpuMemOpExternal(cpu, bytes + i, at, width, write)) return false;
        i += width;
    }
    return true;
}

bool SocTungstenT::ReadGuest(uint32_t address, void* data, uint32_t size) {
    return AccessGuest(address, data, size, false);
}

bool SocTungstenT::WriteGuest(uint32_t address, const void* data, uint32_t size) {
    return AccessGuest(address, const_cast<void*>(data), size, true);
}

// Runs one instruction at a time, as Exact does, until the pc is at one of the stops (before it runs) or the
// cycle count reaches end. leave runs the instruction at a stop the run starts on. A native pc break that is never
// reached keeps Fast's translated code out of the run, so no block runs past a stop; the blocks stay valid.
bool SocTungstenT::RunToStop(const uint32_t* stops, unsigned count, bool leave, uint64_t end) {
    if (!cpuSetNativePcBreak(cpu, injectedReturn, 0)) return false;
    bool found = false;
    while (!Halted() && !PowerSleeping() && machine->cycles() < end) {
        const uint32_t pc = cpuGetRegisters(cpu)[15] | (cpuIsThumb(cpu) ? 1 : 0);
        if (!leave && std::find(stops, stops + count, pc) != stops + count) {
            found = true;
            break;
        }
        leave = false;
        const uint64_t now = machine->cycles();
        if (now >= nextInput) {
            PumpInput(now);
            nextInput = now + CoreHz() / 1000;
            ServiceKeyboard();
            ServiceUsb(now);
        }
        machine->step();
    }
    cpuSetNativePcBreak(cpu, 0, 0);
    return found;
}

// Runs to the DAL's next doze and calls EvtWakeup there in its place, as an interrupt routine would, so a UI task
// waiting with no timeout gets a nilEvent. EvtWakeup returns to the doze's caller. At most half a second of guest
// time; false with nothing changed if the code differs or the guest doesn't idle.
bool SocTungstenT::WakeIdle() {
    // The doze writes IDLECT1, opens IRQs once and returns to the idle loop.
    constexpr uint32_t dozeSize = 0x60;
    const auto idle = idleSitesFor(device);
    if (!idle.doze) return false;
    const uint32_t doze = flashVirtualBase + idle.doze, idleReturn = flashVirtualBase + idle.idleReturn;
    if (guestCall || !paceMapped || Halted() || PowerSleeping() || doze - flashVirtualBase + dozeSize > Rom().size() ||
        syscallDispatchInProgress(syscallDispatch))
        return false;
    uint8_t code[dozeSize];
    if (!cpuInspectRead(cpu, doze, code, dozeSize) ||
        std::memcmp(code, Rom().data() + (doze - flashVirtualBase), dozeSize))
        return false;
    const uint64_t end = machine->cycles() + CoreHz() / 2;
    bool leave = false;
    while (RunToStop(&doze, 1, leave, end)) {
        const auto* r = cpuGetRegisters(cpu);
        // ARM, SVC mode, IRQs off, called from the idle loop.
        if ((cpuGetRegExternal(cpu, ARM_REG_NUM_CPSR) & 0xbf) != 0x93 || r[14] != idleReturn) {
            leave = true;
            continue;
        }
        // The EvtWakeup entry (an ARM branch, or the later ROMs' veneer to Thumb) from the Boot table r9 points at,
        // only while it is still the ROM's.
        uint32_t boot = 0, hook = 0, words[3]{};
        const auto entry = [&] {
            return (words[0] & 0xff000000) == 0xea000000 ||
                   (words[0] == 0xe59fc004 && words[1] == 0xe08cc00f && words[2] == 0xe12fff1c);
        };
        if (!cpuInspectRead(cpu, r[9] - 8, &boot, 4) || !cpuInspectRead(cpu, boot + 0x2e8, &hook, 4) || (hook & 3) ||
            hook < flashVirtualBase || hook - flashVirtualBase + sizeof(words) > Rom().size() ||
            !cpuInspectRead(cpu, hook, words, sizeof(words)) || !entry() ||
            std::memcmp(words, Rom().data() + (hook - flashVirtualBase), sizeof(words)))
            return false;
        cpuSetReg(cpu, 15, hook);
        return true;
    }
    return false;
}

bool SocTungstenT::RunToPaceSyscall(uint16_t trap, uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!paceMapped || !cyclesPerSecond || Halted() || PowerSleeping()) return false;
    const uint64_t end = machine->cycles() + std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * CoreHz() / cyclesPerSecond));
    bool leave = false;
    while (RunToStop(&paceSites.syscallSite, 1, leave, end)) {
        uint32_t regs[16];
        if (GuestRegisters(regs) && (regs[1] & 0xffff) == trap && !(regs[0] & 3) &&
            cpuInspectWritableRamRange(cpu, regs[0], 0x4c, true)) {
            guestCall = true;
            return true;
        }
        leave = true;
    }
    guestCall = false;
    return false;
}

bool SocTungstenT::ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!guestCall || !cyclesPerSecond || Halted()) return false;
    const uint64_t end = machine->cycles() + std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * CoreHz() / cyclesPerSecond));
    bool leave = false;
    for (;;) {
        const uint32_t stops[] = {injectedReturn, paceSites.trap0Site};
        if (!RunToStop(stops, trap0Hook ? 2 : 1, leave, end)) return false;
        if (cpuGetRegisters(cpu)[15] == injectedReturn) return true;
        // A host callback can run a nested call, which leaves the pc where it found it.
        leave = !trap0Hook();
    }
}
