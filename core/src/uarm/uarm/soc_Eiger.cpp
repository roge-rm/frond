#include "soc_Eiger.h"

namespace {
constexpr uint32_t uartEnable = 1u << 8, lcdEnable = 1u << 12, sirEnable = 1u << 15;
constexpr uint32_t powerOn = 1u << 15, resetPin = 1u << 13;
constexpr uint32_t startFlags = 0xf000, wakeLatch = 1u << 3;
constexpr uint32_t tx1 = 1u << 12, rx1 = 1u << 13, modem1 = 1u << 14;
constexpr uint32_t keyboard = 1u, kbd6 = 1u << 1, kbdWake = 1u << 3;
constexpr uint32_t tx2 = 1u << 12, rx2 = 1u << 13;

uint32_t accessMask(unsigned size) {
    return size == 4 ? UINT32_MAX : (1u << (8 * size)) - 1;
}
}

bool EigerLcd::decode(bool on, const WinLcdRead& read, WinFrame& out) const {
    const unsigned width = ((control >> 13 & 0x3f) + 1) * 16;
    const unsigned bpp = !(control & (1u << 30)) ? 1 : control & (1u << 31) ? 4 : 2;
    const unsigned bits = ((control & 0x1fff) + 1) * 128;
    const unsigned rowBits = width * bpp;
    if (bits < rowBits) return false;
    out.width = width;
    out.height = bits / rowBits;
    out.bpp = bpp;
    for (unsigned i = 0; i < 16; ++i)
        out.palette[i] = palette[i / 8] >> ((i % 8) * 4) & 15;
    out.level.assign(size_t(out.width) * out.height, 0);
    return !on || winLcdReadPixels(read, frameBank << 28, out);
}

bool Eiger::lcdOn() const { return regs.syscon[0] & lcdEnable; }

bool Eiger::screen(bool standby, const WinLcdRead& read, WinFrame& out) const {
    return regs.lcd.decode(lcdOn() && !standby, read, out);
}

void Eiger::refreshKeyboard() {
    if (wideKeyboardRows) {
        const uint16_t rows = wideKeyboardRows(blocks.gpio.kscan);
        blocks.gpio.input[WinGpio::a] = uint8_t(rows);
        auto& portB = blocks.gpio.input[WinGpio::b];
        portB = uint8_t((portB & 0xf0) | (rows >> 8));
        return;
    }
    if (!blocks.keyboardRows) return;
    auto& input = blocks.gpio.input[WinGpio::a];
    const uint8_t mask = regs.syscon[1] & kbd6 ? 0x3f : 0x7f;
    const bool wasDown = input & mask;
    const auto rows = blocks.keyboardRows(blocks.gpio.kscan);
    input = secondBank ? uint8_t((input & 0x80) | (rows & 0x7f)) : rows;
    if (secondBank && !wasDown && (input & mask)) regs.raw2 |= keyboard;
}

bool Eiger::keyboardWake() const {
    return (regs.raw2 & keyboard) && ((regs.syscon[1] & kbdWake) || (regs.mask2 & keyboard));
}

void Eiger::setDigitiser(bool down, uint16_t x, uint16_t y) {
    const auto irq = secondBank ? winIrq::eint2 : winIrq::eint3;
    if (down) {
        regs.touchX = x;
        regs.touchY = y;
        blocks.intc.raise(irq);
    } else {
        blocks.intc.clear(irq);
    }
}

void Eiger::reset(bool cold) {
    regs = {};
    regs.sysFlags = cold ? powerOn : resetPin;
    if (!secondBank) blocks.codec.fifoDepth = WinCodec::eigerDepth;
    for (auto& timer : blocks.timers) timer.ctrl = 0x80;
    for (auto& uart : blocks.uarts) uart.baudClock = 230400;
}

