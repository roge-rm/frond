#include "audio_queue.h"
#include "pxa_PWM.h"
#include "soc_Ipaq210.h"

#include "CPU.h"
#include "MMU.h"
#include "RAM.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "pxa_LCD.h"
#include "pxa_MMC.h"
#include "pxa_RTC.h"
#include "pxa_SSP.h"
#include "pxa_TIMR.h"
#include "pxa_UART.h"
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
constexpr unsigned sdDetect = 12;
constexpr uint32_t rtcRegister = 0x40900000;
constexpr uint32_t initialRtc = 1201219200; // eboot build date, UTC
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
    self.ram = ramInit(self.mem, &self, ddrBase, ddrSize, &memory, true);
    self.bootAlias = ramInit(self.mem, &self, ddrBootAlias, ddrSize, &memory, false);
    self.executionAlias = ramInit(self.mem, &self, ddrAlias, ddrSize, &memory, false);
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
    self.nand = self.board->FlashController().Flash();
    self.touch.Attach(*self.board);
    self.gauge.Attach(*self.board);
    self.board->Registers().AttachResume(Resume, &self);
    pxaRtcSetWakeCallback(self.board->Rtc(), Alarm, &self);
    self.ApplyInputs(false);
    self.board->Registers().SetGpioInput(sdDetect, true);
    self.board->Registers().AttachGpioLevels(GpioLevels, &self);
    self.card = vsdInit(sdCardRead, sdCardWrite, 0);
    if (!self.card) {
        error = "could not initialise the iPAQ 210 SD slot";
        return nullptr;
    }
    if (std::getenv("FROND_IPAQ210_UART"))
        for (unsigned i = 0; i < 3; ++i)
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
    else if (task != RESCHEDULE_TASK_NAND) return;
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
    while (consumed < limit) {
        PumpInput();
        const auto rate = follow ? FollowHz() : cyclesPerSecond;
        if (!rate) break;
        if (rate != previousRate) {
            previousRate = rate;
            phasePerCycle = (uint64_t(timerHz) << 32) / rate;
            unitsPerCycle = uint64_t((__uint128_t(cyclesPerSecond) << 32) / rate);
            if (!phasePerCycle || !unitsPerCycle) break;
        }
        const auto remainingUnits = limit - consumed + unitsPerCycle - 1;
        const uint64_t remaining = unitsPerCycle == timerUnit ? uint64_t(remainingUnits >> 32)
                                                            : uint64_t(remainingUnits / unitsPerCycle);
        const uint32_t timerLimit = (timerUnit - timerPhase + phasePerCycle - 1) / phasePerCycle;
        const uint32_t budget = std::min<uint64_t>(remaining, timerLimit);
        const uint32_t idle = PowerSleeping() ? budget : board->IdleCycles(budget, skipIdle);
        const uint32_t executed = idle ? 0 : cpuCycleAnyKind(cpu, board->PeripheralStepPending() ? 1 : budget);
        const uint32_t elapsed = idle ? idle : executed;
        if (!elapsed) break;
        runInstructions += executed;
        consumed += uint64_t(elapsed) * unitsPerCycle;
        Advance(elapsed, phasePerCycle);
        if (HostInputPending()) break;
    }
    return std::min<uint64_t>(maxCycles, uint64_t((consumed + timerUnit - 1) >> 32));
}

