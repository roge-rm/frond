#include "audio_queue.h"
#include "net/WifiRouter.h"
#include "net/DesktopLink.h"
#include "sync/ActiveSync.h"
#include "pxa_PWM.h"
#include "soc_Ipaq210.h"

#include "CPU.h"
#include "Bcm2045.h"
#include "LibertasSdio.h"
#include "MMU.h"
#include "arm_tools.h"
#include "RAM.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "pxa_LCD.h"
#include "pxa_MMC.h"
#include "pxa_RTC.h"
#include "pxa_SSP.h"
#include "pxa_TIMR.h"
#include "pxa_UART.h"
#include "pxa270_KPC.h"
#include "pxa270_OHCI.h"
#include "savestate/savestateAll.h"
#include "system_state.h"
#include "vSD.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
constexpr uint32_t timerHz = 3250000;
constexpr uint64_t timerUnit = uint64_t{1} << 32;
constexpr uint32_t frameHz = 64 * 3 * 60;
constexpr uint32_t uartHz = 102400;
// Longest batch in ticks while the CPU runs, about 10 us: a UART or the codec turned on inside one starts at its end.
constexpr uint32_t runTicks = 32;
// sdhc_navajo.dll reads card detect on GPIO15, low when a card is in, and the lock switch on GPIO102,
// high when locked.
constexpr unsigned sdDetect = 15, sdLocked = 102;
// The Navajo MMC2 driver enables the radio on GPIO4/99 and releases reset on GPIO103.
constexpr unsigned wifiEnable = 4, wifiPower = 99, wifiResetN = 103;
// bt_pwrmgr.dll enables the radio on GPIO53/71/124 and pulses active-low reset on GPIO114.
constexpr unsigned bluetoothEnable[] = {53, 71, 124}, bluetoothResetN = 114;
// ohci2.dll selects port 2 when the dock detects a host cable.
constexpr unsigned usbDockDetect = 9, usbDockEnable = 8, usbDockPower = 10, usbDockClock = 2;
// Windows Mobile takes up to 2.1 s to shut its USB driver down after the cable comes out. A cable that goes
// back in before that is missed until the next plug-in.
constexpr uint64_t usbDisconnectNs = 3000000000;
constexpr uint32_t rtcRegister = 0x40900000;
constexpr uint32_t initialRtc = 1201219200; // eboot build date, UTC
// Stock PXA keypad wiring, in row order. Power is wired to the PMIC.
constexpr std::array<KeyId, 12> matrixKeys{
    keyInvalid, keyInvalid, keyIdVoice,
    keyIdHard3, keyIdHard4, keyIdLeft,
    keyIdHard1, keyIdUp, keyIdRight,
    keyIdHard2, keyIdDown, keyIdSelect,
};

void debugByte(uint_fast16_t value, void*) {
    if (value <= UINT8_MAX) std::fputc(value, stderr);
}

}

SocIpaq210* SocIpaq210::Create(uint8_t* flash, size_t size, std::string& error) {
    using namespace ipaq210Boot;
    auto machine = std::unique_ptr<SocIpaq210>(new SocIpaq210());
    auto& self = *machine;
    self.ramBase = ddrBase;
    self.ramSize = ddrSize;
    self.displayConfiguration = deviceConfigurationDisplayConfigForDevice(deviceTypeIpaq210, DisplayMode::mode_480x640);
    auto& memory = self.bufferMemory;
    if (!memoryBufferAllocate(&memory, ddrSize) ||
        !memoryBufferAllocate(&self.palette, MEMORY_BUFFER_GRANULARITY)) {
        error = "could not allocate iPAQ 210 memory";
        return nullptr;
    }
    std::memset(memory.buffer, 0, memory.size);
    // WinCE's tables map the DDR at its 0xBC000000 alias, so that copy is primary RAM: the host TLB, the JIT's page
    // table and its page table walk checks take primary RAM only.
    self.ram = ramInit(self.mem, &self, ddrBase, ddrSize, &memory, false);
    self.bootAlias = ramInit(self.mem, &self, ddrBootAlias, ddrSize, &memory, false);
    self.executionAlias = ramInit(self.mem, &self, ddrAlias, ddrSize, &memory, true);
    if (!self.ram || !self.bootAlias || !self.executionAlias) {
        error = "could not map iPAQ 210 memory";
        return nullptr;
    }
    ramSetNoFramebuffer(self.bootAlias);
    ramSetNoFramebuffer(self.executionAlias);
    self.cpu = SocPxa3xx::CreateCpu(self.mem, entry, self.patchDispatch, self.pacePatch, self.systemState);
    self.board = std::make_unique<SocPxa3xx>();
    const char* skip = std::getenv("FROND_POLL_SKIP");
    self.skipIdle = !skip || std::strcmp(skip, "0") != 0;
    if (!self.board->Init(self.mem, self.cpu, &self, {Schedule, &self}, flash, size, &self.palette) ||
        !self.pmic.Attach(self.board->PowerI2c()) ||
        !MapBoard(self.mem, *self.board, self.quickLogic)) {
        error = "could not initialise the iPAQ 210 board";
        return nullptr;
    }
    // FROND_BOARD_BATCH=0 keeps Fast on single ticks, to compare the two.
    const char* batch = std::getenv("FROND_BOARD_BATCH");
    self.batching = cpuJitOn(self.cpu) && (!batch || std::strcmp(batch, "0") != 0);
    if (self.batching)
        pxaTimrEnableBatching(self.board->Timer(), [](void* context) {
            const auto& soc = *static_cast<SocIpaq210*>(context);
            return uint32_t((soc.timerPhase + cpuCyclesInProgress(soc.cpu) * soc.batchPhase) >> 32);
        }, [](void* context) {
            cpuSetSlowPath(static_cast<SocIpaq210*>(context)->cpu, SLOW_PATH_REASON_RESCHEDULE);
        }, &self);
    // FROND_DELAY_SKIP=0 runs the drivers' waits on OSCR in full.
    const char* delay = std::getenv("FROND_DELAY_SKIP");
    if (self.batching && (!delay || std::strcmp(delay, "0") != 0))
        cpuSetDelayCounter(self.cpu, 0x40a00010, [](void* context, uint32_t ticks) {
            const auto& soc = *static_cast<SocIpaq210*>(context);
            const uint64_t phase = uint32_t(soc.timerPhase + cpuCyclesInProgress(soc.cpu) * soc.batchPhase);
            return ((uint64_t(std::min(ticks, 1u << 24)) << 32) - phase + soc.batchPhase - 1) / soc.batchPhase;
        }, &self);
    // FROND_SPIN_SKIP=0 runs programs' idle loops in full.
    const char* spin = std::getenv("FROND_SPIN_SKIP");
    if (self.batching && (!spin || std::strcmp(spin, "0") != 0)) cpuSetSpinSkip(self.cpu, true);
    // FROND_BLIT_HLE=0 leaves the display driver's software blits to the guest's code.
    const char* blit = std::getenv("FROND_BLIT_HLE");
    if (self.batching && (!blit || std::strcmp(blit, "0") != 0)) cpuSetBlitHle(self.cpu, true);
    self.nand = self.board->FlashController().Flash();
    self.touch.Attach(*self.board);
    self.gauge.Attach(*self.board);
    self.board->Registers().AttachResume(Resume, &self);
    pxaRtcSetWakeCallback(self.board->Rtc(), Alarm, &self);
    self.ApplyInputs(false);
    self.board->Registers().SetGpioInput(sdDetect, true);
    self.board->Registers().AttachGpioLevels(GpioLevels, &self);
    self.wifi = std::make_unique<LibertasSdio>(self.networkSimulation);
    self.bluetooth = std::make_unique<Bcm2045>();
    self.bluetooth->Attach(self.board->Uart(0));
    self.card = vsdInit(sdCardRead, sdCardWrite, 0);
    if (!self.card) {
        error = "could not initialise the iPAQ 210 SD slot";
        return nullptr;
    }
    if (std::getenv("FROND_IPAQ210_UART"))
        for (unsigned i = 1; i < 3; ++i)
            pxaUartSetFuncs(self.board->Uart(i), nullptr, debugByte, nullptr, nullptr, nullptr);
    pxaRtcUseGuestClock(self.board->Rtc(), GuestSeconds, &self);
    uint32_t time = initialRtc;
    if (!memAccess<4, true>(self.mem, rtcRegister, &time) ||
        !self.powerOnState->Save(self) ||
        (flash && !LoadBootImages(self.mem, self.nand))) {
        error = "could not set up the iPAQ 210 boot loader";
        return nullptr;
    }
    cpuSetAbortLogLimit(self.cpu, true);
    return machine.release();
}

