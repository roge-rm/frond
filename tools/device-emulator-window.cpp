#include "device-emulator-window.h"
#include "DeviceEmulatorKeys.h"

#include <SDL.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
#include <memory>

#include "DeviceControls.h"
#include "SdlMicrophone.h"
#include "device-emulator-audio.h"
#include "device_emulator_board.h"
#include "s3c2442_pen.h"

namespace deviceEmulator {
namespace {

struct HostKey {
    KeyId button = keyInvalid;
    uint8_t scan = 0;
    bool active() const { return button != keyInvalid || scan != 0; }
};

int windowError() {
    std::fprintf(stderr, "Device Emulator window: %s\n", SDL_GetError());
    return 1;
}

struct View {
    DeviceControlView controls;
    int width;
    int height;
    bool turned = false;

    explicit View(const ImageProfile& profile)
        : width(int(profile.width)), height(int(profile.height)) {
        const auto kind = profile.edition == Edition::standard ? DeviceEmulatorKind::smartphone
            : profile.model == Model::phone ? DeviceEmulatorKind::pocketPcPhone : DeviceEmulatorKind::pocketPc;
        controls.deviceEmulator = DeviceEmulatorSkin{kind, width, height};
    }

    SDL_Point dimensions() const {
        return turned ? SDL_Point{height, width} : SDL_Point{width, height};
    }

    const DeviceControlProfile& profile() const {
        return deviceControls(deviceTypeInvalid, controls);
    }

    SDL_Point resize(SDL_Renderer* renderer) {
        const auto lcd = dimensions();
        controls.deviceEmulator->screenWidth = lcd.x;
        controls.deviceEmulator->screenHeight = lcd.y;
        const auto size = deviceControlSize(profile(), lcd.x, lcd.y, controls);
        SDL_RenderSetLogicalSize(renderer, size.x, size.y);
        return size;
    }

    SDL_Point guestPoint(int x, int y) const {
        const auto lcd = dimensions();
        x = std::clamp(x, 0, lcd.x - 1);
        y = std::clamp(y, 0, lcd.y - 1);
        return turned ? SDL_Point{y, height - 1 - x} : SDL_Point{x, y};
    }
};

using Texture = std::unique_ptr<SDL_Texture, decltype(&SDL_DestroyTexture)>;

Texture makeStrip(SDL_Renderer* renderer, const View& view, DeviceKeyMask pressed) {
    const auto lcd = view.dimensions();
    const int stripHeight = deviceControlsHeight(view.profile(), lcd.x, view.controls);
    std::unique_ptr<SDL_Surface, decltype(&SDL_FreeSurface)> surface(
        SDL_CreateRGBSurfaceWithFormat(0, lcd.x, stripHeight, 32, SDL_PIXELFORMAT_RGBA32),
        SDL_FreeSurface);
    if (!surface) return {nullptr, SDL_DestroyTexture};
    {
        std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> software(
            SDL_CreateSoftwareRenderer(surface.get()), SDL_DestroyRenderer);
        if (!software) return {nullptr, SDL_DestroyTexture};
        drawDeviceControls(software.get(), view.profile(), lcd.x, 0, 1.f, pressed, view.controls);
        SDL_RenderPresent(software.get());
    }
    return {SDL_CreateTextureFromSurface(renderer, surface.get()), SDL_DestroyTexture};
}

class WindowAudio {
public:
    explicit WindowAudio(Board& board) : board(board), machine(board.machine()), source(microphone.Source()) {
        frames.reserve(1024);
        attachPcmOutput(machine, [](void* context, uint32_t frame) {
            static_cast<WindowAudio*>(context)->frames.push_back(SDL_SwapLE32(frame));
        }, this);
        microphone.awake = [this] { return !machine.asleep(); };
        machine.microphone = &source;
    }

    ~WindowAudio() {
        machine.pcmSink = {};
        machine.disarmMicrophone();
        if (playback) SDL_CloseAudioDevice(playback);
    }

    void toggleMicrophone() {
        if (armed) microphone.Disarm();
        else if (!machine.asleep()) armed = microphone.Arm();
        else return;
        const auto state = microphone.State();
        armed = state == "on";
        std::fprintf(stderr, "Microphone %s\n", state.c_str());
    }

    void deviceRemoved(SDL_AudioDeviceID id, bool capture) {
        if (capture) {
            microphone.Removed(id);
            armed = microphone.State() == "on";
        } else if (id == playback) {
            SDL_CloseAudioDevice(playback);
            playback = 0;
        }
    }

