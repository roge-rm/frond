#include "omap2420_display.h"

#include <algorithm>

#include "mem.h"

namespace {

constexpr unsigned sysConfig = 0x10;
constexpr unsigned sysStatus = 0x14;
constexpr unsigned irqStatus = 0x18;
constexpr unsigned irqEnable = 0x1c;
constexpr unsigned control = 0x40;
constexpr unsigned frameDone = 1;
constexpr unsigned lcdEnable = 1;
constexpr unsigned lcdRfbi = 1u << 11;
constexpr unsigned sizeLcd = 0x7c;
constexpr unsigned defaultColor = 0x4c;
constexpr unsigned gfxBase = 0x80;
constexpr unsigned vid1Base = 0xbc;
constexpr unsigned vid2Base = 0x14c;

constexpr unsigned rfbiPixelCount = 0x44;
constexpr unsigned rfbiCommand = 0x4c;
constexpr unsigned rfbiParameter = 0x50;
constexpr unsigned rfbiData = 0x54;
constexpr unsigned rfbiRead = 0x58;
constexpr unsigned rfbiStatus = 0x5c;
constexpr unsigned rfbiConfig0 = 0x60;
constexpr unsigned rfbiConfig1 = 0x78;
constexpr unsigned rfbiEnable = 1;
constexpr unsigned rfbiInternalTrigger = 1 << 4;

constexpr unsigned epsonPllDiv = 0x04;
constexpr unsigned epsonPllMode = 0x0c;
constexpr unsigned epsonMemBankActivate = 0x10;
constexpr unsigned epsonMemBankStatus = 0x14;
constexpr unsigned epsonDisplayMode = 0x68;
constexpr unsigned epsonOutputWindow = 0x7c;
constexpr unsigned epsonFormat = 0x8c;
constexpr unsigned epsonDataSource = 0x8e;
constexpr unsigned epsonPixelPort = 0x90;
constexpr unsigned epsonPowerSave = 0xe6;
constexpr unsigned epsonDisplayStatus = 0xe8;

constexpr unsigned xyMask = 0x7ff;
constexpr unsigned rgb565 = 6;

template <typename Value, size_t count>
auto& reg(std::array<Value, count>& registers, unsigned offset) {
    return registers[offset / sizeof(Value)];
}

template <typename Value, size_t count>
auto reg(const std::array<Value, count>& registers, unsigned offset) {
    return registers[offset / sizeof(Value)];
}

uint16_t toRgb565(uint32_t rgb888) {
    return ((rgb888 >> 8) & 0xf800) | ((rgb888 >> 5) & 0x07e0) | ((rgb888 >> 3) & 0x001f);
}

}  // namespace

Omap2420Display::Omap2420Display(bool n810)
    : Omap2420Display(n810 ? Panel::n810 : Panel::n800) {}

Omap2420Display::Omap2420Display(Panel panel)
    : panel(panel), rows(panel == Panel::e90Inner ? 352 : height), screen(width * height) {
    // The stock kernel uses the external controller clock and timings left by NOLO.
    reg(dispc, gfxBase + 0x30) = 1;
    reg(dispc, vid1Base + 0x20) = 1;
    reg(dispc, vid2Base + 0x20) = 1;
    blizzard[0x00 / 2] = 0xa4;
    if (panel == Panel::e90Inner) blizzard[0x02 / 2] = 2;  // Pin setting the E90's driver insists on.
    blizzard[0x08 / 2] = 6;
    blizzard[epsonPllMode / 2] = 1;
    blizzard[0x0e / 2] = 2 << 3;
    blizzard[epsonMemBankActivate / 2] = 1;
    blizzard[0x2a / 2] = width / 8;
    blizzard[0x2c / 2] = 40;
    blizzard[0x2e / 2] = rows & 0xff;
    blizzard[0x30 / 2] = rows >> 8;
    blizzard[0x32 / 2] = 16;
    blizzard[0x34 / 2] = 0x94;
    blizzard[0x38 / 2] = 0x83;
    blizzard[epsonDisplayMode / 2] = 1;
    blizzard[epsonFormat / 2] = 1;
}