SocIpaq210::~SocIpaq210() {
    touch.SetInput(nullptr);
    board.reset();
    if (cpu) cpuArm920Destroy(cpu);
    destroyPatchDispatch(patchDispatch);
    std::free(pacePatch);
    std::free(systemState);
    std::free(card);
    std::free(ram);
    std::free(bootAlias);
    std::free(executionAlias);
    std::free(mem);
    memoryBufferRelease(&palette);
}

void SocIpaq210::Schedule(void* context, uint32_t task) {
    auto& self = *static_cast<SocIpaq210*>(context);
    if (task == RESCHEDULE_TASK_DMA) self.dmaPending = true;
    else if (task == RESCHEDULE_TASK_SSP) self.sspPending = true;
    else if (task == RESCHEDULE_TASK_NAND) self.nandStarted = true;
    else if (task == RESCHEDULE_TASK_GRAPHICS) self.graphicsStarted = true;
    else return;
    cpuSetSlowPath(self.cpu, SLOW_PATH_REASON_RESCHEDULE);
}

uint32_t SocIpaq210::GpioLevels(void* context, unsigned bank, uint32_t levels, uint32_t outputs) {
    const auto& self = *static_cast<SocIpaq210*>(context);
    if (bank != 3 || self.ticks >= self.cleanBootKeysUntil) return levels;
    // Eboot scans the clean-boot chord with the keypad muxed to GPIO.
    if (outputs & (1u << (121 - 96))) levels |= (1u << (116 - 96)) | (1u << (118 - 96));
    if (outputs & (1u << (123 - 96))) levels |= 1u << (115 - 96);
    return levels;
}

uint32_t SocIpaq210::GuestSeconds(void* context) {
    return static_cast<SocIpaq210*>(context)->ticks / timerHz;
}

uint64_t SocIpaq210::CoreHz() const { return board->Registers().CoreClockHz(); }

bool SocIpaq210::GuestToolsStopForGdb() const { return !ArmTools::supported(cpu); }

ArmTools* SocIpaq210::MakeArmTools() {
    if (!ArmTools::supported(cpu)) return nullptr;
    return new ArmTools(cpu, {this, "ipaq-210", "pxa310",
        [](void* context) { return static_cast<SocIpaq210*>(context)->clocks; },
        [](void* context, uint32_t clocks) {
            const auto& soc = *static_cast<SocIpaq210*>(context);
            const __uint128_t units = __uint128_t(soc.ticks) * timerUnit + soc.timerPhase + __uint128_t(clocks) * soc.batchPhase;
            return uint64_t(units * 1000000000 / (uint64_t(timerHz) * timerUnit));
        },
        [](void* context) {
            const auto& soc = *static_cast<SocIpaq210*>(context);
            return soc.runningHz ? soc.runningHz : soc.CoreHz();
        },
        true, 0x80000000});
}

uint64_t SocIpaq210::GetTime() {
    return uint64_t((__uint128_t(ticks) * timerUnit + timerPhase) * 1000000000 / (uint64_t(timerHz) * timerUnit));
}