void Eiger::uartLines() {
    const uint32_t first = blocks.uarts[0].raw();
    const uint32_t second = secondBank ? blocks.uarts[1].raw() : 0;
    blocks.intc.raw = (blocks.intc.raw & ~(tx1 | rx1 | modem1)) |
                      (first & 2 ? tx1 : 0) | (first & 1 ? rx1 : 0) | (first & 4 ? modem1 : 0);
    regs.raw2 = (regs.raw2 & ~(tx2 | rx2)) | (second & 2 ? tx2 : 0) | (second & 1 ? rx2 : 0);
}

void Eiger::advanceUarts(uint64_t now) {
    blocks.timeNs = now;
    blocks.uarts[0].advanceTo(now);
    if (secondBank) blocks.uarts[1].advanceTo(now);
    uartLines();
}

void Eiger::setControl(unsigned bank, uint32_t value) {
    const uint32_t previous = regs.syscon[bank];
    regs.syscon[bank] = value & 0x00ffffff;
    auto& uart = blocks.uarts[bank];
    const uint32_t uartControl = (value & uartEnable ? 1u : 0u) | (!bank && (value & sirEnable) ? 4u : 0u);
    if (uart.con != uartControl) {
        uart.con = uartControl;
        if (uart.changed) uart.changed();
    }
    if (bank) {
        if (((previous ^ value) & (1u << 14)) && blocks.buzzerChanged) blocks.buzzerChanged();
        return;
    }
    blocks.gpio.kscan = value & 15;
    if (secondBank) refreshKeyboard();
    for (unsigned n = 0; n < 2; ++n) {
        const uint32_t ctl = value >> (4 + n * 2);
        blocks.timers[n].ctrl = 0x80 | (ctl & 1 ? 0x40 : 0) | (ctl & 2 ? 8 : 0);
    }
    if (!secondBank) blocks.codec.setConfig(value >> 13 & 3);
    const uint32_t buzzer = value >> 9 & 3;
    const bool buzzerChanged = buzzer != blocks.bzcont || ((value ^ previous) & 0x30);
    blocks.bzcont = buzzer;
    if (buzzerChanged && blocks.buzzerChanged) blocks.buzzerChanged();
}

uint32_t Eiger::uartFlags(unsigned bank) const {
    const auto& uart = blocks.uarts[bank];
    const uint32_t flags = uart.flags();
    return (flags & 8 ? 1u << 11 : 0) | (flags & 0x10 ? 1u << 22 : 0) |
           (flags & 0x20 ? 1u << 23 : 0) | (!bank ? (flags & 7) << 8 : 0);
}

