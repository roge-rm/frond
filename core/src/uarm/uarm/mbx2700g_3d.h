#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>
#include <type_traits>

#include "savestate/ChunkHelper.h"

class Mbx2700gGpu;

class Mbx2700g3d {
public:
    static constexpr uint32_t geometryBase = 0x0bff4000;
    static constexpr uint32_t serviceKick = 0x0bff6000;

    static bool IsRegister(unsigned reg);
    uint32_t Read(unsigned reg) const;
    uint32_t Write(unsigned reg, uint32_t value, uint8_t* memory, size_t size, Mbx2700gGpu* gpu, bool& dirty);
    uint32_t Submit(uint32_t word);
    void RestartPrimitive();
    void EndPrimitive();
    void Reset();

    template <typename H> bool State(H& helper, uint32_t version);

private:
    static constexpr unsigned rasterBase = 0x4600;
    static constexpr unsigned tileBase = 0x4800;
    static constexpr unsigned endReg = 0x4864;
    static constexpr uint32_t listSizeLimit = 2u << 20;

    struct List {
        std::vector<uint32_t> words, primitiveRestarts, primitiveEnds;
        uint32_t legacyWords{};
        unsigned vertexWords{};
        unsigned remaining{};
        uint32_t pendingState{};
        uint32_t isp{0x20000e80};
        bool floatPayload{};
        bool textured{};
        bool complete{};
        bool supported{true};

        template <typename H> bool State(H& helper, uint32_t version);
    };

    static void RestoreLegacyCursor(List& list);
    bool Render(uint8_t* memory, size_t size, Mbx2700gGpu* gpu);

    std::array<uint32_t, (endReg - rasterBase) / 4 + 1> regs{};
    std::array<List, 2> lists;
    unsigned selected{};
};

template <typename H> bool Mbx2700g3d::List::State(H& helper, uint32_t version) {
    constexpr unsigned maxVertexWords = 10;
    uint32_t count = static_cast<uint32_t>(words.size());
    helper.Do32(count).Do32(vertexWords).Do32(remaining).Do32(pendingState)
        .DoBool(textured).DoBool(complete).DoBool(supported);
    if (version >= 8) helper.Do32(isp);
    else isp = 0x20000e80;
    if (count > listSizeLimit ||
        (vertexWords != 0 && vertexWords != 3 && (vertexWords < 5 || vertexWords > maxVertexWords)) ||
        remaining > 3 * maxVertexWords)
        return false;
    if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) words.resize(count);
    if (count) helper.DoBuffer32(words.data(), count);
    const auto offsets = [&](std::vector<uint32_t>& positions, uint32_t since) {
        if (version < since) {
            positions.clear();
            return true;
        }
        uint32_t length = static_cast<uint32_t>(positions.size());
        helper.Do32(length);
        if (length > count) return false;
        if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) positions.resize(length);
        if (!length) return true;
        helper.DoBuffer32(positions.data(), length);
        return positions.front() > 0 && positions.back() <= count &&
               std::adjacent_find(positions.begin(), positions.end(),
                                  [](uint32_t a, uint32_t b) { return a >= b; }) == positions.end();
    };
    if (version >= 12) {
        helper.Do32(legacyWords).DoBool(floatPayload);
        if (floatPayload && (!vertexWords || pendingState)) return false;
    } else {
        legacyWords = count;
        floatPayload = false;
    }
    return legacyWords <= count && offsets(primitiveRestarts, 10) && offsets(primitiveEnds, 12);
}

template <typename H> bool Mbx2700g3d::State(H& helper, uint32_t version) {
    helper.DoBuffer32(regs.data(), regs.size()).Do32(selected);
    if (selected >= lists.size()) return false;
    for (auto& list : lists) {
        if (!list.State(helper, version)) return false;
        if constexpr (std::is_same_v<H, LoadChunkHelper<Chunk>>) {
            if (version < 12) RestoreLegacyCursor(list);
        }
    }
    return true;
}
