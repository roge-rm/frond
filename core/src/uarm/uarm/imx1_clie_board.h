#ifndef FROND_IMX1_CLIE_BOARD_H
#define FROND_IMX1_CLIE_BOARD_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "imx1_usb_device.h"

// Which board the i.MX1 sits on. The Zodiac is the default. clieTj is the TJ25 and TJ35, clieTjAsic the TJ27 and TJ37
// with their companion chip on CS4.
enum class Imx1Board : uint8_t { zodiac, clieTj, clieTjAsic };

enum class Imx1ClieAccess { ok, unmapped, width, reservedBits, sideEffect };

// The parts of the CLIÉ TJ series board the Zodiac doesn't use: the LCD controller with its palette, SPI1 with an
// ADS7846-type converter, the AIPI registers, the key matrix, and the register bits Imx1Cgm and Imx1Sysctrl leave
// out. Imx1Bootstrap gives it its accesses and time only when the board is a CLIÉ. Chapters are MC9328MX1RM's.
// The Memory Stick controller's registers and FIFO as the board reaches them. Imx1MemoryStick is the one there is.
class Imx1MemoryStickPort {
   public:
    static constexpr uint32_t fifoAddress = 0x0021a004;
    static constexpr unsigned dmaRequest = 8;
    // A halfword register, offset 0 to 0x12.
    virtual void access(uint32_t offset, bool write, uint32_t& value) = 0;
    // Bytes the DMA can move now, in the direction it asks for.
    virtual uint32_t dmaBytes(bool toStick) const = 0;
    virtual uint16_t pop() = 0;
    virtual void push(uint16_t value) = 0;

   protected:
    ~Imx1MemoryStickPort() = default;
};
class Imx1MemoryStick;

// The camera on the sensor interface, which the machine's owner keeps.
class Imx1CameraPort {
   public:
    // The sensor's supply and reset pins. Off clears its registers.
    virtual void power(bool on) = 0;
    virtual bool running() const = 0;
    // The next frame as the interface's FIFO gives it, two bytes a pixel. The bytes stay until the next call.
    virtual const uint8_t* picture(uint64_t frame, uint32_t& bytes) = 0;

   protected:
    ~Imx1CameraPort() = default;
};

// The wireless LAN card in the TJ37's socket, which the machine's owner keeps. Accesses return false where it has
// nothing, and its time is in nanoseconds.
class Imx1CardPort {
   public:
    virtual void setPowered(bool on) = 0;
    virtual void reset() = 0;
    virtual bool attribute(uint32_t offset, unsigned size, bool write, uint32_t& value) = 0;
    virtual bool access(uint32_t offset, unsigned size, bool write, uint32_t& value) = 0;
    virtual bool irq() const = 0;
    // True when the interrupt changed.
    virtual bool advance(uint64_t ns) = 0;
    // Until the card does something by itself, UINT64_MAX when it won't.
    virtual uint64_t quietNs() const = 0;
    virtual std::vector<uint8_t> save() = 0;
    // apply off only checks. A state that passed the check loads.
    virtual bool load(const uint8_t* bytes, size_t size, bool apply) = 0;

   protected:
    ~Imx1CardPort() = default;
};

class Imx1ClieBoard {
   public:
    // Key matrix bits: row (PA17 to PA19) times 3 plus column (PA20 to PA22), from the DAL's table at 0x280f0. With the
    // companion chip the rows are its pins 4.10 to 4.12 and the columns PC3 to PC5, in the same places.
    enum Key : uint32_t {
        app1 = 1u << 0, app2 = 1u << 1, up = 1u << 2,
        app3 = 1u << 3, jogPush = 1u << 5,
        power = 1u << 6, app4 = 1u << 7, down = 1u << 8
    };
    static constexpr uint32_t keyMask = 0x1ef;
    static constexpr uint32_t rowPins = 7u << 17, columnPins = 7u << 20;
    static constexpr uint32_t asicRowPins = 7u << 10, asicColumnPins = 7u << 3;

    // What the converter samples, as 12-bit answers.
    struct Samples { uint16_t x = 0, y = 0, battery = 0, aux = 0; };