bool Omap2420Display::access(uint32_t addr, unsigned size, bool write, uint32_t& value,
                             uint64_t now, ArmMem* mem) {
    if (addr < base || addr - base >= aperture || size != 4 || (addr & 3)) return false;
    unsigned offset = (addr - base) & 0x3ff;
    switch ((addr - base) >> 10) {
        case 0:
            if (write) writeDss(offset, value);
            else value = readDss(offset);
            break;
        case 1:
            if (write) {
                writeDispc(offset, value, now);
            } else if (offset == sysStatus && dispcResetBusy) {
                value = 0;  // RESETDONE clears until the reset finishes.
                dispcResetBusy = false;
            } else {
                value = readDispc(offset);
            }
            break;
        case 2:
            if (write) writeRfbi(offset, value);
            else value = readRfbi(offset);
            break;
    }
    if (write) scheduleTransfer(now, mem);
    return true;
}

uint32_t Omap2420Display::readDss(unsigned offset) const {
    switch (offset) {
        case 0: return 0x10;
        case sysStatus: return 1;
        case irqStatus: return irq();
        default: return offset < dss.size() * 4 ? reg(dss, offset) : 0;
    }
}

void Omap2420Display::writeDss(unsigned offset, uint32_t value) {
    if (offset >= dss.size() * 4 || offset == 0 || offset == sysStatus || offset == irqStatus)
        return;
    if (offset == sysConfig && (value & 2)) dss.fill(0);
    reg(dss, offset) = offset == sysConfig ? value & ~2u : value;
}

uint32_t Omap2420Display::readDispc(unsigned offset) const {
    switch (offset) {
        case 0: return 0x20;
        case sysStatus: return 1;
        case 0xa8:
        case vid1Base + 0x18:
        case vid2Base + 0x18: return 256;
        default: return offset < dispc.size() * 4 ? reg(dispc, offset) : 0;
    }
}

void Omap2420Display::writeDispc(unsigned offset, uint32_t value, uint64_t now) {
    if (offset >= dispc.size() * 4 || offset == 0 || offset == sysStatus) return;
    switch (offset) {
        case sysConfig:
            if (value & 2) {
                dispc.fill(0);
                reg(dispc, gfxBase + 0x30) = 1;
                reg(dispc, vid1Base + 0x20) = 1;
                reg(dispc, vid2Base + 0x20) = 1;
                dispcResetBusy = dispcResetModelled;
                if (dispcResetModelled) reg(dispc, 0x70) = 0x00010001;  // LCD and pixel clocks divide by one.
                transferActive = false;
                transferDeadline = UINT64_MAX;
            }
            value &= ~2u;
            break;
        case irqStatus:
            value = reg(dispc, irqStatus) & ~value;
            break;
        case control:
            if ((reg(dispc, control) & (lcdRfbi | lcdEnable)) == lcdEnable &&
                !(value & lcdEnable) && transferDeadline == UINT64_MAX)
                transferDeadline = now + 64;
            value &= ~0x60u;
            break;
    }
    reg(dispc, offset) = value;
}

uint32_t Omap2420Display::readRfbi(unsigned offset) const {
    switch (offset) {
        case 0: return 0x10;
        case sysStatus: return 1;
        case rfbiRead: return rfbiReadData;
        case rfbiStatus: return transferActive;
        default: return offset < rfbi.size() * 4 ? reg(rfbi, offset) : 0;
    }
}

unsigned Omap2420Display::rfbiChipSelect() const {
    // The select field is zero for no device and one or two for CS0 or CS1.
    return panel == Panel::e90Inner ? (reg(rfbi, control) >> 2) & 3u : 1;
}

