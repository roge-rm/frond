#include "soc_ClieTj.h"
#include "imx1_memory_stick.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <iostream>

#include "device_configuration.h"
#include "device_profile5.h"
#include "imx1_clie_frame.h"
#include "imx1_infrared_port.h"
#include "pace.h"
#include "pace_patch.h"
#include "syscall_dispatch.h"

namespace {
constexpr uint64_t ticksPerSecond = ZodiacInput::ticksPerSecond;
// The longest slice in guest time, CLK32 ticks, and the host time one Run call may take (soc_IMX1.cpp).
constexpr uint64_t sliceTicks = 32;
constexpr auto runHostLimit = std::chrono::milliseconds(12);

// Inputs that idle high on all of them: PA1 (charging, low), PB8 (stick in, low), PB9 and PB14 (switches), PC13 (pen,
// low) and PD9 (battery supervisor).
constexpr uint32_t chargingPinA = 1u << 1, stickPinB = 1u << 8, idlePinsB = stickPinB | (1u << 9) | (1u << 14), penPinC = 1u << 13,
                   idlePinsD = 1u << 9;
// The Hold slider (SonyDAL, TJ25 0xee4, TJ27 0x10d8, TJ35 0x1a00, TJ37 0x1bc4: on while PB9 is low), and the light:
// PA7 low lights it on the TJ25 and TJ35 (SonyDAL 0x1574 and 0x1dbc), the companion chip's pin 4.1 low on the TJ27 and
// TJ37 (SonyDAL 0x18bc and 0x2488). PB14 is low with headphones in (SonyDAL, TJ35 0x17d8, TJ37 0x1dd8, and their DALs
// at 0x18c24 and 0x1a73c).
constexpr uint32_t holdPinB = 1u << 9, headphonePinB = 1u << 14;
constexpr unsigned lightPinA = 7, lightPinAsic = 1;

// The TJ25 and TJ35 have the key columns on PA20 to PA22, the TJ27 and TJ37 on PC3 to PC6 with PC6's never pressed.
// PA18 is low with the lens cover open, as it always is here.
// ASSUMPTION "CLIÉ TJ27 switches": PA17, PB10, PB15 and PB20 idle high.
constexpr ClieTjWiring directWiring{1u << 9, 2, 1u << 4, 1u << 5, 2, (1u << 6) | (1u << 8), false, false, false, holdPinB};
constexpr ClieTjWiring codecWiring{1u << 9, 2, 1u << 4, 1u << 5, 2, (1u << 6) | (1u << 8), true, false, false, holdPinB};
constexpr ClieTjWiring asicWiring{1u << 7, 0, 1u << 19, 1u << 20, 3, (1u << 8) | (1u << 10), false, true, false, holdPinB};
constexpr ClieTjWiring asicCodecWiring{1u << 7, 0, 1u << 19, 1u << 20, 3, (1u << 8) | (1u << 10), true, true, true, holdPinB};

// How long the wheel stays at each quarter of a notch, in CLK32 ticks (about 6 ms). The DAL takes an edge after
// three equal readings, 200 delay units apart.
constexpr uint64_t jogQuarterTicks = 200;
constexpr size_t mostJogNotches = 16;

// Longer than the ROM takes from a reset to its look at the power key.
constexpr uint32_t hardResetHoldMs = 6000;
}  // namespace

const ClieTjWiring& clieTjWiring(DeviceType5 device) {
    switch (device) {
        case deviceTypeClieTJ27: return asicWiring;
        case deviceTypeClieTJ35: return codecWiring;
        case deviceTypeClieTJ37: return asicCodecWiring;
        default: return directWiring;
    }
}

