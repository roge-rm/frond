#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <vector>

class Tc6393Display {
public:
    static constexpr unsigned width = 480;
    static constexpr unsigned height = 640;

    void Reset();
    bool Access(uint32_t offset, uint_fast8_t size, bool write, void* data, uint64_t nowNs);
    void SetBacklight(uint8_t value);
    bool LineSync(uint64_t nowNs) const;
    void SetFramebufferDirty() { dirtyRows.set(); }
    uint32_t* GetPendingFrame(uint32_t& first, uint32_t& last);
    void ResetPendingFrame();

    template <typename H> void State(H& helper, bool loading = false) {
        helper.DoBuffer16(registers.data(), registers.size())
            .DoBuffer(vram.data(), vram.size())
            .Do32(destination).Do32(source).Do32(columns).Do32(rows)
            .Do16(colour).Do8(rop).Do8(backlight);
        if (loading) {
            ResetPendingFrame();
            SetFramebufferDirty();
        }
    }

private:
    static constexpr unsigned configBase = 0x500;
    static constexpr unsigned controlBase = 0x600;
    static constexpr unsigned displayControl = controlBase + 0x100;
    static constexpr unsigned scanLine = controlBase + 0x160;
    static constexpr unsigned vramBase = 0x100000;
    static constexpr unsigned vramSize = 1 << 20;
    static constexpr unsigned vramMask = vramSize - 1;

    uint16_t& Reg(unsigned offset) { return registers[(offset - configBase) / 2]; }
    uint16_t Reg(unsigned offset) const { return registers[(offset - configBase) / 2]; }
    bool SmallMode() const;
    unsigned DisplayPitch() const;
    unsigned DisplayHeight() const { return SmallMode() ? height / 2 : height; }
    uint16_t ReadRegister(unsigned offset, uint64_t nowNs) const;
    void WriteRegister(unsigned offset, uint16_t value, uint16_t mask);
    void Execute(uint32_t command);
    void Draw(bool copy, uint32_t flags);
    uint16_t ReadPixel(unsigned address) const;
    void WritePixel(unsigned address, uint16_t value);
    void MarkVram(unsigned address, unsigned size);
    void Render();

    std::array<uint16_t, 0x300 / 2> registers{};
    std::vector<uint8_t> vram = std::vector<uint8_t>(vramSize);
    std::vector<uint32_t> frame = std::vector<uint32_t>(width * height);
    std::bitset<height> dirtyRows;
    uint32_t firstPending{height};
    uint32_t lastPending{};
    uint32_t destination{}, source{}, columns{}, rows{};
    uint16_t colour{};
    uint8_t rop{0xcc};
    uint8_t backlight{255};
};