WinAccess Eiger::access(uint32_t offset, unsigned size, bool write, uint32_t& value) {
    if ((size != 1 && size != 2 && size != 4) || (offset & (size - 1)) ||
        offset >= (secondBank ? 2 : 1) * bankSize) return WinAccess::unknown;

    const uint32_t word = offset & ~3u;
    const unsigned lane = offset & 3u;
    const uint32_t mask = accessMask(size) << (8 * lane);
    uint32_t v = write ? (value << (8 * lane)) & mask : 0;
    auto rw = [&](uint32_t& reg) {
        if (write) reg = (reg & ~mask) | v;
        else v = reg;
    };

    if (word == 0 || word == 0x40 || word == 0x80 || word == 0xc0) {
        const auto quietBuzzer = [&] { return blocks.gpio.output(WinGpio::d, 7) && blocks.gpio.pin(WinGpio::d, 7); };
        const bool wasQuiet = secondBank && write && quietBuzzer();
        const bool portE = word >= 0x80;
        const bool direction = word & 0x40;
        if (portE && lane) {
            if (write) return WinAccess::unknown;
            value = 0;
            return WinAccess::ok;
        }
        for (unsigned i = lane; i < (portE ? 1 : lane + size); ++i) {
            const auto port = WinGpio::Port(portE ? unsigned(WinGpio::e) : i);
            if (write) {
                auto& reg = direction ? blocks.gpio.ddr[port] : blocks.gpio.data[port];
                reg = uint8_t(v >> (8 * i));
            } else {
                if (!direction && (port == WinGpio::a || (port == WinGpio::b && wideKeyboardRows)))
                    refreshKeyboard();
                uint8_t byte = direction ? blocks.gpio.ddr[port] : blocks.gpio.read(port);
                if (!direction && port == WinGpio::b && cardEnabled())
                    byte = uint8_t((byte & ~1u) | (blocks.gpio.input[port] & 1u));
                v |= uint32_t(byte) << (8 * i);
            }
        }
        if (write && blocks.pinsChanged) blocks.pinsChanged();
        if (write && secondBank && quietBuzzer() != wasQuiet && blocks.buzzerChanged) blocks.buzzerChanged();
    } else {
        switch (word) {
            case 0x100: case 0x1100: {
                const unsigned bank = word / bankSize;
                uint32_t control = regs.syscon[bank];
                rw(control);
                if (write) setControl(bank, control);
                break;
            }
            case 0x140:
                if (write) return WinAccess::unknown;
                v = regs.sysFlags | uartFlags(0) | ((blocks.rtc.sub >> 9) << 16) |
                    (mediaDetectHigh ? 1u : 0u) | (blocks.power.mains ? 2u : 0u) | (blocks.power.wakeLevel ? 4u : 0u) |
                    (blocks.power.flags & Windermere::wuon ? wakeLatch : 0) |
                    (blocks.codec.transmitFull() ? 1u << 25 : 0) |
                    (!blocks.codec.rxCount ? 1u << 24 : 0);
                break;
            case 0x180: rw(blocks.memcfg1); break;
            case 0x1c0: rw(blocks.memcfg2); break;
            case 0x200:
                rw(blocks.dramcfg);
                blocks.dramcfg &= 0xff;
                break;
            case intStatus:
                if (write) return WinAccess::unknown;
                v = blocks.intc.raw;
                break;
            case 0x280:
                rw(blocks.intc.enabled);
                blocks.intc.enabled &= winIrq::allMask;
                break;
            case 0x2c0: rw(regs.lcd.control); break;
            case 0x300: case 0x340: {
                auto& timer = blocks.timers[word == 0x340];
                rw(timer.value);
                if (write) {
                    timer.load = (timer.value &= 0xffff);
                    if (word == 0x300 && blocks.buzzerChanged) blocks.buzzerChanged();
                }
                break;
            }
            case 0x380: {
                auto& rtc = blocks.rtc;
                uint32_t seconds = rtc.seconds;
                rw(seconds);
                if (write) {
                    // Geofox and Osaris set 10:10 on 1997-01-01 and 1998-01-01, respectively.
                    const bool defaultTime = geofoxClock ? seconds == 0xfa5cf478 :
                                             secondBank ? seconds == 0xfc3e27f8 : WinRtc::epocDefaultTime(seconds);
                    if (!rtc.keepNextSet || !defaultTime) rtc.seconds = seconds;
                    rtc.endColdStart();
                }
                break;
            }
            case 0x3c0: rw(blocks.rtc.match); break;
            case 0x400: rw(blocks.pumpcon); break;
            case 0x440:
                if (write && !lane) blocks.codec.write(uint8_t(v));
                if (!write && !lane) v = blocks.codec.read();
                break;
            case 0x480: case 0x1480: {
                auto& uart = blocks.uarts[word / bankSize];
                if (write && !lane) uart.write(uint8_t(v), blocks.timeNs);
                if (!write && lane < 2) v = uart.read();
                break;
            }
            case 0x4c0: case 0x14c0: {
                auto& uart = blocks.uarts[word / bankSize];
                uint32_t line = uart.br | uart.fcr << 12;
                rw(line);
                if (write) {
                    uart.br = line & 0xfff;
                    uart.fcr = line >> 12 & 0x7f;
                    if (uart.changed) uart.changed();
                }
                break;
            }
            case 0x500:
                if (!write) {
                    v = regs.syncResult;
                    blocks.intc.clear(winIrq::sspEnd);
                } else if (v & (1u << 13)) {
                    // The transfer completes in the same access.
                    if (syncTransfer) regs.syncResult = syncTransfer(uint8_t(v));
                    else switch (v & 0xff) {
                        case 0x0c: regs.syncResult = 0; break;
                        case 0xc1: regs.syncResult = regs.touchX; break;
                        case 0x81: regs.syncResult = regs.touchY; break;
                        case 0x91: regs.syncResult = mainBattery; break;
                        case 0xd1: regs.syncResult = backupBattery; break;
                        case 0xa1: regs.syncResult = reference; break;
                        case 0xe1: regs.syncResult = cardSupply; break;
                        case 0xb1: regs.syncResult = dcJack; break;
                        case 0xf1: regs.syncResult = 0; break;
                        default: regs.syncResult = 0xffff; break;
                    }
                    blocks.intc.raise(winIrq::sspEnd);
                }
                break;
            case 0x540: rw(regs.lcd.palette[0]); break;
            case 0x580: rw(regs.lcd.palette[1]); break;
            case 0x5c0:
                if (!write) return WinAccess::unknown;
                regs.sysFlags &= ~startFlags;
                blocks.power.flags &= ~Windermere::wuon;
                break;
            case tickEoi:
                if (!write) return WinAccess::unknown;
                if (blocks.intc.status() & (1u << winIrq::tick)) ++blocks.tickAcks;
                blocks.intc.clear(winIrq::tick);
                blocks.intc.clear(winIrq::watchdog);
                break;
            case 0x600: case 0x640: case 0x6c0: case 0x700: case 0x740: case 0x7c0: {
                if (!write) return WinAccess::unknown;
                constexpr unsigned eoi[] = {winIrq::batteryLow, winIrq::mediaChange, winIrq::tick,
                                            winIrq::tc1, winIrq::tc2, winIrq::rtcMatch, 14, winIrq::codec};
                blocks.intc.clear(eoi[(word - 0x600) / 0x40]);
                break;
            }
            case 0x780:
                if (!write) return WinAccess::unknown;
                blocks.uarts[0].modemChanged = false;
                break;
            case 0x800: case 0x840:
                if (!write) return WinAccess::unknown;
                blocks.power.flags &= ~Windermere::wuon;
                if (word == 0x800) {
                    ++blocks.power.halts;
                    blocks.haltRequested = true;
                } else {
                    ++blocks.power.standbys;
                    blocks.standbyRequested = true;
                }
                break;
            case 0xb00: case 0xb04: case 0xb08: rw(regs.debug[(word - 0xb00) / 4]); break;
            case 0x1000:
                rw(regs.lcd.frameBank);
                regs.lcd.frameBank &= 15;
                break;
            case 0x1140:
                if (write) return WinAccess::unknown;
                v = uartFlags(1) | (1u << 3);  // SSI2 has an empty receive FIFO.
                break;
            case 0x1240:
                if (write) return WinAccess::unknown;
                v = regs.raw2;
                break;
            case 0x1280: rw(regs.mask2); regs.mask2 &= 0xffff; break;
            case 0x12c0:
                // The Osaris ROM stores a 9-bit count minus one here.
                rw(regs.extra[0]);
                regs.extra[0] &= 0x1ff;
                break;
            case 0x1500:
                if (size != 4) return WinAccess::unknown;
                // There is no SSI2 peripheral on the Osaris. Writes do not supply RX data.
                if (write) regs.sync2 = v & 0xffff;
                break;
            case 0x1700:
                if (!write) return WinAccess::unknown;
                regs.raw2 &= ~keyboard;
                break;
            case 0x1800:
                // The Osaris ROM's bank-two control strobe. Its external effect is unknown.
                if (!write) return WinAccess::unknown;
                break;
            default: return WinAccess::unknown;
        }
    }
    uartLines();
    if (!write) value = (v & mask) >> (8 * lane);
    return WinAccess::ok;
}