void Omap2420Display::accessRfbiCs1(unsigned offset, uint32_t value) {
    const bool read = offset == rfbiRead;
    if (read) rfbiReadData = 0;
    if (rfbiChipSelect() != 2 || !rfbiCs1) return;

    constexpr std::array<unsigned, 4> busWidths{8, 9, 12, 16};
    const unsigned bits = busWidths[reg(rfbi, rfbiConfig1) & 3];
    const unsigned mask = (1u << bits) - 1;
    const auto cycle = offset == rfbiCommand ? RfbiCycle::command :
                       offset == rfbiParameter ? RfbiCycle::parameter :
                       offset == rfbiData ? RfbiCycle::data : RfbiCycle::read;
    const uint16_t result = rfbiCs1(rfbiCs1Context, cycle, value & mask, bits);
    if (read) rfbiReadData = result & mask;
}

void Omap2420Display::writeRfbi(unsigned offset, uint32_t value) {
    if (offset >= rfbi.size() * 4 || offset == 0 || offset == sysStatus) return;
    if (offset >= rfbiCommand && offset <= rfbiRead && rfbiChipSelect() != 1) {
        accessRfbiCs1(offset, value);
        reg(rfbi, offset) = value;
        return;
    }
    const bool wide = (reg(rfbi, rfbiConfig0) & 3) == 3;
    switch (offset) {
        case sysConfig:
            if (value & 2) {
                rfbi.fill(0);
                transferPending = false;
                if (transferActive) transferDeadline = UINT64_MAX;
                transferActive = false;
                blizzardIndex = 0;
                rfbiReadData = 0;
            }
            value &= ~2u;
            break;
        case control: {
            const auto old = reg(rfbi, control);
            const unsigned select = (value >> 2) & 3;
            const bool connected = panel != Panel::e90Inner || select == 1 || (select == 2 && !cover.empty());
            if (panel == Panel::e90Inner && ((old ^ value) & 12)) {
                transferActive = transferPending = false;
                transferDeadline = UINT64_MAX;
            }
            if (!(value & rfbiEnable) || !connected) {
                transferPending = false;
                if (transferActive) transferDeadline = UINT64_MAX;
                transferActive = false;
            } else if (!(old & rfbiEnable) || (value & rfbiInternalTrigger)) {
                transferPending = true;
            }
            value &= ~rfbiInternalTrigger;
            break;
        }
        case rfbiCommand:
            blizzardIndex = value & 0xfe;
            if (blizzardIndex == epsonPixelPort) directPixel = 0;
            break;
        case rfbiParameter:
            if (wide && blizzardIndex == epsonPixelPort) writePixel(value);
            else writeBlizzard(value);
            break;
        case rfbiData:
            if (wide) writePixel(value);
            else writeBlizzard(value);
            break;
        case rfbiRead:
            rfbiReadData = readBlizzard();
            if (wide) rfbiReadData |= uint16_t(readBlizzard()) << 8;
            break;
        case rfbiStatus: return;
    }
    reg(rfbi, offset) = value;
}

uint8_t Omap2420Display::readBlizzard() {
    const unsigned index = blizzardIndex;
    blizzardIndex += 2;
    switch (index) {
        case epsonPllDiv:
            return blizzard[index / 2] | ((blizzard[epsonPllMode / 2] & 1) &&
                                                 !(blizzard[epsonPowerSave / 2] & 3) ? 0x80 : 0);
        case epsonPllMode:
            return blizzard[index / 2] | ((blizzard[epsonPowerSave / 2] & 3) ? 2 : 0);
        case epsonMemBankStatus: return blizzard[epsonMemBankActivate / 2] & 1;
        case epsonDisplayStatus: return blizzard[index / 2] | (transferActive ? 0x80 : 0);
        default: return blizzard[index / 2];
    }
}

void Omap2420Display::writeBlizzard(uint8_t value) {
    const unsigned index = blizzardIndex;
    blizzardIndex += 2;
    switch (index) {
        case 0:
        case 0x02:
        case epsonMemBankStatus: return;
        case epsonPllDiv: value &= 0x3f; break;
        case epsonDataSource: directPixel = 0; break;
        case epsonDisplayStatus: value &= 0x03; break;
    }
    blizzard[index / 2] = value;
}