uint64_t SocIpaq210::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!maxCycles || !cyclesPerSecond) return 0;
    const auto startClock = CoreHz();
    const bool follow = FollowsCoreClock() && cyclesPerSecond >= startClock;
    __uint128_t consumed = 0;
    uint64_t previousRate = 0, phasePerCycle = 0, unitsPerCycle = 0;
    const __uint128_t limit = __uint128_t(maxCycles) << 32;
    // The host may have written RAM since the last call.
    cpuSpinRecheck(cpu);
    while (consumed < limit) {
        PumpInput();
        const auto rate = follow ? FollowHz() : cyclesPerSecond;
        if (!rate) break;
        if (rate != previousRate) {
            previousRate = rate;
            phasePerCycle = (uint64_t(timerHz) << 32) / rate;
            unitsPerCycle = uint64_t((__uint128_t(cyclesPerSecond) << 32) / rate);
            if (!phasePerCycle || !unitsPerCycle) break;
            runningHz = rate;
        }
        const auto remainingUnits = limit - consumed + unitsPerCycle - 1;
        const uint64_t remaining = unitsPerCycle == timerUnit ? uint64_t(remainingUnits >> 32)
                                                            : uint64_t(remainingUnits / unitsPerCycle);
        const bool asleep = PowerSleeping();
        batchPhase = phasePerCycle;
        const uint32_t stepsDue = asleep ? 0 : board->PeripheralStepsToDue();
        if (!stepsDue) stepPhase = 0;
        const uint32_t due = stepsDue * clocksPerStep - stepPhase;
        const bool spinning = !asleep && cpuSpinSkipping(cpu);
        const uint32_t batch = batching && !due ? TicksToEvent(asleep, spinning) : 1;
        const uint64_t timerLimit = (batch * timerUnit - timerPhase + phasePerCycle - 1) / phasePerCycle;
        uint32_t budget = std::min<uint64_t>({remaining, timerLimit, UINT32_MAX});
        if (due) budget = std::min(budget, due);
        const uint32_t idle = asleep ? budget : board->IdleCycles(budget, skipIdle, batching);
        if (__builtin_expect(armTools != nullptr, 0)) armTools->before();
        uint32_t executed = 0;
        if (!idle && spinning) cpuSpinPass(cpu, executed = budget);
        else if (!idle) executed = cpuCycleAnyKind(cpu, !batching && board->PeripheralStepPending() ? 1 : budget);
        const uint32_t elapsed = idle ? idle : executed;
        if (!elapsed) break;
        runInstructions += executed;
        consumed += uint64_t(elapsed) * unitsPerCycle;
        const uint64_t written = board->DmaMemoryWrites();
        uint32_t steps = 1;
        if (due) {
            steps = (elapsed + stepPhase) / clocksPerStep;
            stepPhase = (elapsed + stepPhase) % clocksPerStep;
        }
        Advance(elapsed, phasePerCycle, steps, asleep);
        if (__builtin_expect(armTools != nullptr, 0))
            armTools->after(elapsed, asleep          ? ArmTools::Wait::sleep
                                     : idle          ? ArmTools::Wait::idle
                                     : spinning      ? ArmTools::Wait::idleLoop
                                                     : ArmTools::Wait::none);
        if (board->DmaMemoryWrites() != written) cpuSpinRecheck(cpu);
        if (HostInputPending()) break;
    }
    return std::min<uint64_t>(maxCycles, uint64_t((consumed + timerUnit - 1) >> 32));
}

// OS timer ticks until the board next has something to do. Each kind of event then comes at the same tick as in
// single ticks.
uint32_t SocIpaq210::TicksToEvent(bool asleep, bool spinning) {
    // Input is read every millisecond, so nothing is further off than that.
    uint32_t next = asleep || spinning || board->Registers().CoreIdle() ? timerHz / 1000 : runTicks;
    const auto at = [this, &next](uint64_t tick) {
        next = tick > ticks ? std::min<uint64_t>(next, tick - ticks) : 1;
    };
    const auto phase = [&next](uint32_t value, uint32_t rate) {
        next = value < timerHz ? std::min(next, (timerHz - value + rate - 1) / rate) : 1;
    };
    at(nextInput);
    at((ticks / timerHz + 1) * timerHz);
    phase(framePhase, frameHz);
    if (!usbCheckpoints) {
        if (!asleep || !usb) at(usbHostAt);
        at(usbDockPollAt);
    }
    if (asleep) return next;
    if (cfRouter) {
        const uint64_t now = GetTime();
        at(cfPollAt > now ? ticks + std::max<uint64_t>(1, (cfPollAt - now) * timerHz / 1000000000) : ticks);
    }
    at(wifiPollAt);
    if (!usbCheckpoints) at(bluetoothPollAt);
    for (unsigned i = 0; i < 3; ++i)
        if (pxaUartRunning(board->Uart(i))) {
            phase(uartPhase, uartHz);
            break;
        }
    return pxaTimrNextBatch(board->Timer(), touch.TicksToSample(timerHz, next), true);
}

void SocIpaq210::Advance(uint64_t elapsed, uint64_t phasePerCycle, uint32_t steps, bool wasAsleep) {
    clocks += elapsed;
    const bool asleep = PowerSleeping();
    if (sleepingAudio != asleep) {
        sleepingAudio = asleep;
        touch.FenceInput(externalAudioFence || asleep);
        if (asleep && audioQueue) audioQueueClear(audioQueue);
    }
    if (!asleep) board->TickNand(nandStarted ? 1 : steps);
    if (!asleep && dmaPending) dmaPending = board->TickDma(steps);
    if (!asleep) board->TickGraphics(graphicsStarted ? 1 : steps);
    nandStarted = graphicsStarted = false;
    if (!asleep && sspPending) {
        sspPending = false;
        for (unsigned i = 0; i < 4; ++i) {
            pxaSspPeriodic(board->Ssp(i));
            sspPending |= pxaSspTaskRequired(board->Ssp(i));
        }
    }
    const uint64_t total = timerPhase + elapsed * phasePerCycle;
    const uint32_t added = total >> 32;
    timerPhase = total & (timerUnit - 1);
    if (!added) return;
    const uint64_t seconds = ticks / timerHz;
    ticks += added;
    if (ticks / timerHz != seconds) pxaRtcTick(board->Rtc());
    // The Mini-LCD keeps counting frames in D1 and D2 and can wake the core; D3 and S3 power it off.
    framePhase += added * frameHz;
    const bool frame = framePhase >= timerHz;
    if (frame) framePhase -= timerHz;
    if (usbHostAt <= ticks && !usbCheckpoints && (!asleep || !usb)) TickUsbHost();
    if (ticks >= usbDockPollAt && !usbCheckpoints) ServiceUsbDock(asleep);
    if (asleep) {
        if (frame && !board->Registers().DeepSleeping()) board->Registers().TickMiniLcd();
        // OSCR0 counts the 13 MHz oscillator, which stops in every standby mode. The 32 kHz channels
        // (OSCR4-11) aren't modelled; the OAL only uses OSCR0. A batch counted up to the write that stopped it.
        if (batching && !wasAsleep) pxaTimrTick(board->Timer(), added);
        return;
    }
    if (cfRouter) PollCfNetwork();
    if (ticks >= wifiPollAt) PollWifi();
    if (!usbCheckpoints && ticks >= bluetoothPollAt) {
        bluetoothPollAt = ticks + timerHz / 1000;
        bluetooth->Poll(BluetoothPowered(), GetTime());
    }
    pxaTimrTick(board->Timer(), added);
    AudioQueue* const sound = pcmEnabled && !pcmSuspended && !externalAudioFence ? audioQueue : nullptr;
    // A batch ends at the codec's next sample, so output due before that still plays the last one.
    if (batching && added > 1) touch.Advance(added - 1, timerHz, sound);
    touch.Advance(batching ? 1 : added, timerHz, sound);
    uartPhase += added * uartHz;
    if (uartPhase >= timerHz) {
        uartPhase %= timerHz;
        for (unsigned i = 0; i < 3; ++i) pxaUartProcess(board->Uart(i));
    }
    if (frame) {
        pxaLcdSetFramebufferDirty(board->Lcd());
        pxaLcdSetBrightness(board->Lcd(), BacklightLevel());
        board->TickLcd();
        board->Registers().TickMiniLcd();
    }
}