    void setAsic(bool fitted) { asicFitted = fitted; }
    bool hasAsic() const { return asicFitted; }

    bool owns(uint32_t address) const {
        const uint32_t page = address & 0xfffff000;
        if (page == asicBase || cardWindow(address)) return asicFitted;
        return page == 0x00205000 || page == 0x00213000 || page == 0x00200000 || page == 0x00210000 ||
               page == 0x00224000 || memoryStick(address) || Imx1UsbDevice::owns(address);
    }
    static bool memoryStick(uint32_t address) { return (address & 0xfffff000) == 0x0021a000; }
    static bool asic(uint32_t address) { return (address & 0xfffff000) == asicBase; }
    // The card socket's I/O, attribute and common windows on CS5, 4 MB each.
    static bool cardWindow(uint32_t address) { return address >= 0x16400000 && address < 0x17000000; }
    Imx1ClieAccess cardAccess(uint32_t address, uint32_t size, bool write, uint32_t& value);
    // The socket's interrupt, which PB15 carries active low.
    static constexpr uint32_t cardPin = 1u << 15;
    bool cardInterrupt() const { return card && card->irq(); }
    // Nanoseconds until the card does something by itself, 0 when it won't.
    uint64_t cardQuietNs() const {
        const uint64_t quiet = card ? card->quietNs() : UINT64_MAX;
        return quiet == UINT64_MAX ? 0 : std::max<uint64_t>(quiet, 1);
    }
    static const char* registerName(uint32_t address);
    Imx1ClieAccess access(uint32_t address, bool write, uint32_t& value);
    // The companion chip takes bytes and halfwords.
    Imx1ClieAccess asicAccess(uint32_t address, uint32_t size, bool write, uint32_t& value);

    void setKeys(uint32_t pressed) { keys = pressed & keyMask; }
    uint32_t keysPressed() const { return keys; }
    void setSamples(const Samples& next) { samples = next; }
    const Samples& currentSamples() const { return samples; }
    // The column levels for port A's data, direction and in-use registers. A row that isn't driven low reads high.
    uint32_t columns(uint32_t data, uint32_t direction, uint32_t inUse) const {
        return keyLevels(((direction & inUse & ~data) & rowPins) >> 17) << 20;
    }
    uint32_t asicColumns() const {
        return keyLevels(((asicDirection[0] & ~asicLatch[0]) & asicRowPins) >> 10) << 3;
    }
    // The companion chip's pin levels as the guest reads them: outputs as latched, inputs high.
    uint16_t asicPort(unsigned port) const {
        return port < 4 ? uint16_t((asicLatch[port] & asicDirection[port]) | ~asicDirection[port]) : uint16_t(0);
    }

    bool spiBusy() const { return spiRemaining != 0; }
    void advancePerclk2(uint64_t clocks) {
        advanceFrame(clocks);
        if (cameraRunning()) advanceCamera(clocks);
        while (clocks && spiRemaining) {
            const uint64_t step = std::min<uint64_t>(clocks, spiRemaining);
            spiRemaining -= uint32_t(step);
            clocks -= step;
            if (!spiRemaining) spiExchanged();
        }
    }
    // PERCLK2 clocks until the word on the wire is through or the camera's next event, 0 with neither.
    uint64_t quietPerclk2() const {
        const uint64_t camera = cameraRunning() ? cameraEvent() - cameraClocks : 0;
        return spiRemaining && camera ? std::min<uint64_t>(spiRemaining, camera) : spiRemaining + camera;
    }

    // The CMOS sensor interface. Its registers here follow the ROM's CamLib. A frame starts with SOF, and its
    // picture comes through the receive FIFO in one piece once the sensor would have sent the last line.
    static constexpr uint32_t cameraFifo = 0x00224010;
    static constexpr unsigned cameraDmaRequest = 7, cameraInterrupt = 6;
    // The sensor's supply is the companion chip's pin 5.7, and it leaves reset with 5.5 high.
    bool cameraPowered() const { return (asicLatch[1] & asicDirection[1] & 0xa0) == 0xa0; }
    bool cameraRunning() const { return camera && (cameraControl & 0x201) == 0x201 && camera->running(); }
    bool cameraInterruptOutput() const { return cameraStatus & cameraControl & (cameraStart | cameraOverrun); }
    // Picture bytes waiting for the DMA. What is left after it has run is lost, which sets the overrun bit.
    uint32_t cameraBytes() const { return cameraWaiting; }
    const uint8_t* cameraData() const { return cameraPicture; }
    void cameraTake(uint32_t bytes) { cameraPicture += bytes; cameraWaiting -= bytes; }
    void cameraDrop() {
        if (cameraWaiting) cameraStatus |= cameraOverrun;
        cameraWaiting = 0;
    }