Imx1ProbeOptions clieTjMachineOptions(DeviceType5 device, Imx1I2cBus* bus, uint32_t ramBytes) {
    const auto& wiring = clieTjWiring(device);
    Imx1ProbeOptions o;
    o.board = wiring.asic ? Imx1Board::clieTjAsic : Imx1Board::clieTj;
    o.bootstrapPeripherals = o.assumeMpllSettled = o.assumeSpllSettled = o.assumeI2cSingleMaster = true;
    // The ROM sets the same MCU PLL rate again when it restarts itself.
    o.virtualMpllRetune = true;
    o.i2cBus = bus;
    o.ramMiB = ramBytes >> 20;
    o.gpioAInputKnown = o.gpioBInputKnown = o.gpioDInputKnown = true;
    uint32_t pins[4] = {chargingPinA, idlePinsB, penPinC | wiring.hotSyncPin, idlePinsD};
    pins[wiring.jogPort] |= wiring.jogClock | wiring.jogDirection;
    pins[wiring.powerPort] |= wiring.powerPins;
    if (wiring.asic) {
        pins[0] |= 1u << 17;
        pins[1] |= (1u << 10) | (1u << 15) | (1u << 20);
        pins[2] |= Imx1ClieBoard::asicColumnPins | (1u << 6);
    } else pins[0] |= Imx1ClieBoard::columnPins;
    o.gpioAInput = pins[0];
    o.gpioBInput = pins[1];
    o.gpioCInput = pins[2];
    o.gpioDInput = pins[3];
    // Part of a saved state's identity, so it stays fixed.
    o.rtcInitialTimeKnown = true;
    o.rtcInitialTime = {1, 12, 34, 56};
    o.arm920IcacheIndexCompatibility = true;
    return o;
}

Imx1ClieBoard::Samples clieTjSamples(int x, int y, unsigned batteryPercent) {
    // The DAL keeps the top nine bits of the 12-bit answer and takes them from 512 (0xf0d4): then x = (X - 56) * 404 / 512
    // and y = (Y - 40) * 496 / 512 before a calibration. An answer of 0 means no pen.
    const auto raw = [](int base, int scale, int at) {
        return uint16_t(std::clamp(512 - base - (at * 512 + scale / 2) / scale, 1, 511) << 3);
    };
    // A quarter of the battery against the ADC's 2.5 V reference, in 12 bits. The guest warns at 3.58 V and won't
    // wake below 3.56 V on battery: 3.5 V is taken as empty, 4.1 V as full.
    const unsigned millivolts = 3500 + std::min(batteryPercent, 100u) * 6;
    const uint16_t battery = uint16_t((millivolts * 4096 + 5000) / 10000);
    return {raw(56, 404, x), raw(40, 496, y), battery, 0xfff};
}

// The machine as the input code reaches it.
struct SocClieTj::InputPort final : ZodiacInputPort {
    explicit InputPort(SocClieTj& soc) : soc(soc) {}
    bool setControl(unsigned control, bool down) override {
        if (control == clieTjHotSyncControl) return soc.SetPins(2, down ? 0 : soc.wiring.hotSyncPin, soc.wiring.hotSyncPin);
        const uint32_t bit = 1u << control, held = imx1MachineClieBoard(soc.machine)->keysPressed();
        return imx1MachineSetClieKeys(soc.machine, down ? held | bit : held & ~bit) == Imx1BootstrapAccess::ok;
    }
    bool releaseControls() override {
        return imx1MachineSetClieKeys(soc.machine, 0) == Imx1BootstrapAccess::ok &&
               soc.SetPins(2, soc.wiring.hotSyncPin, soc.wiring.hotSyncPin) &&
               soc.SetPins(soc.wiring.jogPort, soc.wiring.jogClock | soc.wiring.jogDirection,
                           soc.wiring.jogClock | soc.wiring.jogDirection);
    }
    bool setPen(bool down, int x, int y) override {
        if (down) {
            soc.penX = x;
            soc.penY = y;
            auto samples = clieTjSamples(x, y, soc.battery.Percent());
            samples.aux = soc.DockId();
            if (imx1MachineSetClieSamples(soc.machine, samples) != Imx1BootstrapAccess::ok)
                return false;
        }
        return soc.SetPins(2, down ? 0 : penPinC, penPinC);
    }
    bool liftPen() override { return soc.SetPins(2, penPinC, penPinC); }
    bool setStick(int, int) override { return true; }
    SocClieTj& soc;
};

struct SocClieTj::InfraredPort final : Imx1InfraredPort {
    explicit InfraredPort(SocClieTj& soc) : soc(soc) {}
    uint64_t Time() override { return soc.GetTime(); }

   protected:
    Imx1Machine* Machine() const override { return soc.machine; }
    bool Halted() const override { return soc.halted; }
    bool Paused() const override { return soc.serialCheckpoints; }

   private:
    SocClieTj& soc;
};

HostInfraredPort* SocClieTj::InfraredHostPort() {
    if (!infraredPort) infraredPort = std::make_unique<InfraredPort>(*this);
    return infraredPort.get();
}

