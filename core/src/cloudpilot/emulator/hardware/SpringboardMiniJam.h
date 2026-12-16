#ifndef FROND_SPRINGBOARD_MINIJAM_H
#define FROND_SPRINGBOARD_MINIJAM_H

#include <array>
#include <cstdint>
#include <cstddef>
#include <vector>

#include "../../../../../vendor/minimp3/minimp3.h"

class SpringboardMiniJam {
   public:
    static constexpr unsigned data = 0x400000;
    static constexpr unsigned maxImageSize = 64 * 1024 * 1024;
    static constexpr unsigned sampleRate = 44100;
    static constexpr unsigned sectorPayload = 506;

    static bool IsRegister(unsigned offset) { return offset <= 1 || (offset >= data && offset <= data + 1); }
    uint8_t Read(unsigned offset);
    void Write(unsigned offset, uint8_t value);
    void Reset();
    bool Mount(unsigned slot, std::vector<uint8_t> image);
    void Eject(unsigned slot);
    const std::vector<uint8_t>& Image(unsigned slot) const { return images[slot]; }
    bool Playing() const { return playing; }
    void Mix(std::vector<int16_t>& samples);
    uint32_t DecodedFrames() const { return decodedFrames; }

    template <typename T>
    void Save(T& chunk) {
        for (auto& image : images) {
            chunk.Put32(image.size());
            if (!image.empty()) chunk.PutBuffer(image.data(), image.size());
        }
        chunk.Put32(ready | (initialized << 1) | (dspOn << 2) | (muted << 3));
        for (auto id : cardId) chunk.Put32(id);
        chunk.Put32(volume);
        chunk.Put32(bass);
    }

    template <typename T>
    bool Load(T& chunk) {
        for (auto& image : images) {
            const auto size = chunk.Get32();
            if (size && !ImageSizeValid(size)) return false;
            image.resize(size);
            if (size) chunk.GetBuffer(image.data(), size);
        }
        const auto flags = chunk.Get32();
        if (flags > 15) return false;
        ready = flags & 1;
        initialized = flags & 2;
        dspOn = flags & 4;
        muted = flags & 8;
        for (auto& id : cardId) {
            id = chunk.Get32();
            if (id > 0xffffff) return false;
        }
        const auto savedVolume = chunk.Get32(), savedBass = chunk.Get32();
        if (savedVolume > 104 || savedBass > 30) return false;
        volume = savedVolume;
        bass = savedBass;
        return true;
    }

   private:
    static bool ImageSizeValid(size_t size);
    size_t CommandLength(uint8_t command) const;
    uint32_t Argument(unsigned start, unsigned count) const;
    void Execute();
    void MakeCsd(unsigned slot);
    void StartPlaying(unsigned slot, size_t offset, size_t length, unsigned skip);
    bool Decode();

    std::array<std::vector<uint8_t>, 2> images;
    std::array<uint32_t, 2> cardId{};
    std::vector<uint8_t> request, reply, playStream;
    std::vector<uint32_t> playBlocks;
    size_t replyOffset{0};
    bool ready{false}, initialized{false}, playing{false}, dspOn{false}, muted{false};
    unsigned volume{68}, bass{15}, playSlot{0}, phase{0}, pcmIndex{0}, pcmFrames{0}, pcmRate{0};
    size_t playOffset{0};
    double bassState{0};
    uint32_t decodedFrames{0};
    mp3dec_t decoder{};
    std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm{};
};

#endif
