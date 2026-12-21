#include "JornadaSoc.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>

#include "JornadaKeyboardMapping.h"
#include "audio_queue.h"
#include "device_profile5.h"
#include "jornada720_board.h"
#include "jornada720_image.h"
#include "jornada820_board.h"
#include "jornada820_image.h"

namespace {

uint32_t panelPixel(uint16_t rgb, unsigned backlight, int contrast) {
    const unsigned red = rgb >> 11, green = (rgb >> 5) & 63, blue = rgb & 31;
    // Approximate the LCD under room light with the backlight off.
    const int light = 48 + (backlight ? std::max(1u, backlight * 207 / 255) : 0);
    const int slope = 256 + 2 * std::clamp(contrast, -64, 64);
    const auto channel = [light, slope](int value) {
        return unsigned(std::clamp(128 + (value - 128) * slope / 256, 0, 255) * light / 255);
    };
    return 0xff000000u | channel((red << 3) | (red >> 2)) |
           (channel((green << 2) | (green >> 4)) << 8) | (channel((blue << 3) | (blue >> 2)) << 16);
}

}  // namespace

std::unique_ptr<JornadaSoc> JornadaSoc::Create(DeviceType5 device, std::vector<uint8_t> firmware,
                                               uint32_t rtcStart, bool allowOther, std::string& error) {
    std::unique_ptr<Sa1110WinCeMachine> machine;
    bool anyFirmware = false;
    if (device == deviceTypeHpJornada820) {
        machine = Jornada820Board::create(firmware, error);
    } else if (jornada720Keyboard(device)) {
        std::vector<uint8_t> extracted;
        auto status = jornada720Image::Inspect(firmware.data(), firmware.size(), false, &extracted);
        anyFirmware = status == jornada720Image::Status::otherFirmware && allowOther;
        if (anyFirmware) status = jornada720Image::Inspect(firmware.data(), firmware.size(), true, &extracted);
        if (status != jornada720Image::Status::accepted) {
            error = jornada720Image::Error(status);
            return nullptr;
        }
        if (!extracted.empty()) firmware.swap(extracted);
        machine = Jornada720Board::create(firmware, deviceProfile5(device)->minRam >> 20, error);
    } else {
        error = "Choose an HP Jornada 720, 728 or 820.";
        return nullptr;
    }
    if (!machine) return nullptr;
    if (rtcStart) machine->hardReset(rtcStart);
    auto soc = std::unique_ptr<JornadaSoc>(new JornadaSoc(device, std::move(firmware), std::move(machine)));
    soc->SetAnyFirmware(anyFirmware);
    return soc;
}

JornadaSoc::JornadaSoc(DeviceType5 device, std::vector<uint8_t> firmware, std::unique_ptr<Sa1110WinCeMachine> machine)
    : device(device), firmware(std::move(firmware)), machine(std::move(machine)) {
    ramSize = deviceProfile5(device)->minRam;
    displayConfiguration = deviceConfigurationDisplayConfigForDevice(device, GetDisplayMode());
    this->machine->board().setAudioOutput([this](uint32_t frame) { PushAudio(frame); });
    if (Is820()) Board820().bindCardStore(JornadaCards::compactFlash, sdCardStore(1));
    else Board720().bindCardStore(JornadaCards::compactFlash, sdCardStore(1));
    SetBattery(battery);
}

JornadaSoc::~JornadaSoc() {
    if (capture) std::fclose(capture);
}

Jornada720Board& JornadaSoc::Board720() { return static_cast<Jornada720Board&>(machine->board()); }
Jornada820Board& JornadaSoc::Board820() { return static_cast<Jornada820Board&>(machine->board()); }

DisplayMode JornadaSoc::GetDisplayMode() { return deviceProfile5(device)->defaultDisplay; }

bool JornadaSoc::PowerSleeping() const { return machine->peripherals().sleeping(); }

void JornadaSoc::ForwardClock(uint64_t seconds) { machine->peripherals().forwardClock(seconds); }

bool JornadaSoc::SetBattery(const BatteryPower& value) {
    battery = value;
    if (Is820()) Board820().setBattery(value);
    else Board720().setBattery(value);
    return true;
}

SoC::Attention JornadaSoc::GuestAttention() {
    if (Is820()) return {};
    const auto mode = Board720().alarmLedMode();
    const bool lit = mode == Jornada720Board::AlarmLed::on ||
                     (mode == Jornada720Board::AlarmLed::blink && (GetTime() / 500'000'000) % 2 == 0);
    return {0, false, lit};
}