void SocIpaq210::DumpMMU() { mmuDump(cpuGetMMU(cpu)); }

void SocIpaq210::PumpInput() {
    uint64_t now = ticks;
    if (now < nextInput) return;
    nextInput = now + timerHz / 1000;
    while (keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        if (event.key == keyIdPower && !event.keyDown && powerKey && now < powerReleaseAt) break;
        if (event.key != keyIdPower && event.key != keyInvalid) {
            const auto cell = std::find(matrixKeys.begin(), matrixKeys.end(), event.key);
            if (cell != matrixKeys.end()) {
                const size_t index = cell - matrixKeys.begin();
                if (!event.keyDown && now < matrixReleaseAt[index]) break;
                if (event.keyDown) matrixReleaseAt[index] = now + timerHz / 20;
                pxaKpcMatrixKeyChange(board->Keypad(), index / 3, index % 3, event.keyDown);
            }
        }
        keyEventQueue->Pop();
        if (event.key != keyIdPower || event.keyDown == powerKey) continue;
        powerKey = event.keyDown;
        if (powerKey) powerReleaseAt = now + timerHz / 10;
        ApplyInputs(true);
        board->Registers().SetExternalWakeInput(powerKey);
    }
    if (!penEventQueue->GetSize() || (!penEventQueue->Peek().penDown && now < penReleaseAt)) return;
    const auto pen = penEventQueue->Pop();
    touch.SetPen(pen.penDown ? pen.x : 0, pen.penDown ? pen.y : 0, pen.penDown);
    if (pen.penDown && !penDown) penReleaseAt = now + timerHz / 20;
    penDown = pen.penDown;
}

bool SocIpaq210::PowerSleeping() const { return board->Registers().Sleeping(); }

void SocIpaq210::Alarm(void* context) {
    auto& registers = static_cast<SocIpaq210*>(context)->board->Registers();
    registers.SetSystemWake(1u << 31);
    registers.SetApplicationWake(1u << 31);
}

void SocIpaq210::Resume(void* context, bool deep) {
    auto& self = *static_cast<SocIpaq210*>(context);
    ++self.powerWakes;
    if (deep) {
        cpuReset(self.cpu, ipaq210Boot::entry);
        cpuWakeup(self.cpu);
    }
}

void SocIpaq210::ApplyInputs(bool reportEdges) {
    auto& registers = board->Registers();
    const bool ac = battery.ExternalPower();
    pmic.SetInputs(ac, usb, powerKey, reportEdges);
    quickLogic.usb.SetVbus(usb);
    gauge.SetPower(battery, usb);
    touch.SetHeadphones(headphones);
    // Adapter detect is active low, QuickLogic VBUS is active high.
    const bool external = ac || usb;
    registers.SetGpioInput(91, !external);
    registers.SetGpioInput(105, external && battery.Percent() == 100);
    registers.SetGpioInput(106, external && battery.Percent() < 100);
    registers.SetGpioInput(18, usb);
    registers.SetGpioInput(usbDockDetect, !board->UsbHost()->Attached());
}

bool SocIpaq210::SetBattery(const BatteryPower& value) {
    const bool inserted = !battery.ExternalPower() && value.ExternalPower();
    battery = value;
    ApplyInputs(true);
    if (inserted) {
        board->Registers().SetSystemWake(1u);
        board->Registers().SetApplicationWake(1u);
    }
    return true;
}

void SocIpaq210::SetUsbHostHooks(const UsbHostHooks* hooks) {
    usbHostHooks = hooks ? *hooks : UsbHostHooks{};
    usbHostAt = usbHostHooks.tick ? 0 : UINT64_MAX;
}

void SocIpaq210::TickUsbHost() {
    if (!usbHostHooks.tick) {
        usbHostAt = UINT64_MAX;
        return;
    }
    const uint64_t now = GetTime();
    if (usbHostHooks.wake(usbHostHooks.context) <= now) {
        usbHostHooks.tick(usbHostHooks.context, now);
        cpuSpinRecheck(cpu);  // the controller writes its frame number and transfers to RAM
    }
    const uint64_t next = usbHostHooks.wake(usbHostHooks.context);
    usbHostAt = next == UINT64_MAX ? next : uint64_t((__uint128_t(next) * timerHz + 999999999) / 1000000000);
}

bool SocIpaq210::SetUsbDock(const std::string& device) {
    if (usbCheckpoints) return false;
    auto& host = *board->UsbHost();
    using Accessory = Pxa270Ohci::Accessory;
    if (device == "off") host.Eject();
    else if (device == "keyboard") { if (!host.AttachAccessory(Accessory::keyboard)) return false; }
    else if (device == "mouse") { if (!host.AttachAccessory(Accessory::mouse)) return false; }
    else if (device == "printer") { if (!host.AttachAccessory(Accessory::printer)) return false; }
    else if (!host.OpenDrive(device)) return false;
    board->Registers().SetGpioInput(usbDockDetect, !host.Attached());
    ServiceUsbDock(PowerSleeping());
    return true;
}

std::string SocIpaq210::UsbDockState() const { return board->UsbHost()->Diagnostics(); }

PxaUart* SocIpaq210::DebugUart(bool standard) const {
    auto* port = board->Uart(standard ? 2 : 1);
    pxaUartEnableHostEndpoint(port);
    return port;
}

void SocIpaq210::ServiceUsbDock(bool asleep) {
    auto& host = *board->UsbHost();
    const auto& registers = board->Registers();
    const auto now = GetTime();
    host.SetBus(!asleep && registers.ClockEnabled(usbDockClock),
                registers.GpioOutput(usbDockEnable) && registers.GpioOutput(usbDockPower), now);
    if (host.Wake() <= now) {
        host.Tick(now);
        cpuSpinRecheck(cpu);
    }
    usbDockPollAt = ticks + timerHz / 1000;
}

void SocIpaq210::ReplaceUsbHost() {
    if (!networkSimulation.Frozen()) StopActiveSync();
    // A state can be from just after the cable came out.
    usbPlugReadyAt = GetTime() + usbDisconnectNs;
    if (usbHostHooks.replaced) usbHostHooks.replaced(usbHostHooks.context);
    usbHostAt = usbHostHooks.tick ? 0 : UINT64_MAX;
}

