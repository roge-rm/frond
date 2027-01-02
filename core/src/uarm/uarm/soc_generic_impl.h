#ifndef _SOC_GENERIC_IMPL_H_
#define _SOC_GENERIC_IMPL_H_

// clang-format off
#include "soc_generic.h"
// clang-format on

#include "CPU.h"
#include "Defer.h"
#include "MMU.h"
#include "MPU.h"
#include "SoC.h"
#include "arm_tools.h"
#include "cputil.h"
#include "savestate/savestateAll.h"
#include "system_state.h"

template <class T>
SocGeneric<T>::SocGeneric() : scheduler(std::make_unique<Scheduler<T>>(static_cast<T&>(*this))) {}

template <class T>
uint64_t SocGeneric<T>::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    paceBreakSyscall = 0;

    return RunUntil<0, false>(maxCycles, cyclesPerSecond);
}

template <class T>
bool SocGeneric<T>::RunToPaceSyscall(uint16_t syscall, uint64_t maxCycles,
                                     uint64_t cyclesPerSecond) {
    if (syscall == paceBreakSyscall) return true;

    auto cpu = this->cpu;

    cpuSetBreakPaceSyscall(cpu, syscall);
    const uint64_t cycles =
        RunUntil<SLOW_PATH_REASON_PACE_SYSCALL_BREAK, false>(maxCycles, cyclesPerSecond);
    cpuSetBreakPaceSyscall(cpu, 0);

    this->AccountInjectedCycles(cycles, cyclesPerSecond);

    if ((cpuGetSlowPathReason(cpu) & SLOW_PATH_REASON_PACE_SYSCALL_BREAK) == 0) return false;

    paceBreakSyscall = syscall;

    return true;
}

template <class T>
bool SocGeneric<T>::RunToNativePc(uint32_t first, uint32_t second, uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!first || !maxCycles || cyclesPerSecond < 1000 || maxCycles > 50000000 ||
        !cpuSetNativePcBreak(this->cpu, first, second)) return false;
    paceBreakSyscall = 0;
    Defer clear([&] { cpuSetNativePcBreak(this->cpu, 0, 0); });
    const uint64_t cycles = RunUntil<SLOW_PATH_REASON_NATIVE_PC, false>(maxCycles, cyclesPerSecond);
    this->AccountInjectedCycles(cycles, cyclesPerSecond);
    return cpuGetSlowPathReason(this->cpu) & SLOW_PATH_REASON_NATIVE_PC;
}

template <class T>
bool SocGeneric<T>::ExecuteInjected(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    auto cpu = this->cpu;

    const uint64_t cycles =
        RunUntil<SLOW_PATH_REASON_INJECTED_CALL_DONE | SLOW_PATH_REASON_NATIVE_FAULT, true>(maxCycles, cyclesPerSecond);

    this->AccountInjectedCycles(cycles, cyclesPerSecond);

    return cpuGetSlowPathReason(cpu) & SLOW_PATH_REASON_INJECTED_CALL_DONE;
}

template <class T>
void SocGeneric<T>::Reset() {
    if (armTools) armTools->beforeStateReplaced("reset");
    this->BeforeStateReplacement();
    this->StateReplaced(SoC::StateReplacement::reset);
    paceBreakSyscall = 0;
    SoC::Reset();

    const std::string security = networkSimulation.GetWifiSecurity();
    const auto networkMode = std::string(networkSimulation.GetModeName());
    const bool keyboardAttached = KeyboardAttached();
    const bool gamepadAttached = GamepadAttached();
    const bool pcmOutputEnabled = pcmEnabled;
    const bool cardInserted = this->cardInserted;
    const uint64_t accumulatedTime = scheduler->GetTime();

    pcmSuspended = false;

    static_cast<T&>(*this).OnBeforeReset();
    SavestateLoader<ChunkType> loader;
    if (!loader.Load(powerOnState->GetBuffer(), powerOnState->GetSize(), static_cast<T&>(*this)))
        ERR("failed to restore power-on state");
    if (armTools) armTools->stateReplaced();

    networkSimulation.SetMode(networkMode);
    networkSimulation.SetWifiSecurity(security);
    networkSimulation.Reset();
    AttachKeyboard(keyboardAttached);
    // The pad stays plugged in; the rebooted ROM has forgotten it until its next press.
    if (gamepadAttached) AttachGamepad(true, false);
    if (cardInserted) SdInsert();

    SetPcmOutputEnabled(pcmOutputEnabled);

    if (jammedKey != keyInvalid && releaseJammedKeyAt > accumulatedTime && jammedKeyAt == accumulatedTime) {
        JamKey(jammedKey, (releaseJammedKeyAt - accumulatedTime) / 1_msec);
    } else if (jammedKey != keyInvalid) {
        // A reset during a hold (a hard reset's power) lets the key go.
        static_cast<T&>(*this).OnEngageKey(jammedKey, false);
        jammedKey = keyInvalid;
    }

    static_cast<T&>(*this).OnReset();
}