bool JornadaSoc::SetAlarmButton(bool down) { return !Is820() && Board720().setAlarmButton(down); }

bool JornadaSoc::HeadphonesSupported() const { return !Is820(); }

bool JornadaSoc::SetHeadphones(bool inserted) {
    if (!HeadphonesSupported()) return false;
    headphones = inserted;
    Board720().setHeadphones(inserted);
    return true;
}

bool JornadaSoc::InsertCompactFlash(bool writeProtected) {
    constexpr unsigned slot = JornadaCards::compactFlash;
    auto& store = sdCardStore(1);
    return Is820() ? Board820().insertCard(slot, store, writeProtected)
                   : Board720().insertCard(slot, store, writeProtected);
}

void JornadaSoc::EjectCompactFlash() {
    constexpr unsigned slot = JornadaCards::compactFlash;
    if (Is820()) Board820().ejectCard(slot);
    else Board720().ejectCard(slot);
}

bool JornadaSoc::CompactFlashInserted() const {
    constexpr unsigned slot = JornadaCards::compactFlash;
    const auto type = Is820() ? static_cast<const Jornada820Board&>(machine->board()).cardType(slot)
                             : static_cast<const Jornada720Board&>(machine->board()).cardType(slot);
    return type == JornadaCards::Type::storage;
}

void JornadaSoc::SetCompactFlashSwapOnLoad(bool allow) {
    if (Is820()) Board820().allowCompactFlashSwap(allow);
    else Board720().allowCompactFlashSwap(allow);
}

bool JornadaSoc::SetPcCard(const std::string& mode) {
    constexpr unsigned slot = JornadaCards::pcCard;
    if (mode == "off") {
        if (Is820()) Board820().ejectCard(slot);
        else Board720().ejectCard(slot);
        return true;
    }
    if (mode != "modem" && mode != "ethernet") return false;
    const auto wanted = mode == "modem" ? JornadaCards::Type::modem : JornadaCards::Type::ethernet;
    const auto present = Is820() ? Board820().cardType(slot) : Board720().cardType(slot);
    if (present == wanted) return true;
    if (present != JornadaCards::Type::empty) return false;
    return Is820() ? Board820().insertPcCard(wanted) : Board720().insertPcCard(wanted);
}

std::string JornadaSoc::PcCardState() {
    constexpr unsigned slot = JornadaCards::pcCard;
    return Is820() ? Board820().cardDescription(slot) : Board720().cardDescription(slot);
}

bool JornadaSoc::SetUsbMouse(bool attached) {
    if (!Is820() || !Board820().attachUsbMouse(attached)) return false;
    if (attached && !usbMouse) Board820().movePointer(0, 0, false, false);
    usbMouse = attached;
    return true;
}

std::string JornadaSoc::UsbMouseState() {
    return Is820() ? Board820().usbMouseStatus() : "off";
}

void JornadaSoc::Reset() {
    machine->softReset();
    StateChanged(false);
}

void JornadaSoc::HardReset() {
    machine->hardReset(machine->peripherals().rtcSeconds());
    StateChanged(false);
}

void JornadaSoc::StateChanged(bool loaded) {
    halted = false;
    if (!RestoringCheckpoint()) {
        SoC::Reset();
        powerHeld = false;
        input = {};
        if (loaded) {
            // A reopened machine has no host keys or pointer buttons held.
            input.releaseFrom = 0;
            if (Is820()) input.releasePointer = true;
            else {
                Board720().setPen(0, 0, false);
                SetAlarmButton(false);
            }
        }
        SetBattery(battery);
        if (HeadphonesSupported()) Board720().setHeadphones(headphones);
        SetMicrophoneSource(nullptr);
    }
    redraw = true;
    ResetPendingFrame();
}

bool JornadaSoc::Save() {
    if (halted) return false;
    std::string error;
    if (machine->saveState(saved, error)) return true;
    std::cerr << deviceProfile5(device)->displayName << ": " << error << '\n';
    return false;
}

bool JornadaSoc::Load(size_t size, void* bytes) {
    if (!size) return true;
    std::string error;
    if (!machine->loadState(static_cast<const uint8_t*>(bytes), size, error)) {
        std::cerr << deviceProfile5(device)->displayName << ": " << error << '\n';
        return false;
    }
    StateChanged(true);
    return true;
}

std::function<void()> JornadaSoc::CapturePeripheralInput() {
    return [this, original = input] { input = original; };
}

