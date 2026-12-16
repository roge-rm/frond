#ifndef FROND_OMAP2420_DISPLAY_H
#define FROND_OMAP2420_DISPLAY_H

#include <array>
#include <cstdint>
#include <vector>

struct ArmMem;

class Omap2420Display {
   public:
    static constexpr unsigned width = 800;
    static constexpr unsigned height = 480;
    static constexpr uint32_t base = 0x48050000;
    static constexpr unsigned aperture = 0xc00;

    explicit Omap2420Display(bool n810 = false);

    bool access(uint32_t addr, unsigned size, bool write, uint32_t& value, uint64_t now,
                ArmMem* mem);
    void tick(uint64_t now);
    uint64_t deadline() const { return transferDeadline; }
    bool irq() const;
    const uint16_t* pixels() const { return screen.data(); }
    unsigned frames() const { return completedFrames; }
    bool panelVisible() const;

    void resetPanel();
    void selectPanel(bool selected);
    uint32_t exchangePanel(uint32_t tx, unsigned bits, bool read);

   private:
    friend struct Omap2420SnapshotCodec;
    struct Window {
        unsigned x;
        unsigned y;
        unsigned w;
        unsigned h;
    };

    uint32_t readDss(unsigned offset) const;
    void writeDss(unsigned offset, uint32_t value);
    uint32_t readDispc(unsigned offset) const;
    void writeDispc(unsigned offset, uint32_t value, uint64_t now);
    uint32_t readRfbi(unsigned offset) const;
    void writeRfbi(unsigned offset, uint32_t value);
    uint8_t readBlizzard();
    void writeBlizzard(uint8_t value);
    void writePixel(uint16_t value);
    Window window(unsigned firstRegister) const;

    void scheduleTransfer(uint64_t now, ArmMem* mem);
    void transferFrame();
    void readPlane(unsigned offset, unsigned width, unsigned height, uint16_t* output) const;

    std::array<uint32_t, 16> dss{};
    std::array<uint32_t, 128> dispc{};
    std::array<uint32_t, 64> rfbi{};
    std::array<uint8_t, 128> blizzard{};
    std::vector<uint16_t> screen;
    std::vector<uint16_t> transferPixels;
    ArmMem* transferMem = nullptr;
    uint64_t transferDeadline = UINT64_MAX;
    unsigned completedFrames = 0;
    bool transferPending = false;
    bool transferActive = false;

    uint8_t blizzardIndex = 0;
    uint16_t rfbiReadData = 0;
    unsigned directPixel = 0;

    const bool n810;
    bool panelSelected = false;
    bool panelAwake = true;
    bool panelOn = true;
    bool panelDiagnostic = false;
    uint8_t panelCommand = 0;
    unsigned panelReadIndex = 0;
    uint8_t panelFormat = 0x70;
};

#endif