template <class T>
void SocGeneric<T>::DumpMMU() {
    if constexpr (T::MEMORY_SYSTEM_KIND == ARM_MEMORY_SYSTEM_MMU) {
        mmuDump(cpuGetMMU(cpu));
    } else {
        mpuDump(cpuGetMPU(cpu));
    }
}

template <class T>
bool SocGeneric<T>::Save() {
    Defer discard([&] { this->DiscardMemoryStickSaveImage(); });
    if (deviceTypeIsClieTg5(GetDeviceType()) || networkSimulation.RefreshWifiLayout()) savestate->Reset();
    return savestate->Save(*this);
}

template <class T>
bool SocGeneric<T>::Load(size_t savestateSize, void* savestateData) {
    if (savestateSize == 0 || !savestateData) return true;
    // Host input sits outside the savestate; a refused load puts it back too.
    SoC::InputCheckpoint input(*this);

    Savestate<ChunkType> savestate;
    SavestateLoader<ChunkType> loader;

    // A failed probe never reaches the real controller Save callback.
    {
        Defer discard([&] { this->DiscardMemoryStickSaveImage(); });
        if (!savestate.Save(*this)) return false;
    }
    if (!this->RestoringCheckpoint()) {
        jammedKey = keyInvalid;
        releaseJammedKeyAt = 0;
    }
    if (armTools) armTools->beforeStateReplaced("load");
    this->BeforeStateReplacement();

    if (!loader.Load(savestateData, savestateSize, *this)) {
        // Restore as a checkpoint, so scheduler phases, the keypad, queued host input
        // and attached serial clients are left as they were before this call.
        bool restored = false;
        this->StateReplacementRefused(
            [&] { restored = input.Restore(savestate.GetSize(), savestate.GetBuffer()); });
        if (!restored) ERR("failed to restore initial state after load failure");
        if (armTools) armTools->stateReplaced();

        return false;
    }

    this->StateReplaced(SoC::StateReplacement::load);
    if (armTools) armTools->stateReplaced();
    return true;
}

template <class T>
void SocGeneric<T>::Load(SavestateLoader<ChunkType>& loader) {
    // The cached injection boundary belongs to the previous CPU execution state.
    paceBreakSyscall = 0;
    guestResetRequested = false;
    cpuLoad(cpu, loader);
    scheduler->Load(loader);
    systemStateLoad(systemState, loader);
    networkSimulation.Load(loader);

    uint32_t version;
    Chunk* chunk = loader.GetChunkOrFail(ChunkType::socGeneric, SOC_GENERIC_SAVESTATE_VERSION,
                                         "soc_generic", version);
    if (!chunk) return;

    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper, version);

    static_cast<T*>(this)->OnLoad(loader);
}

template <class T>
template <typename U>
void SocGeneric<T>::Save(U& savestate) {
    pacePatch->hooksInRam = PaceHooksInRam();
    cpuSave(cpu, savestate);
    scheduler->Save(savestate);
    systemStateSave(systemState, savestate);
    networkSimulation.Save(savestate);

    auto* chunk = savestate.GetChunk(ChunkType::socGeneric, SOC_GENERIC_SAVESTATE_VERSION);
    if (!chunk) ERR("unable to allocate chunk");

    strncpy(cardId, sdCardGetId(), sizeof(cardId));
    cardId[sizeof(cardId) - 1] = '\0';

    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper, SOC_GENERIC_SAVESTATE_VERSION);

    static_cast<T*>(this)->OnSave(savestate);
}

template <class T>
template <typename U>
void SocGeneric<T>::DoSaveLoad(U& chunkHelper, uint32_t version) {
    bool pcmEnabledDummy = pcmEnabled;

    chunkHelper.Do(typename U::BoolPack() << cardInserted << pcmEnabledDummy << sleeping)
        .DoBuffer(cardId, sizeof(cardId));

    uint64_t cyclesTotal = 0;
    if (version == 1) chunkHelper.Do64(cyclesTotal);
}

