#include "soc_HpLx.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <utility>

namespace {

constexpr uint64_t nsPerSecond = 1000000000;
constexpr uint64_t inputHoldMs = 100;
constexpr auto hostSlice = std::chrono::milliseconds(12);

bool isEnter(KeyId key) {
    // The 360LX keyboard art's Enter key.
    return key == keyIdSelect || key == keyIdKeyboard + 40;
}

}  // namespace

SocHpLx::SocHpLx(std::vector<uint8_t> rom, bool emulatedTime, bool fastEngine)
    : machine(HpLx::Board::spitfire, std::move(rom), false, true, fastEngine),
      emulatedTime(emulatedTime),
      pixels(HpLx::Machine::screenWidth * HpLx::Machine::screenHeight, 0xff000000) {
    ramSize = HpLx::Machine::ramBytes;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(GetDeviceType(), GetDisplayMode());
}

void SocHpLx::ClearInputAndFrame() {
    enterRelease = enterRepeat = penRelease = jamRelease = 0;
    enterDown = penHeld = false;
    ResetPendingFrame();
    SetFramebufferDirty();
}

void SocHpLx::Reset() {
    SoC::Reset();
    machine.softReset();
    ClearInputAndFrame();
}

void SocHpLx::HardReset() {
    SoC::Reset();
    machine.hardReset();
    ClearInputAndFrame();
}

bool SocHpLx::Save() {
    std::string why;
    if (machine.saveState(saved, why)) return true;
    std::cerr << "HP 360LX: save refused: " << why << '\n';
    return false;
}

bool SocHpLx::Load(size_t size, void* data) {
    if (!size && !data) return true;
    std::string why;
    if (!machine.loadState(static_cast<const uint8_t*>(data), size, why)) {
        std::cerr << "HP 360LX: state refused: " << why << '\n';
        return false;
    }
    SoC::Reset();
    ClearInputAndFrame();
    return true;
}

Buffer SocHpLx::GetRomData() {
    const auto& image = machine.romImage();
    return {image.size(), const_cast<uint8_t*>(image.data())};
}

uint64_t SocHpLx::GetTime() {
    return uint64_t(__uint128_t(machine.ticks()) * nsPerSecond / CoreHz());
}

std::string SocHpLx::StopText() const {
    const auto& fault = machine.soc().busFault();
    if (!fault) return {};
    char text[96];
    std::snprintf(text, sizeof(text), "unmapped %s%s at %08x (%u bytes)", fault->dma ? "DMA " : "",
                  fault->write ? "write" : "read", fault->address, fault->size);
    return text;
}

void SocHpLx::SetEnter(bool down) {
    if (enterDown == down) return;
    const uint64_t hold = CoreHz() / 1000 * inputHoldMs;
    if (down) enterRelease = machine.ticks() + hold;
    else enterRepeat = machine.ticks() + hold;
    machine.setEnter(down);
    enterDown = down;
}

void SocHpLx::JamKey(KeyId key, uint32_t durationMsec) {
    if (!isEnter(key)) return;
    SetEnter(true);
    jamRelease = machine.ticks() + CoreHz() / 1000 * std::max<uint32_t>(inputHoldMs, durationMsec);
}

void SocHpLx::PumpInput() {
    const uint64_t now = machine.ticks();
    if (jamRelease && now >= jamRelease) {
        jamRelease = 0;
        SetEnter(false);
    }
    while (keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        if (isEnter(event.key) && event.keyDown != enterDown) {
            if (now < (event.keyDown ? enterRepeat : enterRelease) || jamRelease) break;
            SetEnter(event.keyDown);
        }
        keyEventQueue->Pop();
    }

    while (penEventQueue->GetSize()) {
        const auto event = penEventQueue->Peek();
        if (!event.penDown && penHeld && now < penRelease) break;
        if (event.penDown && !penHeld) penRelease = now + CoreHz() / 1000 * inputHoldMs;
        machine.setPen(event.penDown, event.x, event.y);
        penHeld = event.penDown;
        penEventQueue->Pop();
    }
}

uint64_t SocHpLx::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (Halted() || !maxCycles || !cyclesPerSecond) return maxCycles;
    const uint64_t hz = CoreHz();
    const uint64_t start = machine.ticks();
    const auto requested = (__uint128_t(maxCycles) * hz + cyclesPerSecond - 1) / cyclesPerSecond;
    const auto deadline = std::chrono::steady_clock::now() + hostSlice;
    do {
        PumpInput();
        const auto sliceEnd = std::min<__uint128_t>(requested, machine.ticks() - start + hz / 1000);
        do {
            const auto budget = uint64_t(sliceEnd - (machine.ticks() - start));
            if (machine.step(budget, true) == Sh7707::Soc::Step::busFault) return maxCycles;
        } while (machine.ticks() - start < sliceEnd);
        machine.flushClocks();
        if (!emulatedTime && (HostInputPending() || std::chrono::steady_clock::now() >= deadline)) break;
    } while (machine.ticks() - start < requested);
    return uint64_t(std::min<__uint128_t>(maxCycles,
        (__uint128_t(machine.ticks() - start) * cyclesPerSecond + hz - 1) / hz));
}

uint32_t* SocHpLx::GetPendingFrame(uint32_t& firstDirtyLine, uint32_t& lastDirtyLine) {
    constexpr unsigned width = HpLx::Machine::screenWidth, height = HpLx::Machine::screenHeight;
    const bool visible = machine.screen(grey);
    for (unsigned y = 0; y < height; ++y) {
        bool changed = framebufferDirty;
        for (unsigned x = 0; x < width; ++x) {
            const size_t index = y * width + x;
            const uint32_t pixel = 0xff000000u | (visible ? uint32_t(grey[index]) * 0x010101 : 0);
            changed |= pixel != pixels[index];
            pixels[index] = pixel;
        }
        if (changed) {
            dirtyFirst = std::min(dirtyFirst, y);
            dirtyLast = std::max(dirtyLast, y);
        }
    }
    ClearFramebufferDirty();
    if (dirtyFirst == UINT32_MAX) return nullptr;
    firstDirtyLine = dirtyFirst;
    lastDirtyLine = dirtyLast;
    return pixels.data();
}

void SocHpLx::ResetPendingFrame() {
    dirtyFirst = UINT32_MAX;
    dirtyLast = 0;
}