// With nothing on the serial ports their request to send inputs idle high.
void SocClieTj::ApplyUartLines() {
    if (halted) return;
    if (RestoringCheckpoint()) {
        if (infraredPort) infraredPort->Rewire();
        return;
    }
    imx1MachineSetUartRts(machine, 1, false);
    imx1MachineSetUartRts(machine, 2, false);
    if (infraredPort) infraredPort->Replaced();
}

SocClieTj::~SocClieTj() {
    msCtrlrDestroy(stickSlot);
    paceReleaseExternalMemory(static_cast<RomPace*>(this));
}

SocClieTj::SocClieTj(DeviceType5 type)
    : device(type), wiring(clieTjWiring(type)), i2c(wiring.codec, wiring.asic), stick(std::make_unique<Imx1MemoryStick>()) {}

SocClieTj* SocClieTj::Create(DeviceType5 device, const uint8_t* archiveData, size_t archiveSize, std::vector<uint8_t> image,
                             std::string& error) {
    const auto* profile = deviceProfile5(device);
    if (!profile || profile->board != DeviceBoard5::imx1ClieTj || image.size() > UINT32_MAX) {
        error = "this device is not a CLIÉ TJ";
        return nullptr;
    }
    std::unique_ptr<SocClieTj> soc(new SocClieTj(device));
    soc->archive.assign(archiveData, archiveData + archiveSize);
    soc->rom = std::move(image);
    Imx1ProbeResult failure{};
    soc->machine = imx1MachineCreate(soc->rom.data(), uint32_t(soc->rom.size()), Imx1ProbeEntry::resetAlias, false,
                                     clieTjMachineOptions(device, &soc->i2c, profile->minRam), nullptr, nullptr, &failure);
    if (!soc->machine) {
        error = std::string("the i.MX1 machine could not be made: ") + imx1ProbeStopName(failure.stop);
        return nullptr;
    }
    imx1MachineSetGuestExceptions(soc->machine, true);
    soc->stick->reset();
    imx1MachineSetMemoryStick(soc->machine, soc->stick.get());
    if (soc->wiring.asic) imx1MachineSetCamera(soc->machine, &soc->camera);
    if (soc->wiring.wifi) {
        soc->wifi = std::make_unique<ClieTjWifi>();
        imx1MachineSetWifiCard(soc->machine, soc->wifi.get());
    }
    soc->pcm.machine = soc->machine;
    soc->pcm.codec = &soc->i2c;
    imx1MachineSetToneHook(soc->machine, ClieTjPcmSink::toneChange, &soc->pcm);
    if (soc->wiring.codec) {
        imx1MachineSetPcmOutput(soc->machine, ClieTjPcmSink::word, &soc->pcm);
    }
    soc->ApplyUartLines();
    // The state before the first instruction, which Reset loads again.
    if (imx1MachineSaveState(soc->machine, soc->powerOn, "power-on") != Imx1StateStatus::ok) {
        error = "the i.MX1 machine's power-on state could not be kept";
        return nullptr;
    }
    paceDiscoverZodiac(&soc->paceSites, romBase, soc->rom.data(), soc->rom.size());
    soc->syscallDispatch = initSyscallDispatch(soc.get());
    soc->displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, profile->defaultDisplay);
    soc->ramSize = profile->minRam;
    soc->ApplyBattery();
    soc->StateChanged();
    // The owner keeps it for the life of the process, like the machine inside.
    return soc.release();
}

bool SocClieTj::SetPins(unsigned port, uint32_t values, uint32_t mask) {
    uint32_t all[4]{}, masks[4]{};
    all[port] = values;
    masks[port] = mask;
    return imx1MachineReplaceGpioInputs(machine, all, masks, false) == Imx1BootstrapAccess::ok &&
           imx1MachineReplaceGpioInputs(machine, all, masks, true) == Imx1BootstrapAccess::ok;
}

void SocClieTj::StateChanged() {
    // A load or reset ends a guest call.
    EndGuestCall();
    const auto status = imx1MachineGetStatus(machine);
    halted = status.status == Imx1MachineStatus::terminal || status.status == Imx1MachineStatus::stopped;
    framePending = false;
    redraw = true;
    wasStopped = imx1MachineSystemStopped(machine);
    // A checkpoint restore has put the host side back already (CapturePeripheralInput).
    ApplyUsbCable();
    ApplyUartLines();
    if (RestoringCheckpoint()) return;
    // A USB host on the bus starts again with the new machine.
    if (usbHostHooks.replaced) usbHostHooks.replaced(usbHostHooks.context);
    pcm.restart();
    input.machineChanged();
    jogNotches.clear();
    jogPhase = 0;
}