std::shared_ptr<frondSync::ActiveSyncSession> SocIpaq210::StartActiveSync(bool listApplications) {
    StopActiveSync();
    activeSync = std::make_shared<frondSync::ActiveSyncSession>(false, listApplications);
    activeSync->Start();
    return activeSync;
}

// Windows Mobile gives up on a connection by its own timers, and misses a cable when it is slow to see it go.
uint64_t SocIpaq210::MinimumHz() {
    return (activeSync && activeSync->Busy()) || GetTime() < usbPlugReadyAt ? CoreHz() : 0;
}

bool SocIpaq210::ActiveSyncRunning() const { return activeSync && activeSync->Running(); }

void SocIpaq210::StopActiveSync() {
    usbDesktop.reset();
    activeSync.reset();
}

void SocIpaq210::UsbEthernetOut(const uint8_t* frame, size_t size, uint64_t now) {
    if (usbDesktop && !networkSimulation.Frozen()) usbDesktop->Input(frame, size, now);
}

void SocIpaq210::UsbEthernetPoll(uint64_t now, const uint8_t* mac, uint32_t link) {
    if (networkSimulation.Frozen()) return;
    if (!usbDesktop || link != usbDesktopLink) {
        usbDesktop = std::make_unique<frondNet::DesktopLink>(
            mac, frondNet::DesktopLink::connectPort, activeSync);
        usbDesktopLink = link;
    }
    usbDesktop->Poll(now);
}

bool SocIpaq210::UsbEthernetIn(std::vector<uint8_t>& frame) {
    return usbDesktop && !networkSimulation.Frozen() && usbDesktop->Receive(frame);
}

void SocIpaq210::SetUsbCable(bool attached) {
    if (!attached) StopActiveSync();
    ReplugUsbCable(attached);
}

void SocIpaq210::ReplugUsbCable(bool attached) {
    if (usb == attached) return;
    usb = attached;
    if (!attached) usbPlugReadyAt = GetTime() + usbDisconnectNs;
    ApplyInputs(true);
    if (attached) {
        board->Registers().SetSystemWake(1u);
        board->Registers().SetApplicationWake(1u);
    }
}

bool SocIpaq210::SetHeadphones(bool in) {
    headphones = in;
    touch.SetHeadphones(in);
    return true;
}

uint8_t SocIpaq210::BacklightLevel() const {
    if (PowerSleeping()) return 0;
    const auto pwm = pxaPwmRegisters(board->Pwm(2));
    if (!pwm.period) return 255;  // Eboot draws before the backlight driver sets PWM.
    if (!board->Registers().ClockEnabled(33)) return 0;
    if (pwm.duty & 0x400) return 255;
    return std::min(255u, 255u * (pwm.duty & 0x3ff) / ((pwm.period & 0x3ff) + 1));
}

bool SocIpaq210::LcdEnabled() { return !PowerSleeping() && pxaLcdIsEnabled(board->Lcd()); }

SoC::Attention SocIpaq210::GuestAttention() {
    const auto& registers = board->Registers();
    Attention indication;
    if (registers.GpioOutput(5)) indication.ledColour = ledGreen;
    else if (battery.ExternalPower() || usb)
        indication.ledColour = battery.Percent() < 100 ? Attention::amber : ledGreen;
    // The second NLed output has its own lamp.
    indication.led = registers.GpioOutput(3);
    return indication;
}

AudioInputDemand SocIpaq210::MicrophoneDemand() {
    auto demand = touch.InputDemand();
    demand.active &= !PowerSleeping() && board->Registers().ClockEnabled(24);
    return demand;
}

void SocIpaq210::SetMicrophoneSource(const AudioInputSource* source) { touch.SetInput(source); }

void SocIpaq210::SetAudioOutputFenced(bool fence) {
    externalAudioFence = fence;
    touch.FenceInput(fence || PowerSleeping());
    if (fence && audioQueue) audioQueueClear(audioQueue);
}

void SocIpaq210::OnSetAudioQueue(AudioQueue*) { OnSetPcmSuspended(); }
void SocIpaq210::OnSetPcmOutputEnabled() { OnSetPcmSuspended(); }
void SocIpaq210::OnSetPcmSuspended() {
    if (audioQueue && (!pcmEnabled || pcmSuspended)) audioQueueClear(audioQueue);
}

uint32_t* SocIpaq210::GetPendingFrame(uint32_t& first, uint32_t& last) {
    first = 0;
    last = 639;
    return pxaLcdGetPendingFrame(board->Lcd());
}

void SocIpaq210::ResetPendingFrame() { pxaLcdResetPendingFrame(board->Lcd()); }

void SocIpaq210::OnSetFramebufferDirty() { pxaLcdSetFramebufferDirty(board->Lcd()); }

void SocIpaq210::OnSdInsert() {
    const size_t sectors = sdCardSectorCount();
    if (!sectors || sectors > UINT32_MAX) return;
    vsdReset(card, uint32_t(sectors));
    vsdSetWriteProtect(card, sdProtected);
    pxaMmcInsert(board->Mmc(0), card);
    board->Registers().SetGpioInput(sdLocked, sdProtected);
    board->Registers().SetGpioInput(sdDetect, false);
    cardInserted = true;
}

void SocIpaq210::OnSdEject() {
    pxaMmcInsert(board->Mmc(0), nullptr);
    board->Registers().SetGpioInput(sdDetect, true);
    board->Registers().SetGpioInput(sdLocked, false);
    vsdReset(card, 0);
    cardInserted = false;
}

void SocIpaq210::SetSdWriteProtect(bool on) {
    sdProtected = on;
    vsdSetWriteProtect(card, on);
    if (cardInserted) board->Registers().SetGpioInput(sdLocked, on);
}

std::optional<bool> SocIpaq210::SdRemovalHandled() {
    return pxaMmcClockStoppedSinceRemoval(board->Mmc(0));
}

CfAta::Bus SocIpaq210::CompactFlashBus() {
    return {uint32_t(sdCardStore(1).sectorCount()), !cfProtected, true, this,
            [](void* context, uint32_t sector, uint8_t* data) {
                return static_cast<SocIpaq210*>(context)->CompactFlashInserted() && sdCardStore1Read(sector, data);
            },
            [](void* context, uint32_t sector, const uint8_t* data) {
                return static_cast<SocIpaq210*>(context)->CompactFlashInserted() && sdCardStore1Write(sector, data);
            },
            [](void* context) {
                return static_cast<SocIpaq210*>(context)->CompactFlashInserted() && sdCardStore(1).commit();
            },
            nullptr};
}

