#ifndef FROND_SOC_EIGER_H
#define FROND_SOC_EIGER_H

#include "soc_Windermere.h"

struct EigerLcd {
    uint32_t control = 0, palette[2]{}, frameBank = 0xc;
    bool decode(bool on, const WinLcdRead& read, WinFrame& out) const;
};

// CL-PS7110/7111 register decoding over the Psion machine's shared device blocks.
class Eiger {
   public:
    static constexpr uint32_t base = 0x80000000, bankSize = 0x1000;
    static constexpr uint32_t intStatus = 0x240, tickEoi = 0x680;
    static constexpr uint32_t newBatteryFlag = 1u << 12;

    Eiger(Windermere& blocks, bool secondBank) : blocks(blocks), secondBank(secondBank) {}
    struct Registers {
        uint32_t syscon[2]{}, sysFlags = 0;
        EigerLcd lcd;
        uint16_t touchX = 2048, touchY = 2048;
        uint32_t syncResult = 0, sync2 = 0, raw2 = 0, mask2 = 0;
        uint32_t extra[2]{}, debug[3]{};

        template <class A> void state(A& a) {
            a.DoBuffer32(syscon, 2).Do32(sysFlags);
            a.Do32(lcd.control).DoBuffer32(lcd.palette, 2).Do32(lcd.frameBank);
            a.Do16(touchX).Do16(touchY).Do32(syncResult).Do32(sync2).Do32(raw2).Do32(mask2);
            a.DoBuffer32(extra, 2).DoBuffer32(debug, 3);
            a.Require(lcd.frameBank < 16 && touchX < 4096 && touchY < 4096 && syncResult <= 0xffff &&
                      !((raw2 | mask2) >> 16), "Eiger registers");
        }
    };

    Registers& registers() { return regs; }
    void reset(bool cold);
    // Additional analogue inputs supplied by the board.
    uint16_t mainBattery = 3000, backupBattery = 3100, reference = 1000;
    uint16_t cardSupply = 0, dcJack = 0;
    std::function<uint16_t(uint8_t)> syncTransfer;
    std::function<uint16_t(uint8_t)> wideKeyboardRows;
    bool geofoxClock = false;
    bool mediaDetectHigh = false;
    WinAccess access(uint32_t offset, unsigned size, bool write, uint32_t& value);
    void advanceUarts(uint64_t now);
    void uartLines();
    bool lcdOn() const;
    bool cardEnabled() const { return secondBank && (regs.syscon[1] & (1u << 5)); }
    bool fixedBuzzer() const { return secondBank && (regs.syscon[1] & (1u << 14)); }
    bool wakeEnabled() const { return !(regs.syscon[0] & (1u << (secondBank ? 19 : 18))); }
    bool screen(bool standby, const WinLcdRead& read, WinFrame& out) const;
    void refreshKeyboard();
    bool keyboardWake() const;
    void setDigitiser(bool down, uint16_t x, uint16_t y);
    bool pending() const { return blocks.intc.status() || (regs.raw2 & regs.mask2); }
    bool irq() const { return blocks.intc.irq() || (regs.raw2 & regs.mask2); }

   private:
    Windermere& blocks;
    const bool secondBank;
    Registers regs;

    void setControl(unsigned bank, uint32_t value);
    uint32_t uartFlags(unsigned bank) const;
};

#endif
