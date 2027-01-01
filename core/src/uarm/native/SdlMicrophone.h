#ifndef FROND_SDL_MICROPHONE_H
#define FROND_SDL_MICROPHONE_H
#include <SDL.h>
#include <array>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <functional>
#include <chrono>
#include <mutex>
#include <string>
#include "../uarm/audio_input.h"

// Callback frames are mono signed16 at 48 kHz. The emulator never waits for input.
// A fixed 250 ms ring drops oldest frames on overflow. Guest time consumes at its
// declared rate, with zero on underrun; no correction changes the guest clock.
class MicrophoneQueue {
public:
    static constexpr size_t capacity = 12000;
    void Fence(bool value) { std::lock_guard<std::mutex> lock(mutex); fenced = value; }
    void Configure(const AudioInputDemand& d) {
        std::lock_guard<std::mutex> lock(mutex);
        if (fenced) return;
        if (active != d.active || route != d.route || numerator != d.rateNumerator || denominator != d.rateDenominator) {
            Clear(); ++generation; active = d.active; route = d.route; numerator = d.rateNumerator; denominator = d.rateDenominator;
            // 48-tap windowed sinc, cutoff follows the lower Nyquist frequency.
            const double rate = denominator ? double(numerator) / denominator : 0;
            const double cutoff = std::min(0.45, rate / 48000 * 0.45);
            double sum = 0;
            for (size_t i = 0; i < filter.size(); ++i) {
                const double x = double(i) - 23.5;
                filter[i] = std::sin(2 * 3.141592653589793 * cutoff * x) / (3.141592653589793 * x) *
                            (0.54 - 0.46 * std::cos(2 * 3.141592653589793 * i / 47));
                sum += filter[i];
            }
            if (sum) for (auto& c : filter) c /= sum;
        }
    }
    void Reset() {
        std::lock_guard<std::mutex> lock(mutex);
        Clear(); active = false; fenced = false; ++generation;
    }
    void Publish(const int16_t* input, size_t frames, uint64_t expectedGeneration) {
        std::lock_guard<std::mutex> lock(mutex);
        if (fenced || !active || expectedGeneration != generation) return;
        for (size_t i = 0; i < frames; ++i) {
            if (count == capacity) { read = (read + 1) % capacity; --count; ++dropped; }
            samples[(read + count) % capacity] = input[i]; ++count;
        }
    }
    int16_t Pull(AudioInputRoute requestedRoute, uint32_t n, uint32_t d) {
        std::lock_guard<std::mutex> lock(mutex);
        if (fenced || !active || requestedRoute != route || n != numerator || d != denominator || !n || !d) return 0;
        // Linear interpolation follows the anti-alias filter. Phase is in host frames.
        const size_t consumed = size_t(phase);
        if (count < consumed + 2) { Clear(); ++underruns; return 0; }
        for (size_t i = 0; i < consumed; ++i) {
            history[historyAt] = samples[read]; historyAt = (historyAt + 1) % history.size();
            read = (read + 1) % capacity; --count;
        }
        phase -= consumed;
        double current = 0, next = 0;
        for (size_t j = 0; j < filter.size(); ++j) {
            current += filter[j] * history[(historyAt + j) % history.size()];
            next += filter[j] * (j + 1 == filter.size() ? samples[read] : history[(historyAt + j + 1) % history.size()]);
        }
        const double value = current * (1 - phase) + next * phase;
        phase += 48000.0 * d / n;
        return int16_t(std::round(std::clamp(value, -32768.0, 32767.0)));
    }
    uint64_t Generation() const { std::lock_guard<std::mutex> lock(mutex); return generation; }
    size_t Pending() const { std::lock_guard<std::mutex> lock(mutex); return count; }
    uint64_t Dropped() const { std::lock_guard<std::mutex> lock(mutex); return dropped; }
    uint64_t Underruns() const { std::lock_guard<std::mutex> lock(mutex); return underruns; }
private:
    void Clear() { read = count = historyAt = 0; phase = 0; history.fill(0); }
    mutable std::mutex mutex;
    std::array<double, capacity> samples{};
    std::array<double, 48> filter{}, history{};
    size_t read{}, count{}, historyAt{};
    double phase{};
    bool active{}, fenced{};
    AudioInputRoute route{};
    uint32_t numerator{}, denominator{};
    uint64_t generation{}, dropped{}, underruns{};
};

class SdlMicrophone {
public:
    ~SdlMicrophone() {
        Shutdown();
        if (detach) detach();
    }
    std::function<void()> detach;
    std::function<bool()> prepare;
    std::function<bool()> awake;