    // The picture the LCD controller shows.
    // PERCLK2 clocks in a frame (19.4.7 to 19.4.9): the pixel clock divider times the whole lines, blanking included.
    uint64_t framePeriod() const {
        const uint64_t line = uint64_t(lcdWidth()) + (lcdc[7] >> 26) + ((lcdc[7] >> 8) & 255) + (lcdc[7] & 255) + 5;
        const uint64_t lines = uint64_t(lcdHeight()) + (lcdc[8] >> 26) + ((lcdc[8] >> 8) & 255) + (lcdc[8] & 255);
        return ((lcdc[6] & 63) + 1) * line * std::max<uint64_t>(lines, 1);
    }
    // PERCLK2 clocks to the next end of frame, UINT64_MAX with the controller off. A period made shorter than the place
    // in the frame ends it at the next clock.
    uint64_t frameQuietPerclk2() const {
        if (!lcdEnabled()) return UINT64_MAX;
        const uint64_t period = framePeriod();
        return frameClocks < period ? period - frameClocks : 1;
    }
    // LCDISR without the read that clears it.
    uint8_t frameStatusPeek() const { return frameStatus; }
    bool lcdEnabled() const { return lcdc[13] & 2; }
    uint32_t lcdWidth() const { return ((lcdc[1] >> 20) & 0x3f) * 16; }
    uint32_t lcdHeight() const { return lcdc[1] & 0x1ff; }
    uint32_t lcdStart() const { return lcdc[0]; }
    uint32_t lcdPitchBytes() const { return (lcdc[2] & 0x3ff) * 4; }
    uint32_t lcdPanel() const { return lcdc[6]; }
    // The panel's bits a pixel, 0 for a code table 19-13 doesn't define.
    unsigned lcdDepth() const {
        static constexpr uint8_t depths[8] = {1, 2, 4, 8, 16, 0, 0, 0};
        return depths[(lcdc[6] >> 25) & 7];
    }
    const uint16_t* lcdPalette() const { return palette; }
    uint32_t lcdContrast() const { return lcdc[11]; }

    // CSCR's CLKO source and GPCR's MMA and CSI bits: kept here and read back, with no effect on this board.
    uint32_t clockOutput = 0;
    uint32_t accessControl = 3;
    // The Memory Stick controller, which the machine's owner keeps. Without one its registers are absent. Not saved here.
    Imx1MemoryStickPort* stick = nullptr;
    // The camera, kept the same way. None on the TJ25 and TJ35.
    Imx1CameraPort* camera = nullptr;
    // The TJ37's wireless LAN card, kept the same way and saved in its own section.
    Imx1CardPort* card = nullptr;
    // What is left of a nanosecond for the card, over the System PLL's ratio.
    uint64_t cardPhase = 0;
    // The USB device controller, and a host's cable plugged in. The cable isn't saved.
    Imx1UsbDevice usb;
    bool usbCable = false;
    // D+'s pull-up, on while its pin is low: the companion chip's 4.13, or PB20 from port B's registers.
    static constexpr uint32_t usbPullUpPin = 1u << 20;
    static constexpr uint16_t asicUsbPullUpPin = 1u << 13;
    bool usbPullUp(uint32_t data, uint32_t direction, uint32_t inUse) const {
        if (asicFitted) return asicDirection[0] & ~asicLatch[0] & asicUsbPullUpPin;
        return direction & inUse & ~data & usbPullUpPin;
    }
    // The camera interface's control register, whose clock output on PA3 runs the codec and the sensor.
    uint32_t cameraControl = 0;
    // The DMA channel playing sound, 10 while there is none.
    uint8_t soundChannel = 10;