std::function<void()> SocClieTj::CapturePeripheralInput() {
    // Holds the camera's source for as long as the checkpoint can still be restored.
    struct Fence {
        ClieTjCamera& camera;
        std::weak_ptr<int> lifetime;
        ~Fence() { if (!lifetime.expired()) camera.fence(false); }
    };
    camera.fence(true);
    const std::shared_ptr<Fence> fence(new Fence{camera, checkpointLifetime});
    return [this, fence, input = input, jogNotches = jogNotches, jogPhase = jogPhase, jogNext = jogNext] {
        this->input = input;
        this->jogNotches = jogNotches;
        this->jogPhase = jogPhase;
        this->jogNext = jogNext;
    };
}

void SocClieTj::SetClockMultiplier(uint32_t num, uint32_t den) {
    SoC::SetClockMultiplier(num, den);
    if (machine) imx1MachineSetCpuClockMultiplier(machine, ClockMultiplierNum(), ClockMultiplierDen());
}

// ASSUMPTION "CLIÉ TJ reset button": the reset hole pulls the i.MX1's RESET_IN, which keeps the SDRAM (24.6.3.1).
void SocClieTj::Reset() {
    const bool hold = HoldSwitchOn();
    SoC::Reset();
    // The EEPROM keeps its contents.
    const auto image = i2c.image();
    const auto info = imx1MachineLoadState(machine, powerOn.data(), powerOn.size(), imx1StateExternalReset, "power-on");
    if (info.status != Imx1StateStatus::ok)
        std::cerr << "CLIÉ TJ: reset failed: " << imx1StateStatusName(info.status) << std::endl;
    i2c.setImage(image);
    StateChanged();
    ApplyBattery();
    ApplyStick();
    if (hold) SetHoldSwitch(true);
    SetHeadphones(headphones);
}

// With Hold on the ROM shows its erase question and then drops the answer, so the switch is let go first.
void SocClieTj::HardReset() {
    SetHoldSwitch(false);
    Reset();
    input.jamAfterRelease(unsigned(clieTjControlFor(keyIdPower)), hardResetHoldMs);
}

// A stopped machine can't run again, so its state is not worth keeping over a session that can.
bool SocClieTj::Save() {
    if (halted) {
        std::cerr << "CLIÉ TJ: not saved, the machine has stopped" << std::endl;
        return false;
    }
    if (wifi) wifi->wireless = networkSimulation.GetMode() == NetworkSimulation::wireless;
    return imx1MachineSaveState(machine, saved, "frond") == Imx1StateStatus::ok;
}

bool SocClieTj::Load(size_t size, void* data) {
    // A machine started from the ROM has no state to load.
    if (!size || !data) return true;
    const auto info = imx1MachineLoadState(machine, static_cast<const uint8_t*>(data), size, 0, "frond");
    if (info.status != Imx1StateStatus::ok) {
        std::cerr << "CLIÉ TJ: saved state refused: " << imx1StateStatusName(info.status);
        if (info.section[0]) std::cerr << " in " << info.section;
        if (info.detail) std::cerr << " (" << info.detail << ")";
        std::cerr << std::endl;
        return false;
    }
    SoC::Reset();
    if (wifi) networkSimulation.SetMode(wifi->wireless ? "wireless" : "disabled");
    StateChanged();
    ApplyBattery();
    ApplyStick();
    SetHeadphones(headphones);
    return true;
}

void SocClieTj::ForwardClock(uint64_t seconds) {
    if (!seconds || halted) return;
    if (!imx1MachineForwardRtc(machine, seconds)) std::cerr << "CLIÉ TJ: the clock was left as saved" << std::endl;
}

bool SocClieTj::SetBattery(const BatteryPower& value) {
    battery = value;
    ApplyBattery();
    return true;
}

bool SocClieTj::HoldSwitchOn() const { return wiring.holdPinB && !(imx1MachineGpioInput(machine, 1) & wiring.holdPinB); }

