#include "soc_ClieTj.h"

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdio>
#include <cstring>
#include <iostream>

#include "device_configuration.h"
#include "device_profile5.h"
#include "imx1_clie_frame.h"
#include "pace.h"
#include "pace_patch.h"
#include "syscall_dispatch.h"

namespace {
constexpr uint64_t ticksPerSecond = ZodiacInput::ticksPerSecond;
// The longest slice in guest time, CLK32 ticks, and the host time one Run call may take (soc_IMX1.cpp).
constexpr uint64_t sliceTicks = 32;
constexpr auto runHostLimit = std::chrono::milliseconds(12);

// Inputs that idle high: PA1 (charging, low) and the pulled-up columns PA20 to PA22, PB8 (stick in, low), PB9 and
// PB14 (switches), PC4 and PC5 (jog), PC6 and PC8 (external power, low), PC9 (HotSync, low), PC13 (pen, low) and
// PD9 (battery supervisor).
constexpr uint32_t chargingPinA = 1u << 1, columnPinsA = Imx1ClieBoard::columnPins;
constexpr uint32_t idlePinsB = (1u << 8) | (1u << 9) | (1u << 14);
constexpr uint32_t jogClockC = 1u << 4, jogDirectionC = 1u << 5, powerPinsC = (1u << 6) | (1u << 8), hotSyncPinC = 1u << 9,
                   penPinC = 1u << 13;
constexpr uint32_t idlePinsC = jogClockC | jogDirectionC | powerPinsC | hotSyncPinC | penPinC;
constexpr uint32_t idlePinsD = 1u << 9;

// How long the wheel stays at each quarter of a notch, in CLK32 ticks (about 6 ms). The DAL takes an edge after
// three equal readings, 200 delay units apart.
constexpr uint64_t jogQuarterTicks = 200;
constexpr size_t mostJogNotches = 16;

// Longer than the ROM takes from a reset to its look at the power key.
constexpr uint32_t hardResetHoldMs = 6000;
}  // namespace

Imx1ProbeOptions clieTjMachineOptions(Imx1I2cBus* eeprom, uint32_t ramBytes) {
    Imx1ProbeOptions o;
    o.board = Imx1Board::clieTj;
    o.bootstrapPeripherals = o.assumeMpllSettled = o.assumeSpllSettled = o.assumeI2cSingleMaster = true;
    o.i2cBus = eeprom;
    o.ramMiB = ramBytes >> 20;
    o.gpioAInputKnown = o.gpioBInputKnown = o.gpioDInputKnown = true;
    o.gpioAInput = chargingPinA | columnPinsA;
    o.gpioBInput = idlePinsB;
    o.gpioCInput = idlePinsC;
    o.gpioDInput = idlePinsD;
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
        if (control == clieTjHotSyncControl) return soc.SetPins(2, down ? 0 : hotSyncPinC, hotSyncPinC);
        const uint32_t bit = 1u << control, held = imx1MachineClieBoard(soc.machine)->keysPressed();
        return imx1MachineSetClieKeys(soc.machine, down ? held | bit : held & ~bit) == Imx1BootstrapAccess::ok;
    }
    bool releaseControls() override {
        return imx1MachineSetClieKeys(soc.machine, 0) == Imx1BootstrapAccess::ok &&
               soc.SetPins(2, hotSyncPinC | jogClockC | jogDirectionC, hotSyncPinC | jogClockC | jogDirectionC);
    }
    bool setPen(bool down, int x, int y) override {
        if (down) {
            soc.penX = x;
            soc.penY = y;
            if (imx1MachineSetClieSamples(soc.machine, clieTjSamples(x, y, soc.battery.Percent())) != Imx1BootstrapAccess::ok)
                return false;
        }
        return soc.SetPins(2, down ? 0 : penPinC, penPinC);
    }
    bool liftPen() override { return soc.SetPins(2, penPinC, penPinC); }
    bool setStick(int, int) override { return true; }
    SocClieTj& soc;
};

SocClieTj::~SocClieTj() { paceReleaseExternalMemory(static_cast<RomPace*>(this)); }