    // The emulator attaches the source. Only the SDL pump opens and closes capture.
    bool Arm(uint64_t expectedEpoch = UINT64_MAX) {
        const auto start = Epoch();
        preparing = true;
        const bool ready = !prepare || prepare();
        preparing = false;
        std::lock_guard lock(mutex);
        if (start != epoch || (expectedEpoch != UINT64_MAX && expectedEpoch != epoch)) return false;
        Stop();
        error.clear();
        if (!ready) error = "Wake the device to enable capture";
        else if (background) error = "Return to the device to enable capture";
        else armed = wanted = true;
        return armed;
    }
    void Disarm() { Close(false); }
    void Suspend() { Close(true); }
    uint64_t Epoch() const { std::lock_guard lock(mutex); return epoch; }
    bool ArmOnForeground(uint64_t expectedEpoch) {
        std::lock_guard lock(mutex);
        if (expectedEpoch != epoch) return false;
        pendingArm = true;
        return true;
    }
    // SDL events may arrive during a slow open. Invalidate the handle before returning.
    void AppEventOnDeviceThread(uint32_t type) {
        std::lock_guard lock(mutex);
        if (type == SDL_APP_WILLENTERBACKGROUND) {
            background = true;
            ++epoch;
            Stop();
        } else if (type == SDL_APP_DIDENTERFOREGROUND) background = false;
    }
    void Removed(SDL_AudioDeviceID id) {
        std::lock_guard lock(mutex);
        if (device && deviceGeneration == generation && device == id) {
            ++epoch;
            Stop();
            error = "Capture device disconnected";
        }
    }
    void Shutdown() {
        Disarm();
        PumpCapture();
    }
    // Wake a sleeping SDL pump once when recording starts.
    bool Service(const AudioInputDemand& demand) {
        std::unique_lock lock(mutex);
        if (background) return false;
        if (pendingArm || (wanted && !armed && awake && awake())) {
            const auto request = epoch;
            pendingArm = false;
            lock.unlock();
            Arm(request);
            lock.lock();
        }
        if (!armed) return false;
        queue.Configure(demand);
        if (demand.fenced) return false;
        const bool active = demand.active && demand.rateNumerator && demand.rateDenominator;
        if (active == recording) return false;
        recording = active;
        if (!recording) idleUntil = Clock::now() + std::chrono::milliseconds(1500);
        return recording;
    }
    std::string State() const {
        std::lock_guard lock(mutex);
        return armed ? "on" : error.empty() ? "off" : "off " + error;
    }
    size_t Pending() const { return queue.Pending(); }
    uint64_t Dropped() const { return queue.Dropped(); }
    uint64_t Underruns() const { return queue.Underruns(); }
    AudioInputSource Source() {
        return {this, [](void* p, AudioInputRoute r, uint32_t n, uint32_t d) {
                    return static_cast<SdlMicrophone*>(p)->queue.Pull(r, n, d); },
                [](void* p, bool f) { static_cast<SdlMicrophone*>(p)->queue.Fence(f); },
                [](void* p) { static_cast<SdlMicrophone*>(p)->Close(true); }};
    }
private:
    static void Callback(void* p, uint8_t* stream, int bytes) {
        auto& self = *static_cast<SdlMicrophone*>(p);
        std::lock_guard lock(self.mutex);
        if (self.device && self.deviceGeneration == self.generation && self.recording)
            self.queue.Publish(reinterpret_cast<int16_t*>(stream), size_t(bytes) / sizeof(int16_t), self.queue.Generation());
    }

    void Close(bool keepChoice) {
        std::lock_guard lock(mutex);
        if (!preparing) ++epoch;
        const bool resume = keepChoice && wanted;
        Stop();
        wanted = resume;
    }
    void Stop() {
        ++generation;
        recording = wanted = armed = pendingArm = false;
        queue.Reset();
    }

public:
    // Run on the SDL pump thread between event batches. Android pauses devices by
    // holding their mixer locks on the pump following WILLENTERBACKGROUND.
    // A true result lets a single-threaded core exclude the device wait from guest time.
    bool PumpCapture() {
        std::unique_lock lock(mutex);
        bool waited = false;
        if (device && (deviceGeneration != generation || (!recording && Clock::now() >= idleUntil))) {
            const auto closing = device;
            device = 0;
            lock.unlock();
            SDL_CloseAudioDevice(closing);
            waited = true;
            lock.lock();
        }
        if (device || !recording) return waited;
        const auto request = generation;
        lock.unlock();
        SDL_AudioSpec spec{}, actual{};
        spec.freq = 48000;
        spec.format = AUDIO_S16SYS;
        spec.channels = 1;
        spec.samples = 512;
        spec.callback = Callback;
        spec.userdata = this;
        const auto opened = SDL_OpenAudioDevice(nullptr, 1, &spec, &actual, SDL_AUDIO_ALLOW_SAMPLES_CHANGE);
        lock.lock();
        if (request != generation) {
            lock.unlock();
            if (opened) SDL_CloseAudioDevice(opened);
        } else if (!opened) {
            error = SDL_GetError();
            Stop();
        } else {
            deviceGeneration = generation;
            device = opened;
            lock.unlock();
            SDL_PauseAudioDevice(opened, 0);
        }
        return true;
    }

private:
    using Clock = std::chrono::steady_clock;
    Clock::time_point idleUntil{};
    MicrophoneQueue queue;
    mutable std::mutex mutex;
    SDL_AudioDeviceID device{};
    bool recording{}, armed{}, wanted{}, background{}, pendingArm{};
    uint64_t epoch{}, generation{}, deviceGeneration{};
    bool preparing{}; // emulator thread, while attaching its source
    std::string error;
};
#endif