    bool microphoneArmed() const { return armed && !asleep; }

    void service() {
        if (machine.asleep()) {
            if (!asleep) {
                microphone.Suspend();
                if (playback) SDL_ClearQueuedAudio(playback);
            }
            asleep = true;
        } else {
            if (asleep) machine.microphone = &source;
            asleep = false;
            microphone.Service(board.microphoneDemand());
            armed = microphone.State() == "on";
            if (!frames.empty()) {
                const bool starting = !playback && !playbackFailed;
                if (starting) openPlayback();
                if (playback) {
                    uint32_t queued = SDL_GetQueuedAudioSize(playback);
                    // Limit stale sound if the host output stalls.
                    if (queued > S3c2442Machine::deviceEmulatorAudioRate * sizeof(uint32_t) / 6) {
                        SDL_ClearQueuedAudio(playback);
                        queued = 0;
                    }
                    // A video frame is longer than an audio callback period. Prime an empty queue.
                    static constexpr std::array<uint32_t, 1024> lead{};
                    if ((!queued && SDL_QueueAudio(playback, lead.data(), sizeof lead) != 0) ||
                        SDL_QueueAudio(playback, frames.data(), uint32_t(frames.size() * sizeof(frames[0]))) != 0) {
                        std::fprintf(stderr, "Speaker: %s\n", SDL_GetError());
                        SDL_CloseAudioDevice(playback);
                        playback = 0;
                        playbackFailed = true;
                    } else if (starting) {
                        SDL_PauseAudioDevice(playback, 0);
                    }
                }
            }
        }
        frames.clear();
    }

private:
    void openPlayback() {
        SDL_AudioSpec requested{};
        requested.freq = S3c2442Machine::deviceEmulatorAudioRate;
        requested.format = AUDIO_S16LSB;
        requested.channels = 2;
        requested.samples = 512;
        playback = SDL_OpenAudioDevice(nullptr, 0, &requested, nullptr, SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
        if (!playback) {
            std::fprintf(stderr, "Speaker: %s\n", SDL_GetError());
            playbackFailed = true;
        }
    }

    Board& board;
    S3c2442Machine& machine;
    SdlMicrophone microphone;
    AudioInputSource source;
    std::vector<uint32_t> frames;
    SDL_AudioDeviceID playback = 0;
    bool armed = false, asleep = false, playbackFailed = false;
};

int runWindow(Board& board, const ImageProfile& profile) {
    View view(profile);
    const bool smartphone = profile.edition == Edition::standard;
    const auto startSize = deviceControlSize(view.profile(), view.width, view.height, view.controls);
    std::unique_ptr<SDL_Window, decltype(&SDL_DestroyWindow)> window(
        SDL_CreateWindow("Microsoft Device Emulator", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                         startSize.x, startSize.y, SDL_WINDOW_RESIZABLE), SDL_DestroyWindow);
    if (!window) return windowError();
    std::unique_ptr<SDL_Renderer, decltype(&SDL_DestroyRenderer)> renderer(
        SDL_CreateRenderer(window.get(), -1, 0), SDL_DestroyRenderer);
    if (!renderer) return windowError();
    view.resize(renderer.get());

    Texture frame(nullptr, SDL_DestroyTexture), strip(nullptr, SDL_DestroyTexture);
    std::vector<uint32_t> pixels;
    std::string why;
    DeviceKeyMask pressed;
    std::array<unsigned, keyIdCount> held{};
    std::array<HostKey, SDL_NUM_SCANCODES> hostKeys{};
    std::array<unsigned, 128> heldScans{};
    HostKey pointerKey;
    std::deque<HostKey> pendingReleases;
    bool penDown = false;
    S3cPenPacer pen;
    std::string windowTitle;
    std::puts("F7 toggles AC, F8/F9 change battery level, F10 cycles audio routes, F11 toggles microphone, F12 rotates, Ctrl+F12 reconnects ActiveSync.");

    const auto send = [&](HostKey host, bool down) {
        return host.button != keyInvalid ? board.setKey(host.button, down) : board.setScanCode(host.scan, down);
    };
    const auto sendHostKey = [&](HostKey host, bool down) {
        if (!host.active()) return false;
        auto& count = host.button != keyInvalid ? held[host.button] : heldScans[host.scan];
        const bool power = host.button == keyIdPower;
        if (down) {
            // The SPI keyboard may be disabled or its FIFO full. Only track accepted presses.
            if (count == 0 && ((!power && !pendingReleases.empty()) || !send(host, true))) return false;
            if (count++ != 0) return true;
        } else {
            if (count == 0 || --count != 0) return true;
            // Each accepted press gets a release. New SPI presses wait while these are pending.
            if ((!power && !pendingReleases.empty()) || !send(host, false)) pendingReleases.push_back(host);
        }
        if (host.button != keyInvalid) {
            if (down) pressed |= deviceKeyBit(host.button);
            else pressed &= ~deviceKeyBit(host.button);
            strip.reset();
        }
        return true;
    };
    const auto queuePen = [&](bool down, int x, int y, Uint32 timestamp) {
        const auto guest = view.guestPoint(x, y);
        pen.push(down, guest.x, guest.y, uint64_t(timestamp) * 1'000'000);
    };
    const auto releasePointer = [&](Uint32 timestamp) {
        if (penDown) queuePen(false, 0, 0, timestamp);
        penDown = false;
        sendHostKey(pointerKey, false);
        pointerKey = {};
    };

    auto& machine = board.machine();
    WindowAudio audio(board);
    const uint64_t started = SDL_GetTicks64();
    const uint64_t startNs = machine.nanoseconds();
    uint64_t nextFrame = started;
    while (true) {
        while (!pendingReleases.empty() && send(pendingReleases.front(), false))
            pendingReleases.pop_front();
        SDL_Event event;
        // Advance the guest between pointer or key edges so they cannot collapse into one sample.
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) return 0;
            if (event.type == SDL_AUDIODEVICEREMOVED)
                audio.deviceRemoved(event.adevice.which, event.adevice.iscapture != 0);
            if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                releasePointer(event.common.timestamp);
                for (auto& host : hostKeys) {
                    sendHostKey(host, false);
                    host = {};
                }
                break;
            }
            if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
                if (event.key.repeat) continue;
                const bool down = event.type == SDL_KEYDOWN;
                const auto key = event.key.keysym.sym;
                if (key >= SDLK_F7 && key <= SDLK_F10) {
                    if (!down) continue;
                    if (key == SDLK_F10) {
                        board.setAudioRoute(uint8_t((board.audioRoute() + 1) & 7));
                    } else {
                        auto battery = board.battery();
                        if (key == SDLK_F7) battery.charging = !battery.charging;
                        else {
                            const int step = key == SDLK_F8 ? -10 : 10;
                            battery.percent = unsigned(std::clamp(int(battery.Percent()) + step, 0, 100));
                            battery.mode = BatteryPower::Mode::level;
                        }
                        board.setBattery(battery);
                    }
                    continue;
                }
                if (key == SDLK_F11) {
                    if (down) audio.toggleMicrophone();
                    continue;
                }
                if (key == SDLK_F12 && (event.key.keysym.mod & KMOD_CTRL)) {
                    std::string why;
                    if (down && !board.reconnectActiveSync(why)) std::fprintf(stderr, "%s\n", why.c_str());
                    continue;
                }
                if (down && key == SDLK_F12) {
                    releasePointer(event.common.timestamp);
                    view.turned = !view.turned;
                    const auto size = view.resize(renderer.get());
                    SDL_SetWindowSize(window.get(), size.x, size.y);
                    strip.reset();
                    continue;
                }
                const auto scancode = event.key.keysym.scancode;
                if (scancode <= SDL_SCANCODE_UNKNOWN || scancode >= SDL_NUM_SCANCODES) continue;
                auto& host = hostKeys[scancode];
                if (down) {
                    if (host.active()) continue;
                    const auto code = event.key.keysym.sym;
                    host.button = windowKey(code, smartphone);
                    if (host.button == keyInvalid) host.scan = typingScan(code);
                }
                if (!sendHostKey(host, down) || !down) host = {};
                break;
            }
            if (event.type == SDL_MOUSEBUTTONDOWN && event.button.button == SDL_BUTTON_LEFT) {
                if (penDown || pointerKey.active()) continue;
                const auto lcd = view.dimensions();
                const auto x = event.button.x, y = event.button.y;
                if (!smartphone && x >= 0 && x < lcd.x && y >= 0 && y < lcd.y) {
                    penDown = true;
                    queuePen(true, x, y, event.button.timestamp);
                } else {
                    const HostKey hit{deviceControlAt(view.profile(), lcd.x, lcd.y, x, y, view.controls)};
                    if (sendHostKey(hit, true)) pointerKey = hit;
                }
                break;
            }
            if (event.type == SDL_MOUSEBUTTONUP && event.button.button == SDL_BUTTON_LEFT) {
                releasePointer(event.common.timestamp);
                break;
            }
            if (event.type == SDL_MOUSEMOTION && penDown)
                queuePen(true, event.motion.x, event.motion.y, event.motion.timestamp);
        }