    static constexpr uint32_t stateVersion = 6;
    template <class A> void state(A& a) {
        a.Do32(clockOutput).Do32(accessControl).Do32(keys);
        a.Do16(samples.x).Do16(samples.y).Do16(samples.battery).Do16(samples.aux);
        a.DoBuffer32(aipi, 6).DoBuffer32(lcdc, 16).DoBuffer16(palette, 256);
        a.Do32(spiControl).Do32(spiInterrupts).Do32(spiPeriod).Do32(spiDma).Do32(spiRemaining);
        a.DoBuffer16(spiTx, 8).DoBuffer16(spiRx, 8).Do32(spiTxCount).Do32(spiRxCount).DoBool(spiOverrun);
        a.Do32(converterOut).Do32(converterBytes).Do64(frameClocks).Do8(frameStatus);
        a.Do32(cameraControl).Do8(soundChannel);
        usb.state(a);
        a.DoBuffer16(asicLatch, 4).DoBuffer16(asicDirection, 4).DoBuffer16(asicControl, 16).DoBuffer16(asicOther, 16);
        a.Do32(cameraControl2).Do32(cameraStatus).Do64(cameraClocks).Do64(cameraFrames).Do64(cardPhase);
        a.Require(!(keys & ~keyMask) && spiTxCount <= 8 && spiRxCount <= 8 && converterBytes <= 2 && !(frameStatus & ~3) && soundChannel <= 10, "clie board");
    }

   private:
    static constexpr uint32_t asicBase = 0x15000000;
    // Set by the machine, not saved.
    bool asicFitted = false;
    // Ports 4 to 7 of the companion chip's GPIO, then the socket and light registers, which read back.
    uint16_t asicLatch[4] = {}, asicDirection[4] = {}, asicControl[16] = {}, asicOther[16] = {};
    // The socket's registers by index, and the bits of control CFLib uses.
    static constexpr unsigned socketStatus = 4, socketChanges = 5, socketControl = 9, socketEnable = 10;
    static constexpr uint16_t socketOutput = 0x80, socketReset = 0x10, socketOn = 2;
    bool cardOn() const { return (asicControl[socketEnable] & socketOn) && (asicControl[socketControl] & socketOutput); }

    static constexpr uint32_t cameraStart = 1u << 16, cameraOverrun = 1u << 24;
    uint32_t cameraControl2 = 0, cameraStatus = 0;
    // The place in the frame in PERCLK2 clocks, and the frames started. The waiting bytes are gone when a charge ends.
    uint64_t cameraClocks = 0, cameraFrames = 0;
    const uint8_t* cameraPicture = nullptr;
    uint32_t cameraWaiting = 0;
    // ASSUMPTION "CLIÉ TJ camera frame rate": 800000 clocks of the sensor's, 15 frames a second at the ROM's 12 MHz,
    // with the last line out at 85%.
    uint64_t cameraPeriod() const { return uint64_t(800000) * 2 * ((cameraControl >> 12 & 15) + 1); }
    uint64_t cameraEvent() const {
        const uint64_t sent = cameraPeriod() / 20 * 17;
        return cameraClocks < sent ? sent : std::max(cameraPeriod(), cameraClocks + 1);
    }
    void advanceCamera(uint64_t clocks) {
        while (clocks) {
            const uint64_t event = cameraEvent(), step = std::min(clocks, event - cameraClocks);
            cameraClocks += step;
            clocks -= step;
            if (cameraClocks != event) return;
            if (event < cameraPeriod()) cameraPicture = camera->picture(cameraFrames, cameraWaiting);
            else startCameraFrame();
        }
    }
    void startCameraFrame() {
        cameraClocks = 0;
        ++cameraFrames;
        cameraStatus |= cameraStart;
    }

    // The columns, low where a held key joins one to a low row.
    uint32_t keyLevels(uint32_t lowRows) const {
        uint32_t levels = 7;
        for (unsigned row = 0; row < 3; ++row)
            if (lowRows & (1u << row)) levels &= ~(keys >> (3 * row));
        return levels & 7;
    }