void SocIpaq210::Advance(uint64_t elapsed, uint64_t phasePerCycle) {
    const bool asleep = PowerSleeping();
    if (sleepingAudio != asleep) {
        sleepingAudio = asleep;
        touch.FenceInput(externalAudioFence || asleep);
        if (asleep && audioQueue) audioQueueClear(audioQueue);
    }
    if (!asleep) board->TickNand();
    if (!asleep && dmaPending) dmaPending = board->TickDma();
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
    if (asleep) return;
    pxaTimrTick(board->Timer(), added);
    touch.Advance(added, timerHz, pcmEnabled && !pcmSuspended && !externalAudioFence ? audioQueue : nullptr);
    uartPhase += added * uartHz;
    if (uartPhase >= timerHz) {
        uartPhase -= timerHz;
        for (unsigned i = 0; i < 3; ++i) pxaUartProcess(board->Uart(i));
    }
    framePhase += added * frameHz;
    if (framePhase >= timerHz) {
        framePhase -= timerHz;
        pxaLcdSetFramebufferDirty(board->Lcd());
        pxaLcdSetBrightness(board->Lcd(), BacklightLevel());
        pxaLcdTick(board->Lcd());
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
    quickLogic.SetUsbPower(usb);
    gauge.SetPower(battery, usb);
    touch.SetHeadphones(headphones);
    // Adapter detect is active low, QuickLogic VBUS is active high.
    const bool external = ac || usb;
    registers.SetGpioInput(91, !external);
    registers.SetGpioInput(105, external && battery.Percent() == 100);
    registers.SetGpioInput(106, external && battery.Percent() < 100);
    registers.SetGpioInput(18, usb);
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

void SocIpaq210::SetUsbCable(bool attached) {
    if (usb == attached) return;
    usb = attached;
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
    board->Registers().SetGpioInput(sdDetect, false);
    cardInserted = true;
}

void SocIpaq210::OnSdEject() {
    pxaMmcInsert(board->Mmc(0), nullptr);
    board->Registers().SetGpioInput(sdDetect, true);
    vsdReset(card, 0);
}

void SocIpaq210::SetSdWriteProtect(bool on) {
    sdProtected = on;
    vsdSetWriteProtect(card, on);
}

std::optional<bool> SocIpaq210::SdRemovalHandled() {
    return pxaMmcClockStoppedSinceRemoval(board->Mmc(0));
}

void SocIpaq210::RestoreCard(bool wasInserted, const char* id) {
    const size_t sectors = sdCardSectorCount();
    cardSwapped = wasInserted && sectors && std::strcmp(id, sdCardGetId()) != 0;
    cardInserted = wasInserted && sectors && sectors <= UINT32_MAX && !cardSwapped;
    pxaMmcRestoreMemoryCard(board->Mmc(0), cardInserted ? card : nullptr);
    vsdSetWriteProtect(card, sdProtected);
    if (wasInserted && !cardInserted) board->Registers().SetGpioInput(sdDetect, true);
}

template <typename T>
void SocIpaq210::SaveLoadBoard(T& state) {
    state.Do64(ticks).Do64(timerPhase).Do32(uartPhase).Do32(framePhase).Do64(nextInput)
        .Do64(penReleaseAt).Do64(cleanBootKeysUntil).DoBool(penDown).DoBool(dmaPending).DoBool(sspPending)
        .DoBool(cardInserted).DoBuffer(cardId, sizeof(cardId));
    quickLogic.SaveLoad(state);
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
    auto* chunk = state.GetChunk(ChunkType::ipaq210Machine, 2);
    if (!chunk) return;
    const char* id = cardInserted ? sdCardGetId() : "";
    std::strncpy(cardId, id, sizeof(cardId) - 1);
    cardId[sizeof(cardId) - 1] = '\0';
    SaveChunkHelper helper(*chunk);
    SaveLoadBoard(helper);
    touch.SaveLoadAudio(helper);
    gauge.SaveLoadLevel(helper);
    quickLogic.SaveLoadUsb(helper);
}

void SocIpaq210::Load(SavestateLoader<ChunkType>& loader) {
    uint32_t version;
    auto* chunk = loader.GetChunkOrFail(ChunkType::ipaq210Machine, 2, "iPAQ 210 board", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    SaveLoadBoard(helper);
    if (version >= 2) {
        touch.SaveLoadAudio(helper);
        gauge.SaveLoadLevel(helper);
        quickLogic.SaveLoadUsb(helper);
    } else {
        touch.ClearAudioTiming();
        gauge.SetLegacyLevel();
        quickLogic.ResetUsbIdleState();
    }
    if (chunk->HasError() || !touch.AudioTimingValid(timerHz) || timerPhase >= timerUnit || uartPhase >= timerHz || framePhase >= timerHz || cardId[sizeof(cardId) - 1]) {
        loader.NotifyError();
        return;
    }
    board->Load(loader);
    systemStateLoad(systemState, loader);
    // Device loads can update IRQ levels. Restore the CPU's sampled levels last.
    cpuLoad(cpu, loader);
    const size_t sectors = sdCardSectorCount();
    vsdReset(card, uint32_t(cardInserted && sectors <= UINT32_MAX ? sectors : 0));
    if (!loader.HasChunk(ChunkType::vsd)) loader.NotifyError();
    else if (cardInserted && sectors && !std::strcmp(cardId, sdCardGetId())) vsdLoad(card, loader);
    RestoreCard(cardInserted, cardId);
    ApplyInputs(false);
    pxaLcdSetBrightness(board->Lcd(), BacklightLevel());
}

bool SocIpaq210::Save() { return savestate->Save(*this); }

bool SocIpaq210::Load(size_t size, void* data) {
    if (!size || !data) return !size && !data;
    Savestate<ChunkType> original;
    if (!original.Save(*this)) return false;
    SavestateLoader<ChunkType> loader;
    const bool swapped = cardSwapped;
    if (!loader.Load(data, size, *this)) {
        SavestateLoader<ChunkType> rollback;
        if (!rollback.Load(original.GetBuffer(), original.GetSize(), *this))
            std::fputs("iPAQ 210: could not restore state after a refused load\n", stderr);
        cardSwapped = swapped;
        return false;
    }
    if (!RestoringCheckpoint()) {
        touch.SetInput(nullptr);
        if (audioQueue) audioQueueClear(audioQueue);
        powerKey = false;
        board->Registers().SetExternalWakeInput(false, false);
        ApplyInputs(false);
        keyEventQueue->Clear();
        penEventQueue->Clear();
        if (penDown) touch.SetPen(0, 0, false);
        penDown = false;
        jammedKey = keyInvalid;
    }
    return true;
}

void SocIpaq210::Reset() {
    const uint64_t elapsed = ticks, phase = timerPhase;
    const bool inserted = cardInserted;
    struct RtcState {
        PxaRtc* rtc;
        void Save(SavestateProbe<ChunkType>& state) { pxaRtcSave(rtc, state); }
        void Save(Savestate<ChunkType>& state) { pxaRtcSave(rtc, state); }
        void Load(SavestateLoader<ChunkType>& loader) { pxaRtcLoad(rtc, loader); }
    } clock{board->Rtc()};
    Savestate<ChunkType> clockState;
    if (!clockState.Save(clock)) return;
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(powerOnState->GetBuffer(), powerOnState->GetSize(), *this)) {
        std::fputs("iPAQ 210: could not reset the board\n", stderr);
        return;
    }
    ticks = nextInput = elapsed;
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
    board->Registers().SetExternalWakeInput(false, false);
    ApplyInputs(false);
    jammedKey = keyInvalid;
    if (inserted) SdInsert();
}

void SocIpaq210::HardReset() {
    std::memset(bufferMemory.buffer, 0, bufferMemory.size);
    memoryBufferMarkRangeDirty(&bufferMemory, 0, bufferMemory.size);
    Reset();
    cleanBootKeysUntil = ticks + 10ull * timerHz;
}