Omap2420Display::Window Omap2420Display::window(unsigned firstRegister) const {
    const auto coord = [&](unsigned offset) {
        const unsigned index = firstRegister / 2 + offset;
        return unsigned(blizzard[index]) | ((unsigned(blizzard[index + 1]) & 7) << 8);
    };
    const unsigned x = coord(0);
    const unsigned y = coord(2);
    const unsigned right = coord(4);
    const unsigned bottom = coord(6);
    return {x, y, right >= x ? right - x + 1 : 0, bottom >= y ? bottom - y + 1 : 0};
}

void Omap2420Display::writePixel(uint16_t value) {
    const auto out = window(epsonOutputWindow);
    if (!out.w || directPixel >= out.w * out.h || blizzard[epsonFormat / 2] != 1) return;
    const unsigned x = out.x + directPixel % out.w;
    const unsigned y = out.y + directPixel / out.w;
    ++directPixel;
    if (x < width && y < rows) screen[y * width + x] = value;
}

void Omap2420Display::scheduleTransfer(uint64_t now, ArmMem* mem) {
    if (!transferPending || transferDeadline != UINT64_MAX || (rfbiChipSelect() != 1 && cover.empty()) ||
        (reg(dispc, control) & (lcdRfbi | lcdEnable)) != (lcdRfbi | lcdEnable))
        return;
    const uint32_t count = reg(rfbi, rfbiPixelCount);
    if (!count) return;
    transferPending = false;
    transferActive = true;
    transferMem = mem;
    // RFBI transfers one 16-bit pixel per external bus beat.
    transferDeadline = now + 64 + std::min(count, width * rows) * 16;
}

bool Omap2420Display::irq() const { return reg(dispc, irqStatus) & reg(dispc, irqEnable); }

void Omap2420Display::tick(uint64_t now) {
    if (transferDeadline == UINT64_MAX || now < transferDeadline) return;
    transferDeadline = UINT64_MAX;
    if (transferActive) {
        transferFrame();
        if (!cover.empty() && (reg(dispc, 0x60) & 0x7ff) <= ((reg(dispc, 0x7c) >> 16) & 0x7ff))
            reg(dispc, irqStatus) |= 1u << 6;  // Programmed line crossed during RFBI scanout.
        transferActive = false;
        ++completedFrames;
    }
    reg(dispc, irqStatus) |= frameDone;
    scheduleTransfer(now, transferMem);
}