    uint32_t keys = 0;
    Samples samples;
    // PSR0, PSR1 and PAR of AIPI1, then of AIPI2 (chapter 7). Every register here takes words, so they only read back.
    uint32_t aipi[6] = {0, 0xffffffff, 0xffffffff, 0, 0xffffffff, 0xffffffff};
    uint32_t lcdc[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00000000, 0, 0, 0};
    uint16_t palette[256] = {};
    uint32_t spiControl = 0, spiInterrupts = 0, spiPeriod = 0, spiDma = 0;
    // PERCLK2 clocks left of the word being exchanged.
    uint32_t spiRemaining = 0;
    uint16_t spiTx[8] = {}, spiRx[8] = {};
    uint32_t spiTxCount = 0, spiRxCount = 0;
    bool spiOverrun = false;
    // The converter's next bytes, high byte first, and how many are left.
    uint32_t converterOut = 0, converterBytes = 0;

    // The LCD controller's place in the frame, and LCDISR's start and end of frame bits.
    uint64_t frameClocks = 0;
    uint8_t frameStatus = 0;

    void advanceFrame(uint64_t clocks) {
        if (!lcdEnabled()) return;
        frameClocks += clocks;
        const uint64_t period = framePeriod();
        if (frameClocks < period) return;
        frameClocks %= period;
        frameStatus = 3;
    }
    Imx1ClieAccess lcdAccess(uint32_t offset, bool write, uint32_t& value);
    Imx1ClieAccess spiAccess(uint32_t offset, bool write, uint32_t& value);
    uint32_t spiWordClocks() const { return (4u << ((spiControl >> 13) & 7)) * ((spiControl & 15) + 1); }
    void spiReset();
    void spiExchanged();
    uint8_t converterExchange(uint8_t byte);
};

namespace imx1Clie {
inline constexpr const char* lcdcNames[16] = {"LCDC.SSA", "LCDC.SIZE", "LCDC.VPW", "LCDC.CPOS", "LCDC.LCWHB", "LCDC.LCHCC",
                                       "LCDC.PCR", "LCDC.HCR", "LCDC.VCR", "LCDC.POS", "LCDC.LSCR1", "LCDC.PWMR",
                                       "LCDC.DMACR", "LCDC.RMCR", "LCDC.LCDICR", "LCDC.LCDISR"};
inline constexpr uint32_t lcdcMasks[16] = {0xfffffffc, 0x03f001ff, 0x000003ff, 0xc1ff01ff, 0x9f1f00ff, 0x0000ffff,
                                    0xffffffff, 0xfc00ffff, 0xfc00ffff, 0x0000001f, 0xff3f00ff, 0x01ff87ff,
                                    0x800f000f, 0x00000003, 0x00000007, 0x00000000};
inline constexpr const char* spiNames[8] = {"SPI1.RXDATA", "SPI1.TXDATA", "SPI1.CONTROL", "SPI1.INT",
                                     "SPI1.TEST", "SPI1.PERIOD", "SPI1.DMA", "SPI1.RESET"};
inline constexpr const char* memoryStickNames[10] = {"MSHC.MSCMD", "MSHC.MSCS", "MSHC.MSFIFO", "MSHC.MSICS", "MSHC.MSPPCD",
                                                     "MSHC.MSC2", "MSHC.MSACD", "MSHC.MSFAECS", "MSHC.MSCLKD", "MSHC.MSDRQC"};
inline constexpr const char* cameraNames[5] = {"CSI.CSICR1", "CSI.CSICR2", "CSI.CSISR", "CSI.CSISTATR", "CSI.CSIRXR"};
inline constexpr const char* aipiNames[6] = {"AIPI1.PSR0", "AIPI1.PSR1", "AIPI1.PAR", "AIPI2.PSR0", "AIPI2.PSR1", "AIPI2.PAR"};
}  // namespace imx1Clie

