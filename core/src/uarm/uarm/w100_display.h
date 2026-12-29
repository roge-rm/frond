#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <vector>

#include "savestate/ChunkTypeUarm.h"

struct ArmMem;
template <typename T> class SavestateLoader;

class W100Display {
public:
    W100Display(uint64_t (*guestTime)(void*), void* context);

    bool Attach(ArmMem* mem);
    void Reset();
    void Tick(uint64_t now, uint8_t brightness);
    bool PanelEnabled() const;
    bool Hsync(uint64_t now) const;
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last);
    void ResetPendingFrame();
    void SetFramebufferDirty() { dirtyLines.set(); }

    template <typename T> void Save(T& state);
    void Load(SavestateLoader<ChunkType>& loader);

private:
    static constexpr unsigned width = 480, height = 640;
    static constexpr unsigned internalSize = 384 * 1024, externalSize = 2 * 1024 * 1024;
    static constexpr unsigned crtcFirst = 0x410, crtcLast = 0x538;

    bool Access(uint32_t address, unsigned size, bool write, void* data);
    uint8_t* VideoMemory(uint32_t address, unsigned size);
    uint32_t ReadRegister(unsigned offset) const;
    void WriteRegister(unsigned offset, uint32_t value, uint32_t mask);
    uint32_t DisplayRegister(unsigned offset) const { return display[(offset - crtcFirst) / 4]; }
    void LatchDisplay();
    unsigned PllHz() const;
    unsigned ClockHz(uint32_t control) const;
    uint64_t LinePeriod(unsigned columns) const;
    void UpdateScan(uint64_t now);
    unsigned Scale() const;
    void MarkVideoDirty(uint32_t address, unsigned size);
    void Render();
    void RunRing();
    void Transform();
    struct Overlay {
        int x, y, width, height;
        unsigned xScale, yScale, chromaHeight;
        bool flipX, flipY;
        std::array<int, 3> base, pitch;
    };
    Overlay VideoOverlay() const;
    void MarkOverlayDirty(uint32_t address, unsigned size);
    uint32_t OverlayPixel(const Overlay& overlay, int x, int y, uint32_t graphic, uint32_t fallback);
    void DrawPacket(unsigned opcode, const std::vector<uint32_t>& words);

    uint64_t (*guestTime)(void*);
    void* context;
    std::array<uint8_t, 16> config{};
    std::array<uint32_t, 0x2000 / 4> registers{};
    std::array<uint32_t, (crtcLast - crtcFirst) / 4 + 1> display{};
    std::vector<uint8_t> internal = std::vector<uint8_t>(internalSize);
    std::vector<uint8_t> external = std::vector<uint8_t>(externalSize);
    std::vector<uint32_t> frame = std::vector<uint32_t>(width * height);
    std::bitset<height> dirtyLines;
    uint32_t firstPending{height}, lastPending{};
    uint64_t scanTime{}, scanPhase{};
    uint8_t brightness{255};
    uint32_t scanLine{};
    bool blank{};
};