void Omap2420Display::readPlane(unsigned offset, unsigned lcdWidth, unsigned lcdHeight,
                                uint16_t* output) const {
    const bool gfx = offset == gfxBase;
    const uint32_t attr = reg(dispc, offset + (gfx ? 0x20 : 0x10));
    const bool unpacked = panel == Panel::e90Inner && ((attr >> 1) & 15) == 8;
    if (!(attr & 1) || (!unpacked && ((attr >> 1) & 15) != rgb565) || (attr & (1u << (gfx ? 8 : 16))))
        return;

    const uint32_t size = reg(dispc, offset + 0x0c);
    const unsigned planeWidth = (size & xyMask) + 1;
    const unsigned planeHeight = ((size >> 16) & xyMask) + 1;
    const uint32_t position = reg(dispc, offset + 0x08);
    const unsigned x = position & xyMask;
    const unsigned y = (position >> 16) & xyMask;
    if (x >= lcdWidth || y >= lcdHeight) return;

    const int64_t pixelIncrement =
        static_cast<int32_t>(reg(dispc, offset + (gfx ? 0x30 : 0x20)));
    const int64_t pixelStep = pixelIncrement + (unpacked ? 3 : 1);
    const int64_t rowIncrement =
        static_cast<int32_t>(reg(dispc, offset + (gfx ? 0x2c : 0x1c)));
    const int64_t rowStep = (planeWidth - 1) * pixelStep + (unpacked ? 3 : 1) + rowIncrement;
    const unsigned rowPixels = std::min(planeWidth, lcdWidth - x);
    for (unsigned row = 0; row < std::min(planeHeight, lcdHeight - y); ++row) {
        const int64_t rowAddress = reg(dispc, offset) + row * rowStep;
        if (rowAddress < 0 || rowAddress > UINT32_MAX - 1) continue;
        uint16_t* dest = output + (row + y) * lcdWidth + x;
        if (unpacked) {
            for (unsigned i = 0; i < rowPixels; ++i) {
                const int64_t addr = rowAddress + i * pixelStep;
                if (addr < 0 || addr > UINT32_MAX - 3 || (addr & 3)) continue;
                if ((addr < 0x70000000 || addr >= 0x80000000) && !memIsBufferRange(transferMem, addr, 4, false))
                    continue;
                uint32_t pixel = 0;
                if (memAccess(transferMem, addr, 4, false, &pixel)) dest[i] = toRgb565(pixel);
            }
            continue;
        }
        const bool contiguous = pixelStep == 2 &&
                                memIsBufferRange(transferMem, rowAddress, rowPixels * 2, false);
        for (unsigned pixel = 0; pixel < rowPixels;) {
            const int64_t addr = rowAddress + pixel * pixelStep;
            const unsigned remaining = rowPixels - pixel;
            if (contiguous && !(addr & 7) && remaining >= 4) {
                unsigned burst = 32;
                while (burst > remaining) burst /= 2;
                // The bus loads 64-bit words and the destination can start at any pixel.
                std::array<uint64_t, 8> words;
                if (memAccess(transferMem, addr, burst * 2, false, words.data())) {
                    for (unsigned i = 0; i < burst; ++i)
                        dest[pixel + i] = words[i / 4] >> ((i % 4) * 16);
                }
                pixel += burst;
                continue;
            }
            if (contiguous || (addr >= 0 && addr < UINT32_MAX &&
                               memIsBufferRange(transferMem, addr, 2, false))) {
                if (addr & 1) {
                    uint8_t lo, hi;
                    if (memAccess(transferMem, addr, 1, false, &lo) &&
                        memAccess(transferMem, addr + 1, 1, false, &hi))
                        dest[pixel] = lo | (uint16_t(hi) << 8);
                } else {
                    memAccess(transferMem, addr, 2, false, dest + pixel);
                }
            }
            ++pixel;
        }
    }
}

void Omap2420Display::transferFrame() {
    if (transferMem && rfbiChipSelect() == 2 && !cover.empty()) {
        const unsigned w = std::min((reg(dispc, sizeLcd) & xyMask) + 1, 240u);
        const unsigned h = std::min(((reg(dispc, sizeLcd) >> 16) & xyMask) + 1, 320u);
        transferPixels.assign(w * h, toRgb565(reg(dispc, defaultColor)));
        readPlane(gfxBase, w, h, transferPixels.data());
        const auto count = std::min(reg(rfbi, rfbiPixelCount), w * h);
        for (unsigned i = 0; i < count; ++i) cover[i / w * 240 + i % w] = transferPixels[i];
        return;
    }
    // The E90 sends 24-bit pixels, format 3.
    const uint8_t format = blizzard[epsonFormat / 2];
    if (!transferMem || (format != 1 && (format != 3 || panel != Panel::e90Inner)) ||
        (reg(rfbi, rfbiConfig0) & 3) != 3 || !(reg(rfbi, control) & (1u << 2)))
        return;

    const auto out = window(epsonOutputWindow);
    if (!out.w || !out.h || out.x >= width || out.y >= rows) return;

    const unsigned lcdWidth = std::min((reg(dispc, sizeLcd) & xyMask) + 1, width);
    const unsigned lcdHeight = std::min(((reg(dispc, sizeLcd) >> 16) & xyMask) + 1, rows);
    const auto count = std::min(reg(rfbi, rfbiPixelCount), lcdWidth * lcdHeight);
    transferPixels.assign(lcdWidth * lcdHeight, toRgb565(reg(dispc, defaultColor)));
    readPlane(gfxBase, lcdWidth, lcdHeight, transferPixels.data());
    readPlane(vid1Base, lcdWidth, lcdHeight, transferPixels.data());
    readPlane(vid2Base, lcdWidth, lcdHeight, transferPixels.data());

    for (unsigned y = 0; y < std::min(out.h, rows - out.y); ++y) {
        const unsigned sourceRow = y * lcdHeight / out.h;
        for (unsigned x = 0; x < std::min(out.w, width - out.x); ++x) {
            const unsigned source = sourceRow * lcdWidth + x * lcdWidth / out.w;
            if (source < count) screen[(out.y + y) * width + out.x + x] = transferPixels[source];
        }
    }
}