inline const char* Imx1ClieBoard::registerName(uint32_t address) {
    const uint32_t offset = address & 0xffc, page = address & 0xfffff000;
    if (page == 0x00205000) {
        if (offset < 0x3c) return imx1Clie::lcdcNames[offset / 4];
        if (offset == 0x40) return imx1Clie::lcdcNames[15];
        return offset >= 0x800 && offset < 0xc00 ? "LCDC.PALETTE" : nullptr;
    }
    if (page == 0x00213000) return offset < 0x20 ? imx1Clie::spiNames[offset / 4] : nullptr;
    if (page == 0x00200000 || page == 0x00210000)
        return offset < 12 ? imx1Clie::aipiNames[(page == 0x00210000 ? 3 : 0) + offset / 4] : nullptr;
    if (asic(address)) return "ASIC";
    if (cardWindow(address)) return "CARD";
    if (page == 0x00224000) return offset < 20 ? imx1Clie::cameraNames[offset / 4] : nullptr;
    if (Imx1UsbDevice::owns(address)) return (address & 0xfff) < 0x150 ? "USBD" : nullptr;
    if (memoryStick(address)) return (address & 0xfff) < 20 && !(address & 1) ? imx1Clie::memoryStickNames[(address & 0xfff) / 2] : nullptr;
    return nullptr;
}

inline Imx1ClieAccess Imx1ClieBoard::access(uint32_t address, bool write, uint32_t& value) {
    if (!registerName(address)) return Imx1ClieAccess::unmapped;
    if (address & 3) return Imx1ClieAccess::width;
    const uint32_t offset = address & 0xfff, page = address & 0xfffff000;
    if (page == 0x00205000) return lcdAccess(offset, write, value);
    if (page == 0x00213000) return spiAccess(offset, write, value);
    if (page == 0x00224000) {
        if (offset == 0) {
            if (!write) value = cameraControl;
            else {
                const bool before = cameraRunning();
                cameraControl = value;
                // The first frame starts a whole period on.
                if (!before) cameraClocks = 0;
            }
        } else if (offset == 4) {
            if (write) cameraControl2 = value;
            else value = cameraControl2;
        } else if (offset == 8) {
            if (write) cameraStatus &= ~value;
            else value = cameraStatus;
        } else {
            // The picture only goes to the DMA, so the FIFOs read empty.
            if (write) return Imx1ClieAccess::sideEffect;
            value = 0;
        }
        return Imx1ClieAccess::ok;
    }
    uint32_t& reg = aipi[(page == 0x00210000 ? 3 : 0) + offset / 4];
    if (write) reg = value;
    else value = reg;
    return Imx1ClieAccess::ok;
}

// Offsets 0 to 0x3f are the chip's ID and its card socket, 32 bits apart. 0x200 on is its GPIO: levels, directions,
// bits to set and bits to clear, a halfword for each of the ports 4 to 7.
inline Imx1ClieAccess Imx1ClieBoard::asicAccess(uint32_t address, uint32_t size, bool write, uint32_t& value) {
    if (size > 2 || (address & (size - 1))) return Imx1ClieAccess::width;
    const uint32_t offset = address & 0xfff;
    if (offset < 0x40) {
        if (offset & 3) return Imx1ClieAccess::unmapped;
        uint16_t& reg = asicControl[offset / 4];
        // The ID the TJ37's CFLib looks for.
        static constexpr uint8_t id[4] = {2, 1, 0, 0};
        if (offset < 0x10) { if (!write) value = id[offset / 4]; }
        else if (offset / 4 == socketStatus) {
            // Bits 6 and 7 are the card detect pins, low with a card in. Bit 0 is ready.
            if (!write) value = !card ? 0xc0 : cardOn() && !(asicControl[socketControl] & socketReset) ? 1 : 0;
        } else if (offset / 4 == socketChanges) {
            if (write) reg &= uint16_t(~value);
            else value = reg;
        } else if (write) {
            const bool reset = offset / 4 == socketControl && !(reg & socketReset) && (value & socketReset);
            reg = uint16_t(value);
            if (card) {
                card->setPowered(cardOn());
                if (cardOn() && reset) card->reset();
            }
        }
        else value = size == 1 ? reg & 0xff : reg;
        return Imx1ClieAccess::ok;
    }
    if (offset < 0x200 || offset >= 0x300) return Imx1ClieAccess::unmapped;
    if (size != 2) return Imx1ClieAccess::width;
    const uint32_t group = offset & 0xf0, port = (offset & 15) / 2;
    if ((group <= 0x30 && port >= 4) || (offset & 1)) return Imx1ClieAccess::unmapped;
    switch (group) {
        case 0x00:
            if (write) return Imx1ClieAccess::sideEffect;
            value = asicPort(port);
            return Imx1ClieAccess::ok;
        case 0x10:
            if (write) asicDirection[port] = uint16_t(value);
            else value = asicDirection[port];
            return Imx1ClieAccess::ok;
        case 0x20:
        case 0x30:
            if (!write) value = asicLatch[port];
            else if (group == 0x20) asicLatch[port] |= uint16_t(value);
            else asicLatch[port] &= uint16_t(~value);
            return Imx1ClieAccess::ok;
        case 0x40:
        case 0x50:
        case 0xd0: {
            if (group == 0xd0 && port >= 4) return Imx1ClieAccess::unmapped;
            uint16_t& reg = asicOther[group == 0xd0 ? 8 + port : (group == 0x50 ? 4 : 0) + (port & 3)];
            if (group != 0xd0 && port >= 4) return Imx1ClieAccess::unmapped;
            if (write) reg = uint16_t(value);
            else value = reg;
            return Imx1ClieAccess::ok;
        }
        default: return Imx1ClieAccess::unmapped;
    }
}