bool SocClieTj::SetHoldSwitch(bool on) {
    return wiring.holdPinB && !halted && SetPins(1, on ? 0 : wiring.holdPinB, wiring.holdPinB);
}

bool SocClieTj::SetHeadphones(bool in) {
    if (!wiring.codec) return false;
    headphones = pcm.headphones = in;
    return !halted && SetPins(1, in ? 0 : headphonePinB, headphonePinB);
}

// The DAL lights the green light with PA1 high (TJ25 0x2e4c, TJ27 0x24b4) and puts it out for sleep.
bool SocClieTj::LightOn() const {
    if (!wiring.asic) return imx1MachineGpioDrivenLow(machine, 0, lightPinA);
    return !(imx1MachineClieBoard(machine)->asicPort(0) >> lightPinAsic & 1);
}

// ASSUMPTION "CLIÉ TJ charge light": the charger lights it orange itself, as the DAL leaves it off with PA1 low.
SoC::Attention SocClieTj::GuestAttention() {
    Attention a;
    if (halted) return a;
    if (battery.ChargeInProgress()) a.ledColour = ledGreen | ledRed;
    else if (LightOn()) a.ledColour = ledGreen;
    return a;
}

MemoryStickCard* SocClieTj::classicMemoryStick() { return stick->classic(); }
MemoryStickProCard* SocClieTj::memoryStickProCard() { return stick->pro(); }
bool SocClieTj::memoryStickInserted() const { return stick->inserted(); }
void SocClieTj::swapMemoryStickOnLoad(bool swap) { stick->swapOnLoad(swap); }

void SocClieTj::ApplyStick() {
    if (!halted && !SetPins(1, stick->inserted() ? 0 : stickPinB, stickPinB))
        std::cerr << "CLIÉ TJ: the Memory Stick switch could not be set" << std::endl;
}

bool SocClieTj::attachMemoryStick(std::unique_ptr<MemoryStickCard>&& card, bool inserted) {
    stick->attach(std::move(card), inserted);
    ApplyStick();
    return true;
}

bool SocClieTj::attachMemoryStickPro(MsProStore&& store, bool inserted, bool writeProtected) {
    stick->attach(std::move(store), inserted, writeProtected);
    ApplyStick();
    return true;
}

bool SocClieTj::setMemoryStickInserted(bool inserted) {
    if (!stick->setInserted(inserted)) return false;
    ApplyStick();
    return true;
}

void SocClieTj::detachMemoryStick() {
    stick->detach();
    ApplyStick();
}

// ASSUMPTION "CLIÉ TJ charge pin": PA1 low is charging: the DAL reports it so (SonyDAL 0x1bb8).
void SocClieTj::ApplyBattery() {
    if (halted) return;
    auto samples = imx1MachineClieBoard(machine)->currentSamples();
    samples.battery = clieTjSamples(0, 0, battery.Percent()).battery;
    samples.aux = DockId();
    if (imx1MachineSetClieSamples(machine, samples) != Imx1BootstrapAccess::ok ||
        !SetPins(wiring.powerPort, battery.ExternalPower() ? 0 : wiring.powerPins, wiring.powerPins) ||
        !SetPins(0, battery.ChargeInProgress() ? 0 : chargingPinA, chargingPinA))
        std::cerr << "CLIÉ TJ: the battery could not be set" << std::endl;
}

UsbDevicePort SocClieTj::GetUsbPort() {
    static const auto of = [](void* p) { return static_cast<SocClieTj*>(p)->machine; };
    static const auto usb = [](void* p) -> const Imx1UsbDevice& { return imx1MachineClieBoard(of(p))->usb; };
    static const UsbDevicePort::Operations ops{
        [](void* p) { return imx1MachineClieUsbReset(of(p)); },
        [](void* p) { imx1MachineClieUsbFrame(of(p)); return usb(p).listening(); },
        [](void* p) { return usb(p).listening(); },
        [](void* p) { return usb(p).listening(); },
        // Nothing in the ROM waits for a frame.
        [](void*) { return false; },
        [](void* p) { return usb(p).enableCount(); },
        [](void* p) { return usb(p).address(); },
        [](void*, void (*)(void*), void*) {},
        [](void* p, const uint8_t* data) { return imx1MachineClieUsbSetup(of(p), data); },
        [](void* p, const uint8_t* data, unsigned size) { return imx1MachineClieUsbOut(of(p), 0, data, size); },
        [](void* p, uint8_t* data, unsigned* size) { return imx1MachineClieUsbIn(of(p), 0, data, size, true); },
        [](void* p, uint8_t ep, const uint8_t* data, unsigned size) {
            return ep & 0x7f ? imx1MachineClieUsbOut(of(p), ep & 0x7f, data, size) : UsbPacketResult::Unsupported;
        },
        [](void* p, uint8_t ep, uint8_t* data, unsigned* size) {
            return ep & 0x7f ? imx1MachineClieUsbIn(of(p), ep & 0x7f, data, size, true) : UsbPacketResult::Unsupported;
        },
        [](void* p, uint8_t ep, unsigned* size) {
            return ep & 0x7f ? imx1MachineClieUsbIn(of(p), ep & 0x7f, nullptr, size, false) : UsbPacketResult::Unsupported;
        },
        [](void* p, uint8_t ep, unsigned size) { return !(ep & 0x7f) || usb(p).outReady(ep & 0x7f, size); }};
    return {this, ops};
}