        const uint64_t now = SDL_GetTicks64();
        if (now >= nextFrame) {
            audio.service();
            const unsigned route = board.audioRoute();
            std::string title = "Microsoft Device Emulator  |  " + std::to_string(board.battery().Percent()) +
                                (board.battery().ExternalPower() ? "% (AC)" : "% (battery)");
            if (route & 1) title += "  Car kit";
            if (route & 2) title += "  Headset";
            if (route & 4) title += "  Speaker";
            if (audio.microphoneArmed()) title += "  Mic on";
            if (title != windowTitle) {
                SDL_SetWindowTitle(window.get(), title.c_str());
                windowTitle = std::move(title);
            }

            unsigned width = 0, height = 0;
            const bool screen = board.screen(pixels, width, height, why);
            if (screen && (!frame || int(width) != view.width || int(height) != view.height)) {
                view.width = int(width);
                view.height = int(height);
                frame.reset(SDL_CreateTexture(renderer.get(), SDL_PIXELFORMAT_RGB888,
                                              SDL_TEXTUREACCESS_STREAMING, view.width, view.height));
                if (!frame) return windowError();
                view.resize(renderer.get());
                strip.reset();
            }
            const auto lcd = view.dimensions();
            SDL_SetRenderDrawColor(renderer.get(), 0, 0, 0, 255);
            SDL_RenderClear(renderer.get());
            if (screen && machine.backlightLevel() > 0) {
                const SDL_Rect dest{view.turned ? lcd.x : 0, 0, view.width, view.height};
                const SDL_Point origin{0, 0};
                if (SDL_UpdateTexture(frame.get(), nullptr, pixels.data(), view.width * sizeof(uint32_t)) != 0 ||
                    SDL_RenderCopyEx(renderer.get(), frame.get(), nullptr, &dest,
                                     view.turned ? 90 : 0, &origin, SDL_FLIP_NONE) != 0)
                    return windowError();
            }
            if (!strip) strip = makeStrip(renderer.get(), view, pressed);
            if (!strip) return windowError();
            const SDL_Rect dest{0, lcd.y, lcd.x, deviceControlsHeight(view.profile(), lcd.x, view.controls)};
            SDL_RenderCopy(renderer.get(), strip.get(), nullptr, &dest);
            const auto leds = board.notificationLeds();
            if (leds[0]) {
                SDL_SetRenderDrawColor(renderer.get(), 102, 226, 114, 255);
                const SDL_Rect indicator{4, lcd.y + 3, 7, 3};
                SDL_RenderFillRect(renderer.get(), &indicator);
            }
            if (board.vibrating()) {
                SDL_SetRenderDrawColor(renderer.get(), 248, 180, 77, 255);
                const SDL_Rect indicator{lcd.x - 11, lcd.y + 3, 7, 3};
                SDL_RenderFillRect(renderer.get(), &indicator);
            }
            SDL_RenderPresent(renderer.get());
            nextFrame = now + 16;
        }

        const auto guestNs = machine.nanoseconds() - startNs;
        const auto wallNs = (now - started) * 1'000'000;
        if (guestNs > wallNs) SDL_Delay(Uint32((guestNs - wallNs) / 1'000'000));
        pen.pump(machine.nanoseconds(), [&](bool down, uint16_t x, uint16_t y) { board.setStylus(down, x, y); });
        const auto stop = machine.run(250'000);
        if (stop != S3c2442Stop::budget) {
            std::fprintf(stderr, "Device Emulator: %s\n", machine.stopText().c_str());
            return 1;
        }
    }
}

}  // namespace

int RunWindow(Board& board, const ImageProfile& profile) {
    if (SDL_Init(SDL_INIT_VIDEO) != 0) return windowError();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) std::fprintf(stderr, "Audio: %s\n", SDL_GetError());
    const int result = runWindow(board, profile);
    SDL_Quit();
    return result;
}

}  // namespace deviceEmulator
