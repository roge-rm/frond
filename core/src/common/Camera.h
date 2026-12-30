#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace frondCamera {
enum class Mode { pattern, picture, webcam, frames };

inline std::string argument(Mode mode, const std::string& path = {}) {
    if (mode == Mode::pattern) return "pattern";
    if (mode == Mode::frames) return "frames";
    if (path.empty() || path.find_first_of("\r\n\0", 0, 3) != std::string::npos) return {};
    return (mode == Mode::picture ? "picture:" : "webcam:") + path;
}

constexpr uint32_t framesCapacity = 1280 * 960 * 4;
enum class Format : uint32_t { rgb24 = 1, rgba32 = 2, i420 = 3, nv21 = 4, yuyv = 5 };
constexpr uint32_t flagMirror = 1, flagLimited = 2;

// Bytes a frame of this format and size takes, or 0 when the format is unknown or odd-sized.
inline size_t frameBytes(Format format, uint32_t w, uint32_t h) {
    const size_t n = size_t(w) * h;
    switch (format) {
        case Format::rgb24: return n * 3;
        case Format::rgba32: return n * 4;
        case Format::i420:
        case Format::nv21: return (w & 1) || (h & 1) ? 0 : n + n / 2;
        case Format::yuyv: return (w & 1) ? 0 : n * 2;
    }
    return 0;
}

// The emulator owns open, close and take. Camera callbacks publish complete frames.
// The UI can stop a feed at any time. Only producers and the UI take the mutex.
class LiveFrames {
public:
    struct Frame {
        uint64_t id;
        Format format;
        uint32_t width, height, rotation, flags;
        std::vector<uint8_t> bytes;
    };

    ~LiveFrames() { close(); }
    uint64_t open() {
        close();
        active = ++generation;
        return generation;
    }
    bool current(uint64_t id) const { return id && active.load() == id; }
    void close() {
        active = 0;
        delete latest.exchange(nullptr);
    }
    void stop(uint64_t id) {
        std::lock_guard<std::mutex> guard(writers);
        if (id && active.compare_exchange_strong(id, 0)) delete latest.exchange(nullptr);
    }
    bool publish(uint64_t id, Format format, uint32_t width, uint32_t height,
                 uint32_t rotation, uint32_t flags, const uint8_t* data, size_t size) {
        if (!current(id) || !data || !width || !height || width > 1280 || height > 960 ||
            rotation >= 360 || rotation % 90 || !size || size != frameBytes(format, width, height))
            return false;
        auto frame = std::make_unique<Frame>(Frame{id, format, width, height, rotation, flags, {data, data + size}});
        std::lock_guard<std::mutex> guard(writers);
        if (!current(id)) return false;
        delete latest.exchange(frame.release());
        if (current(id)) return true;
        delete latest.exchange(nullptr);
        return false;
    }
    std::unique_ptr<Frame> take() {
        std::unique_ptr<Frame> frame(latest.exchange(nullptr));
        if (frame && !current(frame->id)) frame.reset();
        return frame;
    }

private:
    std::mutex writers;
    uint64_t generation{};
    std::atomic<uint64_t> active{};
    std::atomic<Frame*> latest{};
};

inline LiveFrames live;
}  // namespace frondCamera