void SocClieTj::ServiceWifi() {
    if (!wifi || networkSimulation.Frozen()) return;
    wifi->wireless = networkSimulation.GetMode() == NetworkSimulation::wireless;
    imx1MachineChangeWifiCard(machine, [this] { wifi->service(GetTime()); });
}

void SocClieTj::TickUsbHost() {
    if (!usbHostHooks.tick || UsbHostIoPaused()) return;
    // A packet the guest has ready goes out at the next chance, not at the next frame.
    if (usbHostHooks.pinsChanged && imx1MachineClieBoard(machine)->usb.packetReady()) usbHostHooks.pinsChanged(usbHostHooks.context);
    if (!usbHostHooks.wake || usbHostHooks.wake(usbHostHooks.context) <= GetTime())
        usbHostHooks.tick(usbHostHooks.context, GetTime());
}

// A host tick due counts as an event, so a waiting guest's clock runs on to the slice end.
bool SocClieTj::UsbHostEventPending() {
    if (!usbHostHooks.tick || UsbHostIoPaused()) return false;
    return !usbHostHooks.wake || usbHostHooks.wake(usbHostHooks.context) != UINT64_MAX;
}

// The reference tick a run must stop at for the host's next step.
uint64_t SocClieTj::UsbHostDue(uint64_t ticks) {
    if (!usbHostHooks.wake || UsbHostIoPaused()) return UINT64_MAX;
    const uint64_t wake = usbHostHooks.wake(usbHostHooks.context);
    if (wake == UINT64_MAX) return wake;
    return std::max(ticks + 1, uint64_t((__uint128_t(wake) * ticksPerSecond + 999999999) / 1000000000));
}

uint64_t SocClieTj::GetTime() {
    return uint64_t(__uint128_t(imx1MachineGetStatus(machine).time.ticks) * 1000000000 / ticksPerSecond);
}

bool SocClieTj::LcdEnabled() { return imx1MachineClieBoard(machine)->lcdEnabled() && !PowerSleeping(); }

uint32_t* SocClieTj::GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) {
    const auto& board = *imx1MachineClieBoard(machine);
    constexpr uint32_t width = 320, height = 320;
    if (redraw) ClearFramebufferDirty();
    if (!board.lcdEnabled() || board.lcdWidth() != width || board.lcdHeight() != height) return nullptr;
    drawn.resize(size_t(width) * height);
    const uint8_t* ram = imx1MachinePeekRam(machine, board.lcdStart(), imx1ClieFrameBytes(board));
    if (!imx1ClieRender(board, ram, drawn.data())) return nullptr;
    const bool changed = drawn != frame;
    if (changed) frame.swap(drawn);
    if (!changed && !redraw && !framePending) return nullptr;
    redraw = false;
    framePending = true;
    firstDirtyLine = 0;
    lastDirtyLine = height - 1;
    return frame.data();
}

void SocClieTj::JamKey(enum KeyId key, uint32_t durationMsec) {
    const int control = clieTjControlFor(key);
    if (control < 0 || halted) return;
    InputPort port(*this);
    input.jam(port, unsigned(control), durationMsec);
}