bool SocIpaq210::InsertCompactFlash(bool writeProtected) {
    auto& store = sdCardStore(1);
    const auto sectors = store.sectorCount();
    if (!sectors || sectors > CfAta::maxSectors) return false;
    auto& socket = quickLogic.cf;
    if (socket.Inserted() == ipaq210Boot::CfSocket::Card::storage && !CompactFlashInserted()) socket.Eject();
    cfProtected = writeProtected;
    if (!socket.InsertStorage(CompactFlashBus())) return false;
    cfEpoch = store.epoch();
    return true;
}

bool SocIpaq210::CompactFlashInserted() const {
    return quickLogic.cf.Inserted() == ipaq210Boot::CfSocket::Card::storage && cfEpoch == sdCardStore(1).epoch();
}

void SocIpaq210::EjectCompactFlash() {
    if (quickLogic.cf.Inserted() == ipaq210Boot::CfSocket::Card::storage) quickLogic.cf.Eject();
}

void SocIpaq210::SetCompactFlashWriteProtect(bool locked) {
    cfProtected = locked;
    quickLogic.cf.SetWritable(!locked);
}

bool SocIpaq210::SetCfNetwork(CfNetwork mode) {
    using Card = ipaq210Boot::CfSocket::Card;
    auto& socket = quickLogic.cf;
    const auto attached = GetCfNetwork();
    if (mode == CfNetwork::off) {
        if (attached != CfNetwork::off) socket.Eject();
        socket.SetTransmit(nullptr, nullptr);
        cfRouter.reset();
        return true;
    }
    if (attached != CfNetwork::off && attached != mode) return false;
    if (attached == CfNetwork::off && socket.Inserted() != Card::none) return false;
    if (!cfRouter) {
        auto router = std::make_unique<frondNet::WifiRouter>();
        if (!router->Valid()) return false;
        cfRouter = std::move(router);
        cfPollAt = cfTx = cfRx = 0;
        cfLeased = 0;
    }
    if (attached == CfNetwork::off &&
        !socket.InsertEthernet(mode == CfNetwork::ne2000 ? Card::socketLpe : Card::ethernet)) {
        cfRouter.reset();
        return false;
    }
    socket.SetTransmit([](void* context, const uint8_t* frame, size_t size) {
        auto& soc = *static_cast<SocIpaq210*>(context);
        if (!soc.cfRouter) return;
        ++soc.cfTx;
        soc.cfRouter->Input(frame, size, soc.GetTime());
    }, this);
    return true;
}

SocIpaq210::CfNetwork SocIpaq210::GetCfNetwork() const {
    using Card = ipaq210Boot::CfSocket::Card;
    const auto card = quickLogic.cf.Inserted();
    return card == Card::socketLpe ? CfNetwork::ne2000 : card == Card::ethernet ? CfNetwork::ethernet : CfNetwork::off;
}

std::string SocIpaq210::CfNetworkState() const {
    const auto mode = GetCfNetwork();
    if (mode == CfNetwork::off) return "off";
    std::string state = mode == CfNetwork::ne2000 ? "ne2000" : "ethernet";
    if (!cfRouter) return state + " offline";
    state += " tx=" + std::to_string(cfTx) + " rx=" + std::to_string(cfRx);
    if (cfLeased)
        state += " lease=" + std::to_string(cfLeased >> 24) + '.' + std::to_string(cfLeased >> 16 & 0xff) + '.' +
                 std::to_string(cfLeased >> 8 & 0xff) + '.' + std::to_string(cfLeased & 0xff);
    return state;
}

// Ethernet, IPv4 with a 20-byte header, UDP 67 to 68, a BOOTP reply with option 53 = 5 (ACK).
static uint32_t dhcpAckAddress(const std::vector<uint8_t>& frame) {
    if (frame.size() < 14 + 20 + 8 + 240 || frame[12] != 0x08 || frame[13] != 0 || frame[14] != 0x45 ||
        frame[23] != 17 || frame[34] != 0 || frame[35] != 67 || frame[36] != 0 || frame[37] != 68 || frame[42] != 2)
        return 0;
    for (size_t at = 14 + 20 + 8 + 240; at + 2 < frame.size() && frame[at] != 0xff;) {
        if (frame[at] == 0) { ++at; continue; }
        if (frame[at] == 53 && frame[at + 1] == 1 && frame[at + 2] == 5)
            return uint32_t(frame[58]) << 24 | frame[59] << 16 | frame[60] << 8 | frame[61];
        at += 2 + frame[at + 1];
    }
    return 0;
}

void SocIpaq210::PollCfNetwork() {
    const auto now = GetTime();
    if (now < cfPollAt) return;
    cfPollAt = now + 1000000;
    cfRouter->Poll(now);
    std::vector<uint8_t> frame;
    for (unsigned i = 0; i < 64 && cfRouter->Receive(frame); ++i)
        if (quickLogic.cf.Receive(frame.data(), frame.size())) {
            ++cfRx;
            if (const uint32_t leased = dhcpAckAddress(frame)) cfLeased = leased;
        }
}

void SocIpaq210::PollWifi() {
    wifiPollAt = ticks + timerHz / 1000;
    const auto& pins = board->Registers();
    const bool powered = pins.GpioOutput(wifiEnable) && pins.GpioOutput(wifiPower) &&
                         pins.GpioOutput(wifiResetN);
    if (powered != wifiPowered) {
        wifiPowered = powered;
        pxaMmcInsertSdio(board->Mmc(1), powered ? &wifi->Card() : nullptr);
        if (!powered) wifi->Card().Reset();
    }
    if (powered) {
        wifi->Poll(GetTime());
        pxaMmcSdioIrqChanged(board->Mmc(1));
    }
}

bool SocIpaq210::BluetoothPowered() const {
    const auto& pins = board->Registers();
    return pins.GpioOutput(bluetoothResetN) &&
           std::all_of(std::begin(bluetoothEnable), std::end(bluetoothEnable),
                       [&](unsigned pin) { return pins.GpioOutput(pin); });
}

bool SocIpaq210::SetBluetooth(const std::string& path, std::string& error) {
    if (usbCheckpoints) {
        error = "Bluetooth cannot change during temporary guest work.";
        return false;
    }
    return bluetooth->SetBackend(path, bluetoothAddress, error);
}

std::string SocIpaq210::BluetoothState() { return bluetooth->State(); }

void SocIpaq210::BeginSerialCheckpoint() {
    ++usbCheckpoints;
    for (unsigned i = 0; i < 3; ++i) pxaUartBeginCheckpoint(board->Uart(i));
}

void SocIpaq210::EndSerialCheckpoint() {
    if (!usbCheckpoints) return;
    --usbCheckpoints;
    for (unsigned i = 0; i < 3; ++i) pxaUartEndCheckpoint(board->Uart(i));
}

