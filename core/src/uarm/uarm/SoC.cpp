#include <algorithm>
#include <chrono>
#include "SoC.h"

#include <cstring>

#include "CPU.h"
#include "RAM.h"
#include "ROM.h"
#include "arm_tools.h"
#include "audio_queue.h"
#include "mem.h"
#include "nand.h"
#include "pace_patch.h"
#include "patch_dispatch.h"
#include "sdcard.h"
#include "system_state.h"

#define EVENT_QUEUE_CAPACITY 64

using namespace std;

namespace {
    uint64_t (*eventClock)() = nullptr;
    uint64_t hostMsecNow() {
        if (eventClock) return eventClock();
        return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
}

void SoC::SetEventClock(uint64_t (*clock)()) { eventClock = clock; }

void SoC::SetFollowCoreClock(bool follow) {
    followCoreClock = follow;
    if (cpu) {
        const bool savedCache = cpuJitMemoryCost(cpu);
        cpuSetJitMemoryCost(cpu, follow);
        // The cost cache changes the session layout.
        if (cpuJitMemoryCost(cpu) != savedCache) savestate->Reset();
    }
}

void SoC::SetClockMultiplier(uint32_t num, uint32_t den) {
    if (!num || !den) num = den = 1;
    clockMultiplierNum = num;
    clockMultiplierDen = den;
}

SoC::PenEvent SoC::PenEvent::PenDown(int x, int y) { return {.penDown = true, .x = x, .y = y, .hostMsec = hostMsecNow()}; }
SoC::PenEvent SoC::PenEvent::PenUp() { return {.penDown = false, .x = -1, .y = -1, .hostMsec = hostMsecNow()}; }

SoC::KeyEvent SoC::KeyEvent::KeyDown(enum KeyId key) { return {.keyDown = true, .key = key, .hostMsec = hostMsecNow()}; }
SoC::KeyEvent SoC::KeyEvent::KeyUp(enum KeyId key) { return {.keyDown = false, .key = key, .hostMsec = hostMsecNow()}; }

SoC::SoC()
    : savestate(make_unique<Savestate<ChunkType>>()),
      powerOnState(make_unique<Savestate<ChunkType>>()),
      penEventQueue(make_unique<Queue<PenEvent>>(EVENT_QUEUE_CAPACITY)),
      keyEventQueue(make_unique<Queue<KeyEvent>>(EVENT_QUEUE_CAPACITY)),
      audioQueue(nullptr) {
    pacePatch = createPacePatch();
    mem = memInit();

    patchDispatch = initPatchDispatch();
    systemState = createSystemState();
}

ArmTools* SoC::GetArmTools() {
    if (!armTools) armTools.reset(MakeArmTools());
    return armTools.get();
}

frondTools::Profiler* SoC::GuestProfiler() {
    auto* tools = GetArmTools();
    return tools ? &tools->profiler() : nullptr;
}

bool SoC::EnableGuestChannel() {
    auto* tools = GetArmTools();
    if (tools) tools->enableChannel();
    return tools;
}

bool SoC::HostMarker(uint32_t id, uint32_t value) {
    auto* tools = GetArmTools();
    if (tools) tools->marker(id, value);
    return tools;
}

SoC::~SoC() {
    romRelease(rom);
    memoryBufferRelease(&bufferMemory);
}

void SoC::KeyDown(enum KeyId key) {
    if (key == keyIdPower) powerHeld = true;
    if (key == keyIdSelect) selectHeld = true;
    if (key != keyIdPower || PowerButtonSupported()) keyEventQueue->Push(KeyEvent::KeyDown(key));
}

void SoC::KeyUp(enum KeyId key) {
    if (key == keyIdPower) powerHeld = false;
    if (key == keyIdSelect) selectHeld = false;
    if (key != keyIdPower || PowerButtonSupported()) keyEventQueue->Push(KeyEvent::KeyUp(key));
}

// A power event popped in the last second still counts: the guest may not have left sleep yet.
bool SoC::PowerKeyPending() {
    return powerHeld || jammedKey == keyIdPower || (powerPopped && GetTime() - powerPoppedAt < 1000000000ull) ||
           keyEventQueue->Any([](const KeyEvent& event) { return event.key == keyIdPower; });
}

void SoC::PenDown(int x, int y) {
    auto push = [&](const PenEvent& event) {
        if (GetDeviceType() == deviceTypeGeofoxOne) PushPointer(event);
        else penEventQueue->Push(event);
    };
    int left, top, right, bottom;
    if (PenPanel(left, top, right, bottom)) {
        push(PenEvent::PenDown(std::clamp(x, left, right), std::clamp(y, top, bottom)));
        return;
    }
    push(PenEvent::PenDown(
        std::min<int>(std::max<int>(x, 0), displayConfiguration.width),
        std::min<int>(std::max<int>(y, 0),
                      displayConfiguration.height + displayConfiguration.graffitiHeight)));
}

void SoC::PointerMove(int x, int y) {
    if (GetDeviceType() != deviceTypeGeofoxOne) return;
    auto event = PenEvent::PenDown(x, y);
    event.pointer = PenEvent::Pointer::move;
    PushPointer(event);
}

void SoC::PointerMenu(bool down) {
    if (GetDeviceType() != deviceTypeGeofoxOne && GetDeviceType() != deviceTypeHpJornada820) return;
    auto event = PenEvent::PenUp();
    event.pointer = PenEvent::Pointer::menu;
    event.penDown = down;
    PushPointer(event);
}

void SoC::PointerMoveBy(int dx, int dy) {
    if ((GetDeviceType() != deviceTypeGeofoxOne && GetDeviceType() != deviceTypeHpJornada820) || (!dx && !dy)) return;
    // Strokes not yet applied add up in one event, so a long drag can't push out a Touch edge.
    auto& queue = *penEventQueue;
    if (queue.GetSize() && queue.Newest().pointer == PenEvent::Pointer::moveBy) {
        queue.Newest().x += dx;
        queue.Newest().y += dy;
        return;
    }
    auto event = PenEvent::PenDown(dx, dy);
    event.pointer = PenEvent::Pointer::moveBy;
    PushPointer(event);
}

// The Geofox pointer's queue: when full, a move goes first, then the oldest Touch down and up pair
// together (one alone would leave Touch stuck), then the oldest event.
void SoC::PushPointer(const PenEvent& event) {
    auto& queue = *penEventQueue;
    if (queue.GetSize() == queue.Capacity()) {
        using P = PenEvent::Pointer;
        auto dropped = [&] {
            for (size_t i = 0; i < queue.GetSize(); ++i)
                if (queue.At(i).pointer == P::move || queue.At(i).pointer == P::moveBy) {
                    queue.Erase(i);
                    return true;
                }
            for (size_t i = 0; i + 1 < queue.GetSize(); ++i) {
                const auto &down = queue.At(i), &up = queue.At(i + 1);
                if (down.pointer == P::touch && down.penDown && up.pointer == P::touch && !up.penDown) {
                    queue.Erase(i + 1);
                    queue.Erase(i);
                    return true;
                }
            }
            return false;
        };
        if (!dropped()) queue.Pop();
    }
    queue.Push(event);
}

void SoC::PointerTouch(bool down) {
    if (GetDeviceType() != deviceTypeGeofoxOne && GetDeviceType() != deviceTypeHpJornada820) return;
    auto event = down ? PenEvent::PenDown(0, 0) : PenEvent::PenUp();
    event.pointer = PenEvent::Pointer::touch;
    PushPointer(event);
}

bool SoC::SpitzTabletKeyDown(unsigned index) {
    if (!deviceTypeIsZaurus5(GetDeviceType()) || index >= 5) return false;
    // Stock Qt sees five 96-pixel tablet keys just below the 480×640 LCD.
    penEventQueue->Push(PenEvent::PenDown(48 + 96 * index, spitzTabletKeyY));
    return true;
}

void SoC::PenUp() {
    if (GetDeviceType() == deviceTypeGeofoxOne) PushPointer(PenEvent::PenUp());
    else penEventQueue->Push(PenEvent::PenUp());
}

void SoC::SetFramebufferDirty(uint32_t pa, uint32_t size) {
    const uint32_t end = pa + size - 1;
    if (pa < framebufferAccessLowWatermark) framebufferAccessLowWatermark = pa;
    if (end > framebufferAccessHighWatermark) framebufferAccessHighWatermark = end;

    if (framebufferDirty) return;

    framebufferDirty = true;
    OnSetFramebufferDirty();
}

bool SoC::SetFramebuffer(uint32_t start, uint32_t size) {
    const bool tracked = SetFramebufferRange(start, size);
    WriteProtectFramebuffer();
    return tracked;
}

bool SoC::SetFramebufferRange(uint32_t start, uint32_t size) {
    const bool inSram = sramFb && size && start >= sramBase && start - sramBase + size <= sramSize;
    if (sramFb) {
        if (inSram) ramSetFramebuffer(sramFb, start, size);
        else ramSetNoFramebuffer(sramFb);
    }
    if (inSram) {
        ramSetNoFramebuffer(ram);
        return true;
    }
    if (size && (start < ramBase || start - ramBase + size > ramSize)) {
        fprintf(stderr, "framebuffer not in RAM\n");
        size = 0;
    }

    ramSetFramebuffer(ram, start, size);

    return size != 0;
}

void SoC::ClearFramebufferDirty() {
    framebufferAccessLowWatermark = ~0u;
    framebufferAccessHighWatermark = 0;

    framebufferDirty = false;
    WriteProtectFramebuffer();
}

void SoC::WriteProtectFramebuffer() {
    if (!cpu) return;
    for (ArmRam *r : {ram, sramFb}) {
        uint8_t *host;
        uint32_t size;
        if (r && ramFramebufferHost(r, &host, &size)) cpuWriteProtectHost(cpu, host, size);
    }
}

void SoC::Sleep() {
    if (sleeping || !OnSleep()) return;

    sleeping = true;
    cpuSetSleeping(cpu);

    // sleepAtTime = scheduler->GetTime();
    // printf("sleep\n");
}

void SoC::Wakeup(uint8_t wakeupSource) {
    if (!sleeping) return;
    sleeping = false;

    cpuWakeup(cpu);
    OnWakeup();

    // printf("wakeupt after %llu nsec from %u\n", scheduler->GetTime() - sleepAtTime,
    //        (int)wakeupSource);
}

void SoC::SetAudioQueue(struct AudioQueue *audioQueue) {
    this->audioQueue = audioQueue;

    OnSetAudioQueue(audioQueue);
}

void SoC::SetPcmOutputEnabled(bool pcmOutputEnabled) {
    if (audioQueue && pcmOutputEnabled) audioQueueClear(audioQueue);
    if (pcmOutputEnabled == pcmEnabled) return;

    pcmEnabled = pcmOutputEnabled;

    OnSetPcmOutputEnabled();
}

void SoC::SetPcmSuspended(bool pcmSuspended) {
    if (this->pcmSuspended == pcmSuspended) return;

    this->pcmSuspended = pcmSuspended;

    OnSetPcmSuspended();
}

Buffer SoC::GetRomData() { return rom ? Buffer{romGetSize(rom), romGetData(rom)} : Buffer{}; }

struct Buffer SoC::GetNandData() { return nand ? nandGetData(nand) : Buffer{0, nullptr}; }

struct Buffer SoC::GetNandDirtyPages() {
    return nand ? nandGetDirtyPages(nand) : Buffer{0, nullptr};
}

bool SoC::IsNandDirty() { return nand ? nandIsDirty(nand) : false; }

void SoC::SetNandDirty(bool isDirty) {
    if (nand) nandSetDirty(nand, isDirty);
}

Buffer SoC::GetMemoryData() { return {.size = bufferMemory.size, .data = bufferMemory.buffer}; }

Buffer SoC::GetMemoryDirtyPages() {
    return {.size = bufferMemory.dirtyPagesSize, .data = bufferMemory.dirtyPages};
}

struct Buffer SoC::GetSavestate() {
    return {.size = savestate->GetSize(), .data = savestate->GetBuffer()};
}

void SoC::SdInsert() {
    if (cardInserted || !sdCardInitialized()) return;
    cardInserted = true;

    OnSdInsert();
}

bool SoC::SdRemount() {
    if (!cardInserted) return false;

    if (!sdCardInitialized() || strncmp(cardId, sdCardGetId(), SD_CARD_ID_MAX_LEN) != 0) {
        OnSdEject();
        cardInserted = false;

        return false;
    } else {
        OnSdRemount();
    }

    return true;
}

void SoC::SdEject() {
    if (!cardInserted) return;
    cardInserted = false;

    OnSdEject();
}

bool SoC::IsPacePatched() { return pacePatch->enterPace; }

void SoC::HardReset() {
    // A Zire hard reset uses the power-on cause to invalidate the RAM store. The other Palms ask
    // "Erase all data?" when power is released after the Palm Powered logo, which shows about
    // 7.5 s into the boot, so power is held for 9 s. The T5 shows it about 20 s in, and the Treo 680 and Centro
    // build their OS in RAM for about 10 s before it. The LifeDrive's boot loader has its own erase menu, up within
    // 2 s (MinimumHz), and it takes no answer until power is let go.
    if (GetDeviceType() == deviceTypeZire31 || GetDeviceType() == deviceTypeZire72) RequestPowerOnReset();
    else JamKey(keyIdPower, GetDeviceType() == deviceTypePalmTungstenT5 ? 30'000 : GetDeviceType() == deviceTypePalmLifeDrive ? 3000 :
                              deviceTypeIsTreo6805(GetDeviceType()) ? 20'000 : 9000);
    Reset();
}

void SoC::Reset() {
    penEventQueue->Clear();
    keyEventQueue->Clear();
    powerPopped = false;
    penDown = false;
    if (audioQueue) audioQueueClear(audioQueue);
    framebufferAccessLowWatermark = 0;
    framebufferAccessHighWatermark = ~0u;
}
