#ifndef FROND_IMX1_CLIE_BOARD_H
#define FROND_IMX1_CLIE_BOARD_H

#include <algorithm>
#include <cstddef>
#include <cstdint>

// Which board the i.MX1 sits on. The Zodiac is the default.
enum class Imx1Board : uint8_t { zodiac, clieTj };

enum class Imx1ClieAccess { ok, unmapped, width, reservedBits, sideEffect };

// The parts of the CLIÉ TJ series board the Zodiac doesn't use: the LCD controller with its palette, SPI1 with an
// ADS7846-type converter, the AIPI registers, the key matrix, and the register bits Imx1Cgm and Imx1Sysctrl leave
// out. Imx1Bootstrap gives it its accesses and time only when the board is a CLIÉ. Chapters are MC9328MX1RM's.
class Imx1ClieBoard {
   public:
    // Key matrix bits: row (PA17 to PA19) times 3 plus column (PA20 to PA22), from the DAL's table at 0x280f0.
    enum Key : uint32_t {
        app1 = 1u << 0, app2 = 1u << 1, up = 1u << 2,
        app3 = 1u << 3, jogPush = 1u << 5,
        power = 1u << 6, app4 = 1u << 7, down = 1u << 8
    };
    static constexpr uint32_t keyMask = 0x1ef;
    static constexpr uint32_t rowPins = 7u << 17, columnPins = 7u << 20;

    // What the converter samples, as 12-bit answers.
    struct Samples { uint16_t x = 0, y = 0, battery = 0, aux = 0; };

    static bool owns(uint32_t address) {
        const uint32_t page = address & 0xfffff000;
        return page == 0x00205000 || page == 0x00213000 || page == 0x00200000 || page == 0x00210000 ||
               memoryStick(address);
    }
    static bool memoryStick(uint32_t address) { return (address & 0xfffff000) == 0x0021a000; }
    static const char* registerName(uint32_t address);
    Imx1ClieAccess access(uint32_t address, bool write, uint32_t& value);

    void setKeys(uint32_t pressed) { keys = pressed & keyMask; }
    uint32_t keysPressed() const { return keys; }
    void setSamples(const Samples& next) { samples = next; }
    const Samples& currentSamples() const { return samples; }
    // The column levels for port A's data, direction and in-use registers. A row that isn't driven low reads high.
    uint32_t columns(uint32_t data, uint32_t direction, uint32_t inUse) const {
        const uint32_t low = ((direction & inUse & ~data) & rowPins) >> 17;
        uint32_t levels = 7;
        for (unsigned row = 0; row < 3; ++row)
            if (low & (1u << row)) levels &= ~(keys >> (3 * row));
        return (levels & 7) << 20;
    }

    bool spiBusy() const { return spiRemaining != 0; }
    void advancePerclk2(uint64_t clocks) {
        advanceFrame(clocks);
        while (clocks && spiRemaining) {
            const uint64_t step = std::min<uint64_t>(clocks, spiRemaining);
            spiRemaining -= uint32_t(step);
            clocks -= step;
            if (!spiRemaining) spiExchanged();
        }
    }
    // PERCLK2 clocks until the word on the wire is through, 0 with none.
    uint64_t quietPerclk2() const { return spiRemaining; }

    // The picture the LCD controller shows.
    // PERCLK2 clocks in a frame (19.4.7 to 19.4.9): the pixel clock divider times the whole lines, blanking included.
    uint64_t framePeriod() const {
        const uint64_t line = uint64_t(lcdWidth()) + (lcdc[7] >> 26) + ((lcdc[7] >> 8) & 255) + (lcdc[7] & 255) + 5;
        const uint64_t lines = uint64_t(lcdHeight()) + (lcdc[8] >> 26) + ((lcdc[8] >> 8) & 255) + (lcdc[8] & 255);
        return ((lcdc[6] & 63) + 1) * line * std::max<uint64_t>(lines, 1);
    }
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
    // The Memory Stick controller's halfword registers from 0x21a000. Setup only: they read back.
    uint16_t memoryStickRegisters[10] = {};

    static constexpr uint32_t stateVersion = 1;
    template <class A> void state(A& a) {
        a.Do32(clockOutput).Do32(accessControl).Do32(keys);
        a.Do16(samples.x).Do16(samples.y).Do16(samples.battery).Do16(samples.aux);
        a.DoBuffer32(aipi, 6).DoBuffer32(lcdc, 16).DoBuffer16(palette, 256);
        a.Do32(spiControl).Do32(spiInterrupts).Do32(spiPeriod).Do32(spiDma).Do32(spiRemaining);
        a.DoBuffer16(spiTx, 8).DoBuffer16(spiRx, 8).Do32(spiTxCount).Do32(spiRxCount).DoBool(spiOverrun);
        a.Do32(converterOut).Do32(converterBytes).Do64(frameClocks).Do8(frameStatus);
        a.DoBuffer16(memoryStickRegisters, 10);
        a.Require(!(keys & ~keyMask) && spiTxCount <= 8 && spiRxCount <= 8 && converterBytes <= 2 && !(frameStatus & ~3), "clie board");
    }

   private:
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
// The command and FIFO registers move data, so they stay refused until there is a stick.
inline constexpr const char* memoryStickNames[10] = {nullptr, "MSHC.MSCS", nullptr, "MSHC.MSICS", "MSHC.MSPPCD",
                                                     "MSHC.MSC2", "MSHC.MSACD", "MSHC.MSFAECS", "MSHC.MSCLKD", "MSHC.MSDRQC"};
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
    if (memoryStick(address)) return (address & 0xfff) < 20 && !(address & 1) ? imx1Clie::memoryStickNames[(address & 0xfff) / 2] : nullptr;
    return nullptr;
}

inline Imx1ClieAccess Imx1ClieBoard::access(uint32_t address, bool write, uint32_t& value) {
    if (!registerName(address)) return Imx1ClieAccess::unmapped;
    if (memoryStick(address)) {
        // What the slot driver sets up and puts to sleep with no stick in. MSCS bit 15 resets and clears itself.
        uint16_t& reg = memoryStickRegisters[(address & 0xfff) / 2];
        if (write) reg = value & ((address & 0xfff) == 2 ? 0x7fff : 0xffff);
        else value = reg;
        return Imx1ClieAccess::ok;
    }
    if (address & 3) return Imx1ClieAccess::width;
    const uint32_t offset = address & 0xfff, page = address & 0xfffff000;
    if (page == 0x00205000) return lcdAccess(offset, write, value);
    if (page == 0x00213000) return spiAccess(offset, write, value);
    uint32_t& reg = aipi[(page == 0x00210000 ? 3 : 0) + offset / 4];
    if (write) reg = value;
    else value = reg;
    return Imx1ClieAccess::ok;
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