// False when the saved ATA state doesn't fit the card it goes back on; the load is refused.
bool SocIpaq210::RestoreCompactFlash() {
    using Card = ipaq210Boot::CfSocket::Card;
    auto& socket = quickLogic.cf;
    auto& store = sdCardStore(1);
    const bool storage = socket.SavedCard() == Card::storage;
    const bool sameCard = store.initialized() && (cfSwapOnLoad || !std::strcmp(cfCardId, store.getId()));
    if (storage && sameCard && store.sectorCount() && store.sectorCount() <= CfAta::maxSectors) {
        const auto bus = CompactFlashBus();
        if (!bus.sectors || bus.sectors > CfAta::maxSectors || !socket.ValidAta(bus.sectors)) return false;
        socket.Restore(&bus);
        cfEpoch = store.epoch();
    } else {
        socket.Restore(nullptr);
    }
    if (GetCfNetwork() != CfNetwork::off) {
        if (!cfRouter) SetCfNetwork(GetCfNetwork());
    } else {
        socket.SetTransmit(nullptr, nullptr);
        cfRouter.reset();
    }
    return true;
}

void SocIpaq210::RestoreCard(bool wasInserted, const char* id) {
    const size_t sectors = sdCardSectorCount();
    cardSwapped = wasInserted && sectors && std::strcmp(id, sdCardGetId()) != 0;
    cardInserted = wasInserted && sectors && sectors <= UINT32_MAX && !cardSwapped;
    pxaMmcRestoreMemoryCard(board->Mmc(0), cardInserted ? card : nullptr);
    vsdSetWriteProtect(card, sdProtected);
    board->Registers().SetGpioInput(sdDetect, !cardInserted);
    board->Registers().SetGpioInput(sdLocked, cardInserted && sdProtected);
}

template <typename T>
void SocIpaq210::SaveLoadBoard(T& state, bool legacyUsb) {
    state.Do64(ticks).Do64(timerPhase).Do32(uartPhase).Do32(framePhase).Do64(nextInput)
        .Do64(penReleaseAt).Do64(cleanBootKeysUntil).DoBool(penDown).DoBool(dmaPending).DoBool(sspPending)
        .DoBool(cardInserted).DoBuffer(cardId, sizeof(cardId));
    quickLogic.SaveLoad(state, legacyUsb);
    touch.SaveLoad(state);
    gauge.SaveLoad(state);
    pmic.SaveLoad(state);
}

template <typename T>
void SocIpaq210::Save(T& state) {
    cpuSave(cpu, state);
    systemStateSave(systemState, state);
    board->Save(state);
    vsdSave(card, state);
    wifi->Save(state);
    networkSimulation.Save(state);
    auto* chunk = state.GetChunk(ChunkType::ipaq210Machine, 9);
    if (!chunk) return;
    const char* id = cardInserted ? sdCardGetId() : "";
    std::strncpy(cardId, id, sizeof(cardId) - 1);
    cardId[sizeof(cardId) - 1] = '\0';
    const char* cfId = CompactFlashInserted() ? sdCardStore(1).getId() : "";
    std::strncpy(cfCardId, cfId, sizeof(cfCardId) - 1);
    cfCardId[sizeof(cfCardId) - 1] = '\0';
    SaveChunkHelper helper(*chunk);
    SaveLoadBoard(helper, false);
    touch.SaveLoadAudio(helper);
    gauge.SaveLoadLevel(helper);
    quickLogic.usb.SaveLoadLegacy(helper);
    quickLogic.cf.SaveLoad(helper);
    helper.DoBool(cfProtected).DoBuffer(cfCardId, sizeof(cfCardId));
    helper.DoBool(powerKey).Do64(powerReleaseAt);
    quickLogic.SaveLoadInterrupts(helper);
    quickLogic.usb.SaveLoad(helper);
    quickLogic.usb.SaveLoadCable(helper);
    helper.Do64(wifiPollAt).DoBool(wifiPowered);
    helper.DoBuffer(bluetoothAddress.data(), bluetoothAddress.size());
}

void SocIpaq210::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version;
    auto* chunk = loader.GetChunkOrFail(ChunkType::ipaq210Machine, 9, "iPAQ 210 board", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    if (version < 6) quickLogic.usb.Reset();
    stepPhase = 0;  // not saved: every load goes on the same way
    SaveLoadBoard(helper, version < 6);
    if (version >= 2) {
        touch.SaveLoadAudio(helper);
        gauge.SaveLoadLevel(helper);
        quickLogic.usb.SaveLoadLegacy(helper);
    } else {
        touch.ClearAudioTiming();
        gauge.SetLegacyLevel();
    }
    if (version >= 3) {
        quickLogic.cf.SaveLoad(helper);
        helper.DoBool(cfProtected).DoBuffer(cfCardId, sizeof(cfCardId));
    } else {
        // Older sessions had no CF socket.
        quickLogic.cf.Eject();
        quickLogic.cf.Reset();
        quickLogic.cf.ForgetSavedCard();
        cfProtected = false;
        cfCardId[0] = '\0';
    }
    if (version >= 4) {
        helper.DoBool(powerKey).Do64(powerReleaseAt);
    } else {
        // Older sessions kept the key up.
        powerKey = false;
        powerReleaseAt = 0;
    }
    if (version >= 5) {
        quickLogic.SaveLoadInterrupts(helper);
        quickLogic.UpdateIrq();
    } else quickLogic.ResetInterrupts();  // Older sessions had no QuickLogic interrupt line.
    if (version >= 6) quickLogic.usb.SaveLoad(helper);
    if (version >= 7) quickLogic.usb.SaveLoadCable(helper);
    if (version >= 8) helper.Do64(wifiPollAt).DoBool(wifiPowered);
    else {
        wifiPollAt = ticks;
        wifiPowered = false;
    }
    if (version >= 9) helper.DoBuffer(bluetoothAddress.data(), bluetoothAddress.size());
    if (chunk->HasError() || !quickLogic.usb.StateValid() || cfCardId[sizeof(cfCardId) - 1] || !touch.AudioTimingValid(timerHz) || timerPhase >= timerUnit || uartPhase >= timerHz || framePhase >= timerHz || cardId[sizeof(cardId) - 1]) {
        loader.NotifyError();
        return;
    }
    board->Load(loader);
    if (version >= 8 && !loader.HasChunk(ChunkType::libertasSdio)) loader.NotifyError();
    else wifi->Load(loader);
    pxaMmcRestoreSdio(board->Mmc(1), wifiPowered ? &wifi->Card() : nullptr);
    networkSimulation.Load(loader);
    systemStateLoad(systemState, loader);
    // Device loads can update IRQ levels. Restore the CPU's sampled levels last.
    cpuLoad(cpu, loader);
    const size_t sectors = sdCardSectorCount();
    vsdReset(card, uint32_t(cardInserted && sectors <= UINT32_MAX ? sectors : 0));
    if (!loader.HasChunk(ChunkType::vsd)) loader.NotifyError();
    else if (cardInserted && sectors && !std::strcmp(cardId, sdCardGetId())) vsdLoad(card, loader);
    RestoreCard(cardInserted, cardId);
    if (!RestoreCompactFlash()) {
        loader.NotifyError();
        return;
    }
    ApplyInputs(false);
    quickLogic.UpdateIrq();
    pxaLcdSetBrightness(board->Lcd(), BacklightLevel());
}