// A notch is the direction pin set, the clock low, the direction swapped, then the clock high again (0x12d7c).
void SocClieTj::PumpJog() {
    if (!input.settled() || jogNotches.empty() || input.time() < jogNext) return;
    const uint32_t clock = wiring.jogClock, both = clock | wiring.jogDirection;
    const uint32_t direction = jogNotches.front() ? wiring.jogDirection : 0, swapped = direction ^ wiring.jogDirection;
    const uint32_t pins[4] = {clock | direction, direction, swapped, clock | swapped};
    if (!SetPins(wiring.jogPort, pins[jogPhase], both)) return;
    jogNext = input.time() + jogQuarterTicks;
    if (++jogPhase < 4) return;
    jogPhase = 0;
    jogNotches.pop_front();
}

// Hands queued host input to the machine. An input the machine refuses just now stays queued.
void SocClieTj::PumpInput() {
    InputPort port(*this);
    input.pump(port);
    while (keyEventQueue->GetSize()) {
        const KeyEvent event = keyEventQueue->Peek();
        input.hostTime(event.hostMsec);
        if (event.key == keyIdJogUp || event.key == keyIdJogDown) {
            if (event.keyDown && jogNotches.size() < mostJogNotches) jogNotches.push_back(event.key == keyIdJogUp);
        } else if (const int control = clieTjControlFor(event.key); control >= 0) {
            if (!input.key(port, unsigned(control), event.keyDown)) break;
        }
        keyEventQueue->Pop();
    }
    while (penEventQueue->GetSize()) {
        const PenEvent event = penEventQueue->Peek();
        input.hostTime(event.hostMsec);
        if (!input.pen(port, event.penDown, event.x, event.y)) break;
        penEventQueue->Pop();
    }
    PumpJog();
}

std::string SocClieTj::StopText() const {
    if (!halted) return {};
    const auto result = imx1MachineInspect(machine).result;
    char line[240];
    std::snprintf(line, sizeof line, "%s (%s) at pc %08x, address %08x, value %08x, instruction %08x",
                  imx1ProbeStopName(result.stop), imx1BootstrapAccessName(result.peripheralStatus), result.trace.pc,
                  result.address, result.value, result.trace.instruction);
    return line;
}

// As SocIMX1's Run: slice ends come from the machine's own counts, so how busy the host is changes nothing in it.
uint64_t SocClieTj::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    // A run after a guest call lets the guest go on from the syscall site.
    if (guestCall) EndGuestCall();
    if (halted || !cyclesPerSecond) {
        keyEventQueue->Clear();
        penEventQueue->Clear();
        return maxCycles;
    }
    const auto before = imx1MachineGetStatus(machine);
    PumpInput();
    const uint64_t wanted = std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * ticksPerSecond / cyclesPerSecond));
    const Imx1ReferenceTime until{before.time.ticks + wanted, 0, 1};
    const bool fast = imx1MachineFastEngine(machine);
    const uint64_t sliceRetired = fast ? 200000 : 4000, sliceWork = fast ? 1000000 : 20000;
    Imx1MachineBounds bounds;
    const auto started = std::chrono::steady_clock::now();
    bool waiting = false;
    auto now = before;
    for (;;) {
        bounds.retired = uint32_t(sliceRetired - now.retired % sliceRetired);
        bounds.work = sliceWork - now.work % sliceWork;
        bounds.deadline = {std::min((now.time.ticks / sliceTicks + 1) * sliceTicks, UsbHostDue(now.time.ticks)), 0, 1};
        imx1MachineSetUsbHostPending(machine, UsbHostEventPending());
        const auto run = imx1MachineRunBounded(machine, bounds);
        if (run.reason == Imx1MachineYield::terminal || run.reason == Imx1MachineYield::stopped ||
            run.reason == Imx1MachineYield::invalidBounds) {
            halted = true;
            std::cerr << "CLIÉ TJ: the machine stopped: " << StopText() << ", after "
                      << imx1MachineGetStatus(machine).retired << " instructions" << std::endl;
            break;
        }
        if (run.reason == Imx1MachineYield::waiting) { waiting = true; break; }
        now = run.total;
        TickUsbHost();
        ServiceWifi();
        if (now.time.compare(until) >= 0) break;
        if (hostTimeLimit && std::chrono::steady_clock::now() - started >= runHostLimit) break;
        if (HostInputPending()) break;
    }
    pcm.catchUp();
    const uint64_t elapsed = imx1MachineGetStatus(machine).time.ticks - before.time.ticks;
    // Nothing can wake a waiting guest but input, so host time just passes.
    input.advance(waiting ? std::max(wanted, elapsed) : elapsed);
    const bool stopped = imx1MachineSystemStopped(machine);
    if (wasStopped && !stopped) ++wakes;
    wasStopped = stopped;
    if (waiting || halted) return maxCycles;
    const __uint128_t credit = __uint128_t(elapsed) * cyclesPerSecond + creditRemainder;
    creditRemainder = uint64_t(credit % ticksPerSecond);
    return uint64_t(std::min<__uint128_t>(credit / ticksPerSecond, UINT64_MAX));
}