inline Imx1ClieAccess Imx1ClieBoard::cardAccess(uint32_t address, uint32_t size, bool write, uint32_t& value) {
    if (size > 4 || (address & (size - 1))) return Imx1ClieAccess::width;
    if (!card) {
        if (!write) value = 0xffffffff;
        return Imx1ClieAccess::ok;
    }
    const uint32_t offset = address & 0x3fffff;
    const bool attribute = (address & 0x00c00000) == 0x00800000;
    return (attribute ? card->attribute(offset, size, write, value) : card->access(offset, size, write, value))
               ? Imx1ClieAccess::ok : Imx1ClieAccess::unmapped;
}

inline Imx1ClieAccess Imx1ClieBoard::lcdAccess(uint32_t offset, bool write, uint32_t& value) {
    if (offset >= 0x800) {
        uint16_t& entry = palette[(offset - 0x800) / 4];
        if (write) entry = uint16_t(value & 0xfff);
        else value = entry;
        return Imx1ClieAccess::ok;
    }
    const unsigned index = offset / 4;
    if (offset == 0x40) {
        // The start and end of frame bits, which a read clears. An underrun never happens here.
        if (write) return Imx1ClieAccess::sideEffect;
        value = frameStatus;
        frameStatus = 0;
        return Imx1ClieAccess::ok;
    }
    if (!write) {
        value = lcdc[index];
        return Imx1ClieAccess::ok;
    }
    if (value & ~imx1Clie::lcdcMasks[index]) return Imx1ClieAccess::reservedBits;
    if (index == 13 && !(value & 2)) frameClocks = 0;
    lcdc[index] = value;
    return Imx1ClieAccess::ok;
}

inline void Imx1ClieBoard::spiReset() {
    spiControl = spiInterrupts = spiPeriod = spiDma = spiRemaining = 0;
    spiTxCount = spiRxCount = 0;
    spiOverrun = false;
}