bool SocIpaq210::Save() {
    if (networkSimulation.RefreshWifiLayout()) savestate->Reset();
    return savestate->Save(*this);
}

bool SocIpaq210::Load(size_t size, void* data) {
    if (!size || !data) return !size && !data;
    Savestate<ChunkType> original;
    if (!original.Save(*this)) return false;
    SavestateLoader<ChunkType> loader;
    NetworkSimulation::Checkpoint preserveHost(networkSimulation);
    auto restoreUsbDock = board->UsbHost()->CaptureDriveState();
    for (unsigned i = 1; i < 3; ++i) pxaUartSuspendExternal(board->Uart(i));
    const bool swapped = cardSwapped;
    const auto radioAddress = bluetoothAddress;
    if (armTools) armTools->beforeStateReplaced("load");
    if (!loader.Load(data, size, *this)) {
        for (unsigned i = 1; i < 3; ++i) {
            pxaUartResumeExternal(board->Uart(i), true);
            pxaUartBeginCheckpoint(board->Uart(i));
        }
        SavestateLoader<ChunkType> rollback;
        if (!rollback.Load(original.GetBuffer(), original.GetSize(), *this))
            std::fputs("iPAQ 210: could not restore state after a refused load\n", stderr);
        cardSwapped = swapped;
        restoreUsbDock();
        if (armTools) armTools->stateReplaced();
        for (unsigned i = 1; i < 3; ++i) pxaUartEndCheckpoint(board->Uart(i), false);
        return false;
    }
    for (unsigned i = 1; i < 3; ++i) pxaUartResumeExternal(board->Uart(i), false);
    preserveHost.Finish();
    if (armTools) armTools->stateReplaced();
    if (!RestoringCheckpoint()) {
        touch.SetInput(nullptr);
        if (audioQueue) audioQueueClear(audioQueue);
        powerKey = false;
        board->Registers().SetExternalWakeInput(false, false);
        matrixReleaseAt.fill(0);
        for (size_t index = 0; index < matrixKeys.size(); ++index)
            pxaKpcMatrixKeyChange(board->Keypad(), index / 3, index % 3, false);
        ApplyInputs(false);
        keyEventQueue->Clear();
        penEventQueue->Clear();
        if (penDown) touch.SetPen(0, 0, false);
        penDown = false;
        jammedKey = keyInvalid;
        ReplaceUsbHost();
        board->UsbHost()->Eject();
        board->UsbHost()->MediaStateReplaced();
        board->Registers().SetGpioInput(usbDockDetect, true);
        usbDockPollAt = ticks;
        wifi->DropHost();
        wifiPollAt = ticks;
        if (bluetoothAddress == Bcm2045::Address{}) bluetoothAddress = radioAddress;
        bluetooth->StateReplaced(BluetoothPowered(), bluetoothAddress);
        bluetoothPollAt = ticks;
    }
    return true;
}

void SocIpaq210::Reset() {
    const uint64_t elapsed = ticks, phase = timerPhase;
    const std::string security = networkSimulation.GetWifiSecurity();
    const std::string networkMode = networkSimulation.GetModeName();
    const bool inserted = cardInserted;
    const auto cfNetwork = GetCfNetwork();
    const bool cfStorage = CompactFlashInserted(), cfLocked = cfProtected;
    const auto radioAddress = bluetoothAddress;
    struct RtcState {
        PxaRtc* rtc;
        void Save(SavestateProbe<ChunkType>& state) { pxaRtcSave(rtc, state); }
        void Save(Savestate<ChunkType>& state) { pxaRtcSave(rtc, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaRtcLoad(rtc, loader); }
    } clock{board->Rtc()};
    Savestate<ChunkType> clockState;
    if (!clockState.Save(clock)) return;
    if (armTools) armTools->beforeStateReplaced("reset");
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(powerOnState->GetBuffer(), powerOnState->GetSize(), *this)) {
        std::fputs("iPAQ 210: could not reset the board\n", stderr);
        return;
    }
    ticks = nextInput = elapsed;
    if (armTools) armTools->stateReplaced();
    wifiPollAt = ticks;
    bluetoothPollAt = ticks;
    bluetoothAddress = radioAddress;
    bluetooth->StateReplaced(BluetoothPowered(), bluetoothAddress);
    networkSimulation.SetMode(networkMode);
    networkSimulation.SetWifiSecurity(security);
    wifi->DropHost();
    timerPhase = phase;
    SavestateLoader<ChunkType> rtcLoader;
    if (!rtcLoader.Load(clockState.GetBuffer(), clockState.GetSize(), clock))
        std::fputs("iPAQ 210: could not restore the clock after reset\n", stderr);
    if (!ipaq210Boot::LoadBootImages(mem, nand))
        std::fputs("iPAQ 210: could not reload the boot loader from NAND\n", stderr);
    SoC::Reset();
    touch.SetInput(nullptr);
    if (audioQueue) audioQueueClear(audioQueue);
    powerKey = false;
    matrixReleaseAt.fill(0);
    board->Registers().SetExternalWakeInput(false, false);
    ApplyInputs(false);
    jammedKey = keyInvalid;
    ReplaceUsbHost();
    board->UsbHost()->MediaStateReplaced();
    usbDockPollAt = ticks;
    if (inserted) SdInsert();
    // The power-on state has an empty socket; the card stays in it over a reset.
    if (cfStorage) InsertCompactFlash(cfLocked);
    else if (cfNetwork != CfNetwork::off) SetCfNetwork(cfNetwork);
}

void SocIpaq210::HardReset() {
    std::memset(bufferMemory.buffer, 0, bufferMemory.size);
    memoryBufferMarkRangeDirty(&bufferMemory, 0, bufferMemory.size);
    Reset();
    cleanBootKeysUntil = ticks + 10ull * timerHz;
}
