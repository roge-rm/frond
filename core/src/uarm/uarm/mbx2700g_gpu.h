#pragma once

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "imx1_graphics_gpu.h"

class Mbx2700gGpu {
public:
    Mbx2700gGpu(std::unique_ptr<Imx1GraphicsGpuBackend> backend, uint8_t* memory, uint32_t size, bool differential)
        : gpu(std::move(backend), false, "x51v gpu"), memory(memory), size(size),
          reference(differential ? size : 0) {
        gpu.minPixels = differential ? 0 : 2048;
        gpu.attachBytes(memory, size);
        std::fprintf(stderr, "x51v gpu: %s%s\n", gpu.renderer().c_str(), differential ? ", differential" : "");
    }

    ~Mbx2700gGpu() {
        if (!reference.empty())
            std::fprintf(stderr, "x51v gpu: compared %" PRIu64 " draws, %" PRIu64 " mismatches\n", compared, mismatches);
        if (tileBatches)
            std::fprintf(stderr, "x51v gpu: %" PRIu64 " tiled batches\n", tileBatches);
        if (triangleBatches)
            std::fprintf(stderr, "x51v gpu: %" PRIu64 " triangle batches, %" PRIu64
                         " compared, %" PRIu64 " mismatches\n", triangleBatches, triangleCompared, triangleMismatches);
    }

    void Read(size_t first, size_t end) {
        if (first < std::min(end, size)) gpu.cpuReads(0, first, std::min(end, size));
    }

    void Write(size_t first, size_t end) {
        if (first < std::min(end, size)) gpu.cpuWrites(0, first, std::min(end, size));
    }

    bool Draw(const Imx1GpuFill& draw) { return gpu.fill(draw); }

    template <typename Software>
    bool Draw(const Imx1GpuFill& draw, Software runSoftware) {
        if (reference.empty()) return Draw(draw);

        constexpr uint32_t page = Imx1GraphicsGpuBackend::pageBytes;
        const uint32_t first = draw.base / page * page;
        const uint32_t end = (draw.end() + page - 1) / page * page;
        Read(first, end);
        std::memcpy(reference.data() + first, memory + first, end - first);
        if (draw.copy) {
            const auto sourceEnd = draw.sourceBase + draw.sourceLength;
            Read(draw.sourceBase, sourceEnd);
            std::memcpy(reference.data() + draw.sourceBase, memory + draw.sourceBase, draw.sourceLength);
        }
        if (!Draw(draw)) return false;
        runSoftware(reference.data());
        Read(first, end);
        if (gpu.healthy()) ++compared;
        if (std::memcmp(memory + first, reference.data() + first, end - first) == 0) return true;

        if (++mismatches <= 8)
            std::fprintf(stderr, "x51v gpu: mismatch at draw %" PRIu64 ", destination %#x, %ux%u%s\n",
                         gpu.statistics().fills, draw.base, draw.width, draw.height, draw.copy ? " copy" : "");
        std::memcpy(memory + first, reference.data() + first, end - first);
        Write(first, end);
        return true;
    }

    bool CanDrawTriangles() { return gpu.healthy() && gpu.gpuBackend().supportsTriangles(); }
    bool CanDrawTiles() { return gpu.healthy() && gpu.gpuBackend().supportsTiles(); }

    template <typename Software>
    bool DrawTriangles(GraphicsRgb565Triangles draw, Software renderSoftware) {
        constexpr uint32_t page = Imx1GraphicsGpuBackend::pageBytes;
        const uint32_t first = draw.base / page * page;
        const uint32_t end = (draw.end() + page - 1) / page * page;
        if (!reference.empty()) {
            Read(first, end);
            std::memcpy(reference.data() + first, memory + first, end - first);
        }
        const auto tiles = draw.tiles;
        if (!gpu.triangles(std::make_shared<const GraphicsRgb565Triangles>(std::move(draw)))) return false;
        if (tiles) ++tileBatches;
        ++triangleBatches;
        if (reference.empty()) return true;
        if (tiles) tiles->DrawOnCpu(reference.data());
        else renderSoftware(reference.data());
        Read(first, end);
        if (gpu.healthy()) ++triangleCompared;
        if (std::memcmp(memory + first, reference.data() + first, end - first) == 0) return true;
        if (++triangleMismatches <= 8)
            std::fprintf(stderr, "x51v gpu: triangle mismatch at batch %" PRIu64 ", destination %#x\n",
                         triangleBatches, first);
        std::memcpy(memory + first, reference.data() + first, end - first);
        Write(first, end);
        return true;
    }

private:
    Imx1GraphicsGpu gpu;
    uint8_t* memory;
    size_t size;
    std::vector<uint8_t> reference;
    uint64_t compared{}, mismatches{};
    uint64_t triangleBatches{}, triangleCompared{}, triangleMismatches{}, tileBatches{};
};