bool JornadaSoc::SetScan(unsigned scan, bool down) {
    return Is820() ? Board820().setKey(uint8_t(scan), down) : Board720().setKey(scan, down);
}

void JornadaSoc::JamKey(KeyId key, uint32_t durationMsec) {
    const unsigned scan = jornadaScanForKey(key, Is820());
    if (!scan || !SetScan(scan, true)) return;
    const uint64_t until = GetTime() + uint64_t(durationMsec) * 1'000'000;
    for (auto& jam : input.jams) {
        if (jam.scan == scan) {
            jam.until = std::max(jam.until, until);
            return;
        }
    }
    input.jams.push_back({scan, until});
}

void JornadaSoc::PumpInput() {
    while (input.releaseFrom < input.keys.size() && SetScan(input.releaseFrom, false)) ++input.releaseFrom;
    const auto released = std::remove_if(input.jams.begin(), input.jams.end(), [&](const Jam& jam) {
        return jam.until <= GetTime() && (input.keys[jam.scan] || SetScan(jam.scan, false));
    });
    input.jams.erase(released, input.jams.end());
    while (input.releaseFrom == input.keys.size() && keyEventQueue->GetSize()) {
        const auto event = keyEventQueue->Peek();
        if (Is820() && (event.key == jornada820PointerLeft || event.key == jornada820PointerRight)) {
            if (event.key == jornada820PointerLeft) PointerTouch(event.keyDown);
            else PointerMenu(event.keyDown);
            keyEventQueue->Pop();
            continue;
        }
        const unsigned scan = jornadaScanForKey(event.key, Is820());
        if (scan) {
            const bool jammed = std::any_of(input.jams.begin(), input.jams.end(),
                                            [scan](const Jam& jam) { return jam.scan == scan; });
            if (!SetScan(scan, jammed || event.keyDown)) break;
            input.keys[scan] = event.keyDown;
        }
        keyEventQueue->Pop();
    }
    if (Is820()) PumpPointer();
    else PumpPen();
}

void JornadaSoc::PumpPen() {
    constexpr uint64_t minimumHold = 20'000'000;
    const uint64_t now = GetTime();
    while (penEventQueue->GetSize()) {
        const auto event = penEventQueue->Peek();
        if (event.penDown) {
            input.x = std::clamp(event.x, 0, int(displayConfiguration.width) - 1);
            input.y = std::clamp(event.y, 0, int(displayConfiguration.height) - 1);
            if (!input.penDown) input.penDownAt = now;
        } else if (input.penDown && now - input.penDownAt < minimumHold) break;
        if (!Board720().setPen(input.x, input.y, event.penDown)) break;
        input.penDown = event.penDown;
        penEventQueue->Pop();
    }
}

void JornadaSoc::PumpPointer() {
    using Kind = PenEvent::Pointer;
    auto& board = Board820();
    const auto move = [&](int dx, int dy, bool left, bool right) {
        return usbMouse ? board.moveUsbMouse(dx, dy, unsigned(left) | (unsigned(right) << 1))
                        : board.movePointer(dx, dy, left, right);
    };
    if (input.releasePointer) {
        if (!move(0, 0, false, false)) return;
        input.releasePointer = false;
    }
    while (penEventQueue->GetSize()) {
        auto& event = penEventQueue->At(0);
        if (event.pointer == Kind::moveBy) {
            const int dx = std::clamp(event.x, -127, 127), dy = std::clamp(event.y, -127, 127);
            if (!move(dx, dy, input.left, input.right)) break;
            event.x -= dx;
            event.y -= dy;
            if (event.x || event.y) continue;
        } else if (event.pointer == Kind::touch || event.pointer == Kind::menu) {
            const bool left = event.pointer == Kind::touch ? event.penDown : input.left;
            const bool right = event.pointer == Kind::menu ? event.penDown : input.right;
            if (!move(0, 0, left, right)) break;
            input.left = left;
            input.right = right;
        }
        penEventQueue->Pop();
    }
}