// Chapter 18. Master mode with no slave ready line, and no interrupts: the ROM polls.
inline Imx1ClieAccess Imx1ClieBoard::spiAccess(uint32_t offset, bool write, uint32_t& value) {
    switch (offset) {
        case 0x00:
            if (write) return Imx1ClieAccess::sideEffect;
            value = spiRxCount ? spiRx[0] : 0;
            if (spiRxCount) {
                --spiRxCount;
                for (unsigned n = 0; n < spiRxCount; ++n) spiRx[n] = spiRx[n + 1];
            }
            return Imx1ClieAccess::ok;
        case 0x04:
            if (!write) { value = 0; return Imx1ClieAccess::ok; }
            // Writes with the block off or the FIFO full are lost.
            if ((spiControl & 0x200) && spiTxCount < 8) spiTx[spiTxCount++] = uint16_t(value);
            return Imx1ClieAccess::ok;
        case 0x08:
            if (!write) { value = spiControl; return Imx1ClieAccess::ok; }
            if (value & ~0xffffu) return Imx1ClieAccess::reservedBits;
            if ((value & 0x200) && !(value & 0x400)) return Imx1ClieAccess::sideEffect;  // slave mode
            if (spiRemaining && ((value ^ spiControl) & ~0x100u)) {
                // Only turning the block off may cut an exchange short.
                if (value & 0x200) return Imx1ClieAccess::sideEffect;
                spiRemaining = 0;
            }
            // XCH stays set until the FIFO is sent; writing 0 to it does nothing.
            spiControl = (value & ~0x100u) | (spiRemaining ? 0x100 : 0);
            if (!(value & 0x200)) { spiTxCount = spiRxCount = 0; spiOverrun = false; }
            else if ((value & 0x100) && spiTxCount) {
                spiControl |= 0x100;
                if (!spiRemaining) spiRemaining = spiWordClocks();
            }
            return Imx1ClieAccess::ok;
        case 0x0c:
            if (write) {
                if (value & 0xff00) return Imx1ClieAccess::sideEffect;
                spiInterrupts = 0;
                return Imx1ClieAccess::ok;
            }
            // TE, TH, TF, RR, RH, RF and RO.
            value = (spiTxCount ? 0 : 1) | (spiTxCount <= 4 ? 2 : 0) | (spiTxCount == 8 ? 4 : 0) | (spiRxCount ? 8 : 0) |
                    (spiRxCount >= 4 ? 0x10 : 0) | (spiRxCount == 8 ? 0x20 : 0) | (spiOverrun ? 0x40 : 0);
            return Imx1ClieAccess::ok;
        case 0x10:
            if (write) return Imx1ClieAccess::sideEffect;
            // TXCNT and RXCNT (table 18-8), with the state machine field left 0.
            value = spiTxCount | (spiRxCount << 4);
            return Imx1ClieAccess::ok;
        case 0x14:
            // A wait between words isn't modelled.
            if (write && value) return Imx1ClieAccess::sideEffect;
            if (!write) value = spiPeriod;
            return Imx1ClieAccess::ok;
        case 0x18:
            if (write && value) return Imx1ClieAccess::sideEffect;
            if (!write) value = spiDma;
            return Imx1ClieAccess::ok;
        default:
            if (write) {
                if (value & ~1u) return Imx1ClieAccess::reservedBits;
                if (value) spiReset();
            } else value = 0;
            return Imx1ClieAccess::ok;
    }
}

inline void Imx1ClieBoard::spiExchanged() {
    const uint16_t sent = spiTx[0];
    --spiTxCount;
    for (unsigned n = 0; n < spiTxCount; ++n) spiTx[n] = spiTx[n + 1];
    // The converter works on bytes, the only word size the ROM uses.
    const uint16_t received = (spiControl & 15) == 7 ? converterExchange(uint8_t(sent)) : 0;
    if (spiRxCount < 8) spiRx[spiRxCount++] = received;
    else spiOverrun = true;
    if (spiTxCount) spiRemaining = spiWordClocks();
    else spiControl &= ~0x100u;
}

// ADS7846: a byte with bit 7 set starts a conversion. The 12-bit answer follows a busy clock, so it comes in the low
// seven bits of the next byte and the high five of the one after. A command can go out during that last byte.
inline uint8_t Imx1ClieBoard::converterExchange(uint8_t byte) {
    uint8_t in = 0;
    if (converterBytes) {
        --converterBytes;
        in = uint8_t(converterOut >> (8 * converterBytes));
    }
    if (byte & 0x80) {
        uint16_t sample = 0;
        switch ((byte >> 4) & 7) {
            case 1: sample = samples.y; break;
            case 2: sample = samples.battery; break;
            case 5: sample = samples.x; break;
            case 6: sample = samples.aux; break;
            default: break;
        }
        converterOut = uint32_t(sample & 0xfff) << 3;
        converterBytes = 2;
    }
    return in;
}

#endif