// Runs until the pc stop or for ticks of guest time. True on the stop.
bool SocClieTj::RunToStop(uint64_t ticks) {
    if (halted) return false;
    PumpInput();
    const auto start = imx1MachineGetStatus(machine);
    auto now = start;
    Imx1MachineBounds bounds;
    const bool fast = imx1MachineFastEngine(machine);
    for (;;) {
        bounds.retired = fast ? 200000 : 4000;
        bounds.work = fast ? 1000000 : 20000;
        bounds.deadline = {(now.time.ticks / sliceTicks + 1) * sliceTicks, 0, 1};
        const auto run = imx1MachineRunBounded(machine, bounds);
        now = run.total;
        if (run.reason == Imx1MachineYield::terminal || run.reason == Imx1MachineYield::stopped ||
            run.reason == Imx1MachineYield::invalidBounds) {
            halted = true;
            std::cerr << "CLIÉ TJ: the machine stopped in a guest call: " << StopText() << std::endl;
            break;
        }
        if (run.reason == Imx1MachineYield::pcStop || run.reason == Imx1MachineYield::waiting) break;
        if (now.time.ticks - start.time.ticks >= ticks) break;
    }
    input.advance(now.time.ticks - start.time.ticks);
    return !halted && imx1MachineAtPcStop(machine);
}

void SocClieTj::EndGuestCall() {
    imx1MachineClearPcStop(machine);
    guestCall = false;
}

bool SocClieTj::RunToPaceSyscall(uint16_t trap, uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!paceSites.syscallSite || halted || !cyclesPerSecond) return false;
    const uint64_t ticks = std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * ticksPerSecond / cyclesPerSecond));
    const uint64_t start = imx1MachineGetStatus(machine).time.ticks;
    if (!imx1MachineSetPcStop(machine, paceSites.syscallSite)) return false;
    guestCall = true;
    for (;;) {
        const uint64_t before = imx1MachineGetStatus(machine).time.ticks;
        if (before - start >= ticks) break;
        if (!RunToStop(ticks - (before - start))) {
            // A wait for an interrupt ends the run early; go on while guest time moves.
            if (halted || imx1MachineGetStatus(machine).time.ticks == before) break;
            continue;
        }
        uint32_t registers[16];
        if (GuestRegisters(registers) && (registers[1] & 0xffff) == trap) return true;
        imx1MachineLeavePcStop(machine);
    }
    EndGuestCall();
    return false;
}

bool SocClieTj::ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!guestCall || halted || !cyclesPerSecond) return false;
    const uint64_t ticks = std::max<uint64_t>(1, uint64_t(__uint128_t(maxCycles) * ticksPerSecond / cyclesPerSecond));
    const uint64_t start = imx1MachineGetStatus(machine).time.ticks;
    bool returned = false;
    for (;;) {
        // A hook may make injected calls of its own, which set the stops for themselves.
        const uint32_t stops[] = {RomPace::injectedReturn, paceSites.trap0Site};
        if (!imx1MachineSetPcStops(machine, stops, trap0Hook ? 2 : 1)) break;
        const uint64_t before = imx1MachineGetStatus(machine).time.ticks;
        if (before - start >= ticks) break;
        if (!RunToStop(ticks - (before - start))) {
            if (halted || imx1MachineGetStatus(machine).time.ticks == before) break;
            continue;
        }
        uint32_t registers[16];
        if (!GuestRegisters(registers)) break;
        if (registers[15] == RomPace::injectedReturn) {
            returned = true;
            break;
        }
        if (!trap0Hook()) imx1MachineLeavePcStop(machine);
    }
    // The caller puts the registers back on the syscall site, where the machine stops again.
    if (!halted) imx1MachineSetPcStop(machine, paceSites.syscallSite);
    return returned;
}
