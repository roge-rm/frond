#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

class Mbx2700gGpu;

class Mbx2700g2d {
public:
    bool Submit(uint32_t word, uint8_t* memory, size_t size, bool& dirty, Mbx2700gGpu* gpu);

    template <typename H> void State(H& state) {
        state.DoBuffer32(packet.data(), legacyPacketWords).Do32(used).Do32(length)
            .Do32(destination.header).Do32(destination.address)
            .Do32(source.header).Do32(source.address).Do32(sourcePosition)
            .Do32(pattern.header).Do32(pattern.address)
            .Do32(mask.header).Do32(mask.address).Do32(maskOffset)
            .Do32(clipStart).Do32(clipEnd).DoBool(clipEnabled)
            .Do32(keyColour).Do32(keyMask);
    }

    template <typename H> void ExtendedState(H& state) {
        state.Do32(patternControl).Do32(sourcePalette).Do32(patternPalette).Do32(sourceStep);
    }

    template <typename H> void ClipState(H& state) {
        state.DoBuffer32(packet.data() + legacyPacketWords, packet.size() - legacyPacketWords)
            .Do32(extraClipCount);
        for (auto& clip : extraClips) state.Do32(clip.start).Do32(clip.end);
    }

    void RestoreLegacyClip() { extraClipCount = 0; }

    bool AtPacketStart() const { return used == 0; }
    void RestoreLegacyState();
    bool StateValid() const { return length <= packet.size() && (used == 0 || used < length) &&
               extraClipCount <= extraClips.size(); }

private:
    struct Surface {
        uint32_t header{}, address{};
        unsigned Pitch() const { return header & 0x7fff; }
        unsigned Format() const { return (header >> 15) & 15; }
    };

    bool Execute(uint8_t* memory, size_t size, bool& dirty, Mbx2700gGpu* gpu);
    bool Blit(uint8_t* memory, size_t size, bool& dirty, Mbx2700gGpu* gpu) const;
    uint32_t ReadColour(const Surface& surface, int x, int y, uint32_t palette,
                        const uint8_t* memory, size_t size) const;

    static constexpr unsigned legacyPacketWords = 4;
    static constexpr unsigned clipRectLimit = 4;
    struct ClipRect { uint32_t start{}, end{}; };
    std::array<uint32_t, 1 + 2 * clipRectLimit> packet{};
    std::array<ClipRect, clipRectLimit - 1> extraClips;
    uint32_t extraClipCount{};
    uint32_t used{}, length{};
    Surface destination, source, pattern, mask;
    uint32_t sourcePosition{}, maskOffset{}, clipStart{}, clipEnd{};
    uint32_t keyColour{}, keyMask{};
    static constexpr uint32_t unitStep = (512u << 14) | 512u;
    uint32_t patternControl{}, sourcePalette{UINT32_MAX}, patternPalette{UINT32_MAX};
    uint32_t sourceStep{unitStep};
    bool clipEnabled{};
};