template <class T>
template <unsigned int breakReason, bool injected>
uint64_t SocGeneric<T>::RunUntil(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!cyclesPerSecond) return 0;
    auto cpu = this->cpu;
    Scheduler<T>* scheduler = this->scheduler.get();

    const uint64_t previousBudget = runningCyclesPerSecond;
    runningCyclesPerSecond = cyclesPerSecond;
    Defer restoreBudget([&] { runningCyclesPerSecond = previousBudget; });
    // The host may have written RAM since the last call.
    if (spinSkip) cpuSpinRecheck(cpu);
    uint64_t cycles = 0;
    // Following the core clock: the rate is the clock as it is now, and cycles count in cyclesPerSecond
    // units, with the remainder carried, so the call covers the same guest time whatever the clock does.
    const uint64_t startHz = followCoreClock ? this->FollowHz() : 0;
    const bool follow = startHz && cyclesPerSecond >= startHz;
    uint64_t rate = cyclesPerSecond, unitRemainder = 0;

    while (cycles < maxCycles) {
        if (follow) {
            const uint64_t hz = this->FollowHz();
            if (hz) rate = hz;
            runningCyclesPerSecond = rate;
        }
        uint64_t cyclesToAdvance = scheduler->CyclesToNextUpdate(rate);
        uint64_t left = maxCycles - cycles;
        if (rate != cyclesPerSecond) left = std::max<uint64_t>(1, uint64_t(__uint128_t(left) * rate / cyclesPerSecond));

        if (__builtin_expect(cpuExitStatsOn, 0)) {
            const uint32_t task = scheduler->NextTask();
            cpuExitStatsBatch(cyclesToAdvance > left || task > 7 ? 8 : task);
        }
        if (cyclesToAdvance > left) cyclesToAdvance = left;

        uint64_t cyclesAdvanced;
        auto wait = ArmTools::Wait::none;
        if (__builtin_expect(armTools != nullptr, 0)) armTools->before();

        if (!injected && sleeping) {
            cyclesAdvanced = cyclesToAdvance;
            wait = this->PowerSleeping() ? ArmTools::Wait::sleep : ArmTools::Wait::idle;
        } else if (!injected && spinSkip && cpuSpinSkipping(cpu)) {
            // A program's idle loop: the time to the next task goes with nothing run.
            cyclesAdvanced = std::min<uint64_t>(cyclesToAdvance, UINT32_MAX);
            cpuSpinPass(cpu, uint32_t(cyclesAdvanced));
            wait = ArmTools::Wait::idleLoop;
            this->runInstructions += cyclesAdvanced;
        } else {
            cyclesAdvanced = cpuCycle<T::MEMORY_SYSTEM_KIND, injected>(cpu, cyclesToAdvance);
            this->runInstructions += cyclesAdvanced;
        }

        scheduler->Advance(cyclesAdvanced, rate);
        if (__builtin_expect(armTools != nullptr, 0)) armTools->after(cyclesAdvanced, wait, injected);
        if constexpr (!injected) {
            if (this->guestResetRequested) {
                this->guestResetRequested = false;
                this->Reset();
            }
        }
        if (rate == cyclesPerSecond) {
            cycles += cyclesAdvanced;
        } else {
            const __uint128_t units = __uint128_t(cyclesAdvanced) * cyclesPerSecond + unitRemainder;
            cycles += uint64_t(units / rate);
            unitRemainder = uint64_t(units % rate);
        }

        if constexpr (breakReason > 0) {
            if (cpuGetSlowPathReason(cpu) & breakReason) break;
        } else if constexpr (!injected) {
            // Host input waiting: end at this scheduler update (see SoC::SetHostInputPending).
            if (this->HostInputPending()) break;
        }
    }
    // Late charges: the slice's charges become the debt the next batches pay.
    if constexpr (!injected) cpuLateSliceEnd(cpu);
    static_cast<T*>(this)->OnRunEnd();

    return cycles;
}

template <class T>
void SocGeneric<T>::PumpEventQueues() {
    eventQueueTicks++;

    PumpPenEventQueue();
    PumpKeyEventQueue();
}

template <class T>
void SocGeneric<T>::PumpPenEventQueue() {
    if (penEventQueue->GetSize() == 0) return;

    if (penDown && !penEventQueue->Peek().penDown &&
        eventQueueTicks - eventQueueTicksAtPenDown < MIN_EVENT_QUEUE_TICKS_BEFORE_PEN_UP) {
        return;
    }

    PenEvent evt(penEventQueue->Pop());

    if (evt.penDown) {
        while (penEventQueue->GetSize() > 0 && penEventQueue->Peek().penDown) {
            evt = penEventQueue->Pop();
        }
    }

    if (evt.penDown || penDown) {
        if (evt.penDown && !penDown) eventQueueTicksAtPenDown = eventQueueTicks;
        penDown = evt.penDown;

        static_cast<T&>(*this).OnTouch(evt.x, evt.y);
    }
}

template <class T>
void SocGeneric<T>::PumpKeyEventQueue() {
    if (jammedKey != keyInvalid && scheduler->GetTime() >= releaseJammedKeyAt) {
        static_cast<T&>(*this).OnEngageKey(jammedKey, false);
        jammedKey = keyInvalid;
    }

    if (keyEventQueue->GetSize() > 0) {
        if (HoldKeyEvent(keyEventQueue->Peek())) return;
        KeyEvent evt(keyEventQueue->Pop());
        if (evt.key == keyIdPower) {
            powerPopped = true;
            powerPoppedAt = scheduler->GetTime();
        }
        if (evt.key == jammedKey) return;

        static_cast<T&>(*this).OnEngageKey(evt.key, evt.keyDown);
    }
}

template <class T>
uint64_t SocGeneric<T>::GetTime() {
    return scheduler->GetTime();
}

template <class T>
void SocGeneric<T>::JamKey(enum KeyId key, uint32_t durationMsec) {
    // A new hold lets go of the one it replaces, so no line stays pressed.
    if (jammedKey != keyInvalid && jammedKey != key) static_cast<T&>(*this).OnEngageKey(jammedKey, false);
    jammedKey = key;
    jammedKeyAt = scheduler->GetTime();
    releaseJammedKeyAt = jammedKeyAt + durationMsec * 1_msec;

    static_cast<T&>(*this).OnEngageKey(jammedKey, true);
}

#endif  // _SOC_GENERIC_IMPL_H_
