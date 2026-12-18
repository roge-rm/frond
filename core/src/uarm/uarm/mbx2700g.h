#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "mbx2700g_2d.h"
#include "mbx2700g_3d.h"
#include "savestate/ChunkTypeUarm.h"

template <typename Chunk> class SavestateLoader;
class Mbx2700gVideo;

class Mbx2700g {
public:
    static constexpr uint32_t memoryBase = 0x0c000000;
    static constexpr uint32_t registerBase = 0x0ffe0000;
    static constexpr uint32_t videoMotionBase = 0x0bff0000;
    static constexpr uint32_t videoResidualBase = 0x0bff1000;
    static constexpr uint32_t slaveBase = 0x0bff5000;
    static constexpr size_t memoryBytes = 16u << 20;
    static constexpr unsigned width = 480;
    static constexpr unsigned height = 640;

    Mbx2700g();
    ~Mbx2700g();
    bool EnableHostGpu();
    void Reset(uint64_t now);
    bool AccessSlave(uint32_t offset, uint_fast8_t size, bool write, const void* data);
    bool Access3d(uint32_t address, uint_fast8_t size, bool write, const void* data);
    bool AccessVideoFifo(uint32_t address, uint_fast8_t size, bool write, const void* data);
    bool AccessMemory(uint32_t offset, uint_fast8_t size, bool write, void* data);
    // A block written into local memory from the host (the GLES HLE's frames), by physical address. Doesn't mark
    // the frame changed: the HLE does that when it queues the frame.
    bool WriteLocal(uint32_t pa, const void* data, uint32_t bytes);
    bool AccessRegister(uint32_t offset, uint_fast8_t size, bool write, void* data, uint64_t now);
    void Tick(uint64_t now);
    void SetBacklight(uint8_t level);

    bool InterruptAsserted() const;
    bool PanelEnabled() const;
    uint32_t* GetPendingFrame() { return framePending ? frame.data() : nullptr; }
    void ResetPendingFrame() { framePending = false; }
    void SetFramebufferDirty() { frameDirty = true; }

    template <typename T> void Save(T& savestate);
    void Load(SavestateLoader<ChunkType>& loader);

private:
    template <typename H> void State(H& helper);
    uint32_t& Reg(unsigned offset) { return registers[offset / 4]; }
    uint32_t Reg(unsigned offset) const { return registers[offset / 4]; }
    uint32_t MasterStatus() const;
    uint64_t LinePeriod() const;
    uint32_t ReadRegister(unsigned offset, uint64_t now) const;
    void WriteRegister(unsigned offset, uint32_t value, uint64_t now);
    void ResetRegisters(uint64_t now);
    void AdvanceDisplay(uint64_t now);
    void Scanout();
    void ScanoutVideo(unsigned panelWidth, unsigned panelHeight);

    std::array<uint32_t, 0x2400 / 4> registers{};
    Mbx2700g2d drawing;
    Mbx2700g3d graphics3d;
    std::unique_ptr<Mbx2700gVideo> video;
    uint32_t videoInterruptEnable{};
    uint32_t savedGraphicsControl{};
    std::vector<uint8_t> memory;
    std::unique_ptr<Mbx2700gGpu> gpu;
    std::vector<uint32_t> frame;
    uint64_t scanStart{};
    uint64_t lastSync{};
    bool frameDirty{true};
    bool framePending{};
    uint8_t backlight{255};
};