bool Omap2420Display::panelVisible() const {
    return panelAwake && panelOn && !(blizzard[epsonPowerSave / 2] & 3) &&
           (blizzard[epsonDisplayMode / 2] & 1);
}

void Omap2420Display::resetPanel() {
    panelSelected = false;
    panelAwake = false;
    panelOn = false;
    panelDiagnostic = false;
    panelCommand = 0;
    panelReadIndex = 0;
    panelFormat = 0x70;
    panelGamma = 1;
    panelAccess = 0;
}

void Omap2420Display::selectPanel(bool selected) {
    if (panelSelected != selected) {
        panelCommand = 0;
        panelReadIndex = 0;
        panelSelected = selected;
    }
}

uint32_t Omap2420Display::exchangePanel(uint32_t tx, unsigned bits, bool read) {
    if (!panelSelected) return 0;
    if (panel == Panel::e90Inner) {
        // The E90 packs up to three 9-bit words in a transfer, and a long read starts with a
        // dummy clock. Its driver takes module 0x46 as the 800x352 panel. Other ID bytes are guesses.
        if (!read && bits > 9 && bits % 9 == 0) {
            for (unsigned left = bits; left; left -= 9) exchangePanel((tx >> (left - 9)) & 0x1ff, 9, false);
            return 0;
        }
        if (read && (panelCommand == 0x04 || panelCommand == 0x09)) {
            const unsigned bytes = panelCommand == 0x04 ? 4 : 5, index = panelReadIndex++;
            const uint64_t reply = panelCommand == 0x04 ? 0x450146 :
                nokiaE90PanelStatus(panelAwake, panelOn, panelFormat, panelGamma, panelAccess);
            return index < bytes ? ((reply << 7) >> (8 * (bytes - 1 - index))) & 0xff : 0;
        }
    }
    if (bits != 8 && bits != 9) return 0;
    if (!read) {
        if (bits != 9) return 0;
        if (tx & 0x100) {
            if (panelCommand == 0x3a) panelFormat = tx;
            if (panelCommand == 0x26) panelGamma = tx;
            if (panelCommand == 0x36) panelAccess = tx;
            return 0;
        }
        panelCommand = tx;
        panelReadIndex = 0;
        switch (panelCommand) {
            case 0x01:
                resetPanel();
                panelSelected = true;
                break;
            case 0x10: panelAwake = false; break;
            case 0x11:
                panelAwake = true;
                panelDiagnostic = !panelDiagnostic;
                break;
            case 0x28: panelOn = false; break;
            case 0x29: panelOn = true; break;
        }
        return 0;
    }

    const unsigned index = panelReadIndex++;
    switch (panelCommand) {
        case 0x04:
            if (index == 0) return panel == Panel::n810 ? 0x83 : 0x45;
            if (index == 1) return panel == Panel::n810 ? 0x88 : 0x01;
            return 0;
        case 0x07:
        case 0x08:
        case 0x06: {
            const uint16_t pixel = screen[0];
            const bool green = panelCommand == 0x07;
            const unsigned component = panelCommand == 0x06 ? pixel >> 11 :
                                 green ? (pixel >> 5) & 0x3f : pixel & 0x1f;
            if (panelFormat == 0x70)
                return green ? (component << 2) | (component >> 4) :
                               (component << 3) | (component >> 2);
            return green ? component : component << 1;
        }
        case 0x09: {
            const uint32_t status = (panelAwake ? 1u << 17 : 0) | (panelOn ? 1u << 10 : 0);
            return index < 4 ? (status >> (24 - index * 8)) & 0xff : 0;
        }
        case 0x0c: return panelFormat;
        case 0x0f: return panelDiagnostic ? 0x40 : 0;
        case 0xbd: return index == 1;
        default: return 0;
    }
}