SocClieTj* SocClieTj::Create(DeviceType5 device, const uint8_t* archiveData, size_t archiveSize, std::vector<uint8_t> image,
                             std::string& error) {
    const auto* profile = deviceProfile5(device);
    if (!profile || profile->board != DeviceBoard5::imx1ClieTj || image.size() > UINT32_MAX) {
        error = "this device is not a CLIÉ TJ25";
        return nullptr;
    }
    std::unique_ptr<SocClieTj> soc(new SocClieTj(device));
    soc->archive.assign(archiveData, archiveData + archiveSize);
    soc->rom = std::move(image);
    Imx1ProbeResult failure{};
    soc->machine = imx1MachineCreate(soc->rom.data(), uint32_t(soc->rom.size()), Imx1ProbeEntry::resetAlias, false,
                                     clieTjMachineOptions(&soc->eeprom, profile->minRam), nullptr, nullptr, &failure);
    if (!soc->machine) {
        error = std::string("the i.MX1 machine could not be made: ") + imx1ProbeStopName(failure.stop);
        return nullptr;
    }
    imx1MachineSetGuestExceptions(soc->machine, true);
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
    if (RestoringCheckpoint()) return;
    input.machineChanged();
    jogNotches.clear();
    jogPhase = 0;
}

std::function<void()> SocClieTj::CapturePeripheralInput() {
    return [this, input = input, jogNotches = jogNotches, jogPhase = jogPhase, jogNext = jogNext] {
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
    SoC::Reset();
    // The EEPROM keeps its contents.
    const auto image = eeprom.image();
    const auto info = imx1MachineLoadState(machine, powerOn.data(), powerOn.size(), imx1StateExternalReset, "power-on");
    if (info.status != Imx1StateStatus::ok)
        std::cerr << "CLIÉ TJ: reset failed: " << imx1StateStatusName(info.status) << std::endl;
    eeprom.setImage(image);
    StateChanged();
    ApplyBattery();
}

void SocClieTj::HardReset() {
    Reset();
    input.jamAfterRelease(unsigned(clieTjControlFor(keyIdPower)), hardResetHoldMs);
}

// A stopped machine can't run again, so its state is not worth keeping over a session that can.
bool SocClieTj::Save() {
    if (halted) {
        std::cerr << "CLIÉ TJ: not saved, the machine has stopped" << std::endl;
        return false;
    }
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
    StateChanged();
    ApplyBattery();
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

// External power is PC6 and PC8 low (0x2c74).
// ASSUMPTION "CLIÉ TJ charge pin": PA1 low is charging; the DAL lights the charge light on it.
void SocClieTj::ApplyBattery() {
    if (halted) return;
    auto samples = imx1MachineClieBoard(machine)->currentSamples();
    samples.battery = clieTjSamples(0, 0, battery.Percent()).battery;
    samples.aux = 0xfff;
    if (imx1MachineSetClieSamples(machine, samples) != Imx1BootstrapAccess::ok ||
        !SetPins(2, battery.ExternalPower() ? 0 : powerPinsC, powerPinsC) ||
        !SetPins(0, battery.ChargeInProgress() ? 0 : chargingPinA, chargingPinA))
        std::cerr << "CLIÉ TJ: the battery could not be set" << std::endl;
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
    const uint8_t* ram = imx1MachinePeekRam(machine, board.lcdStart(), board.lcdPitchBytes() * height);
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

// A notch is PC5 set to the direction, PC4 low, PC5 swapped, then PC4 high again (0x12d7c).
void SocClieTj::PumpJog() {
    if (!input.settled() || jogNotches.empty() || input.time() < jogNext) return;
    const uint32_t direction = jogNotches.front() ? jogDirectionC : 0;
    const uint32_t pins[4] = {jogClockC | direction, direction, direction ^ jogDirectionC,
                              jogClockC | (direction ^ jogDirectionC)};
    if (!SetPins(2, pins[jogPhase], jogClockC | jogDirectionC)) return;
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
        bounds.deadline = {(now.time.ticks / sliceTicks + 1) * sliceTicks, 0, 1};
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
        if (now.time.compare(until) >= 0) break;
        if (hostTimeLimit && std::chrono::steady_clock::now() - started >= runHostLimit) break;
        if (HostInputPending()) break;
    }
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
