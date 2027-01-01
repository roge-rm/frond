#ifndef FROND_OMAP2420_DISPLAY_H
#define FROND_OMAP2420_DISPLAY_H

#include <array>
#include <cstdint>
#include <vector>

struct ArmMem;

// The status both E90 panels answer command 0x09 with. The driver sets a panel up again when it reads back
// anything but what it wrote.
constexpr uint32_t nokiaE90PanelStatus(bool awake, bool on, uint8_t format, uint8_t gamma, uint8_t access) {
    const uint32_t curve = gamma == 2 ? 1 : gamma == 4 ? 2 : gamma == 8 ? 3 : 0;
    return (awake ? 1u << 31 | 1u << 17 : 0) | uint32_t(access & 0xfc) << 23 | uint32_t(format & 0x70) << 16 |
           1u << 16 | (on ? 1u << 10 : 0) | curve << 6;
}

class Omap2420Display {
   public:
    static constexpr unsigned width = 800;
    static constexpr unsigned height = 480;
    static constexpr uint32_t base = 0x48050000;
    static constexpr unsigned aperture = 0xc00;

    enum class Panel { n800, n810, e90Inner };
    enum class RfbiCycle { command, parameter, data, read };
    using RfbiTarget = uint16_t (*)(void*, RfbiCycle, uint16_t, unsigned busBits);

    explicit Omap2420Display(bool n810 = false);
    explicit Omap2420Display(Panel panel);

    bool access(uint32_t addr, unsigned size, bool write, uint32_t& value, uint64_t now,
                ArmMem* mem);
    void tick(uint64_t now);
    uint64_t deadline() const { return transferDeadline; }
    bool irq() const;
    const uint16_t* pixels() const { return screen.data(); }
    void attachCover() { cover.resize(240 * 320); }
    const uint16_t* coverPixels() const { return cover.data(); }
    unsigned panelHeight() const { return rows; }
    unsigned frames() const { return completedFrames; }
    bool panelVisible() const;

    // Makes the first DISPC_SYSSTATUS read after a soft reset report it still busy. The Symbian
    // display driver waits for that. Not held in save states, which the Symbian load lacks.
    void modelDispcResetBusy() { dispcResetModelled = true; }

    // The board owns the device on chip select 1.
    void connectRfbiCs1(RfbiTarget target, void* context) {
        rfbiCs1 = target;
        rfbiCs1Context = context;
    }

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
    unsigned rfbiChipSelect() const;
    void accessRfbiCs1(unsigned offset, uint32_t value);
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
    const Panel panel;
    const unsigned rows;
    std::vector<uint16_t> screen, cover;
    std::vector<uint16_t> transferPixels;
    ArmMem* transferMem = nullptr;
    uint64_t transferDeadline = UINT64_MAX;
    unsigned completedFrames = 0;
    bool transferPending = false;
    bool transferActive = false;
    bool dispcResetModelled = false;
    bool dispcResetBusy = false;

    RfbiTarget rfbiCs1 = nullptr;
    void* rfbiCs1Context = nullptr;
    uint8_t blizzardIndex = 0;
    uint16_t rfbiReadData = 0;
    unsigned directPixel = 0;

    bool panelSelected = false;
    bool panelAwake = true;
    bool panelOn = true;
    bool panelDiagnostic = false;
    uint8_t panelCommand = 0;
    unsigned panelReadIndex = 0;
    uint8_t panelFormat = 0x70;
    // Only the E90's driver reads these back, in the panel status.
    uint8_t panelGamma = 1;
    uint8_t panelAccess = 0;
};

#endif