uint64_t JornadaSoc::Run(uint64_t maxCycles, uint64_t cyclesPerSecond) {
    if (!maxCycles || !cyclesPerSecond || halted) return maxCycles;
    // The scheduler budgets physical CPU clocks. The machine advances its peripherals at the guest clock.
    const uint64_t before = machine->cycles();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(12);
    do {
        const bool wasAsleep = PowerSleeping();
        PumpInput();
        const uint64_t left = maxCycles - (machine->cycles() - before);
        const auto stop = machine->run(std::min(left, CoreHz() / 1000));
        if (wasAsleep && !PowerSleeping()) ++wakes;
        if (!wasAsleep && PowerSleeping()) SetMicrophoneSource(nullptr);
        if (stop == WinStop::idleNoWake) return maxCycles;
        if (stop != WinStop::budget) {
            halted = true;
            SetMicrophoneSource(nullptr);
            return maxCycles;
        }
    } while (machine->cycles() - before < maxCycles &&
             (!hostTimeLimit || (!HostInputPending() && std::chrono::steady_clock::now() < deadline)));
    return machine->cycles() - before;
}

bool JornadaSoc::LcdEnabled() {
    return !PowerSleeping() && machine->board().lcdPowered() &&
           (!Is820() || machine->peripherals().lcdEnabled());
}

uint32_t* JornadaSoc::GetPendingFrame(uint32_t& first, uint32_t& last) {
    const uint64_t now = GetTime();
    const bool panelOn = LcdEnabled();
    const unsigned backlight = Is820() ? Board820().backlightLevel() : Board720().backlightLevel();
    const int contrast = Is820() ? Board820().panelContrast() : Board720().panelContrast();
    const bool panelChanged = panelOn != panelWasOn || backlight != lastBacklight || contrast != lastContrast;
    if (redraw || panelChanged || now >= nextFrame) {
        nextFrame = now + 16'666'667;
        const unsigned width = displayConfiguration.width, height = displayConfiguration.height;
        const size_t size = size_t(width) * height;
        if (screen.size() != size) {
            screen.resize(size);
            pixels.resize(size);
        }
        if (panelOn && Is820()) {
            Sa11x0::Frame lcd;
            if (machine->lcdFrame(lcd) && lcd.width == width && lcd.height == height) scan = std::move(lcd.rgb565);
            else scan.assign(size, 0);
        } else if (panelOn) Board720().frame(scan);
        else scan.assign(size, 0);
        for (unsigned y = 0; y < height; ++y) {
            const size_t offset = size_t(y) * width;
            const auto* row = scan.data() + offset;
            if (!redraw && !panelChanged && std::equal(row, row + width, screen.data() + offset)) continue;
            std::transform(row, row + width, pixels.data() + offset, [=](uint16_t pixel) {
                return panelOn ? panelPixel(pixel, backlight, contrast) : 0xff000000u;
            });
            dirtyFirst = std::min(dirtyFirst, y);
            dirtyLast = std::max(dirtyLast, y);
        }
        screen.swap(scan);
        panelWasOn = panelOn;
        lastBacklight = backlight;
        lastContrast = contrast;
        redraw = false;
        ClearFramebufferDirty();
    }
    if (dirtyFirst > dirtyLast) return nullptr;
    first = dirtyFirst;
    last = dirtyLast;
    return pixels.data();
}

void JornadaSoc::ResetPendingFrame() {
    dirtyFirst = UINT32_MAX;
    dirtyLast = 0;
}

AudioInputDemand JornadaSoc::MicrophoneDemand() {
    return halted ? AudioInputDemand{} : machine->board().audioInputDemand();
}

void JornadaSoc::SetMicrophoneSource(const AudioInputSource* source) {
    if (microphone == source) return;
    const auto* previous = microphone;
    microphone = source;
    machine->board().setAudioInput(source);
    if (previous && previous->disarm) previous->disarm(previous->context);
}

void JornadaSoc::PushAudio(uint32_t frame) {
    if (audioQueue && pcmEnabled && !pcmSuspended && !audioFenced) audioQueuePush(audioQueue, frame);
    if (!capture || std::fwrite(&frame, sizeof(frame), 1, capture) != 1) return;
    ++captureFrames;
    const unsigned peak = std::max(std::abs(int(int16_t(frame))), std::abs(int(int16_t(frame >> 16))));
    if (peak) ++captureLoud;
    capturePeak = std::max(capturePeak, peak);
}

bool JornadaSoc::SetPcmCapture(const std::string& path) {
    if (capture) std::fclose(capture);
    capture = path.empty() ? nullptr : std::fopen(path.c_str(), "wb");
    captureFrames = captureLoud = capturePeak = 0;
    return path.empty() || capture;
}

std::string JornadaSoc::PcmCaptureSummary() const {
    return std::to_string(captureFrames) + " frames, " + std::to_string(captureLoud) + " not silent, peak " +
           std::to_string(capturePeak);
}
