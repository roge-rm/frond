#include "w100_display.h"

#include <algorithm>
#include <cstring>

#include "mem.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

namespace {
constexpr uint32_t base = 0x08000000, window = 0x01000000, registerBase = 0x10000;
constexpr uint32_t xtal = 12500000;
constexpr uint32_t frameIrq = 2;

unsigned endOf(uint32_t range) { return (range >> 16) & 0x3ff; }
unsigned startOf(uint32_t range) { return range & 0x3ff; }
}

W100Display::W100Display(uint64_t (*guestTime)(void*), void* context)
    : guestTime(guestTime), context(context) {
    Reset();
}

bool W100Display::Attach(ArmMem* mem) {
    return memRegionAdd(mem, base, window, [](void* context, uint32_t address, uint_fast8_t size,
                                             bool write, void* data) {
        return static_cast<W100Display*>(context)->Access(address - base, size, write, data);
    }, this);
}

void W100Display::Reset() {
    config = {0, 0, 0, 0, 1, 0x11, 0, 0x0e};
    registers.fill(0);
    registers[0] = 0x57411002;
    registers[0x10 / 4] = 0x5ffff;
    registers[0x14 / 4] = 0x40000;
    registers[0x10a8 / 4] = 0x1fff1fff;
    registers[0x188 / 4] = 0x15ff1000;
    registers[0x190 / 4] = 0x9fff8000;
    scanTime = scanPhase = scanLine = 0;
    blank = false;
    LatchDisplay();
    ResetPendingFrame();
}

uint8_t* W100Display::VideoMemory(uint32_t address, unsigned size) {
    const auto decode = [address, size](std::vector<uint8_t>& memory, uint32_t map) -> uint8_t* {
        const uint32_t start = (map & 0xffff) << 8;
        const uint32_t end = ((map >> 16) + 1) << 8;
        if (address < start || address >= end || size > end - address) return nullptr;
        const uint32_t offset = address - start;
        return offset < memory.size() && size <= memory.size() - offset ? memory.data() + offset : nullptr;
    };
    if (auto* bytes = decode(internal, registers[0x188 / 4])) return bytes;
    return decode(external, registers[0x190 / 4]);
}

bool W100Display::Access(uint32_t address, unsigned size, bool write, void* data) {
    auto* bytes = static_cast<uint8_t*>(data);
    const uint32_t wrapStart = (registers[0x14 / 4] & 0x7fffff) << 1;
    const uint32_t wrapEnd = ((registers[0x10 / 4] & 0x7fffff) + 1) << 1;
    const unsigned order = registers[0x210 / 4] & 0x3f;
    // Stock PM4 submissions use the CPU wrap window and dword ring pointers.
    const bool wrapped = (registers[0x230 / 4] >> 28) && order <= 13 &&
                         address >= wrapStart && address < wrapEnd;
    if (wrapped) {
        const uint32_t ringBase = registers[0x214 / 4] & 0x00fffffc;
        address = ringBase + ((address - wrapStart) & ((8u << order) - 1));
    }
    if (wrapped || address >= 0x100000) {
        if (auto* vram = VideoMemory(address, size)) {
            if (write) {
                std::memcpy(vram, bytes, size);
                MarkVideoDirty(address, size);
            } else {
                std::memcpy(bytes, vram, size);
            }
        } else if (!write) std::memset(bytes, 0, size);
        return true;
    }

    UpdateScan(guestTime(context));
    if (!write && size == 1 && address == 8) {
        // The stock userspace driver probes the register-base byte through the 16-bit aperture.
        bytes[0] = config[4];
        return true;
    }
    if (address < config.size() && size <= config.size() - address) {
        if (write) {
            std::memcpy(config.data() + address, bytes, size);
            if (config[0xc] & 8) Reset();
        } else std::memcpy(bytes, config.data() + address, size);
        return true;
    }
    if (address < registerBase || address >= registerBase + registers.size() * 4) {
        if (!write) std::memset(bytes, 0, size);
        return true;
    }

    unsigned offset = address - registerBase;
    while (size && offset < registers.size() * 4) {
        const unsigned shift = (offset & 3) * 8;
        const unsigned count = std::min(size, 4 - (offset & 3));
        const uint32_t mask = (uint64_t(1) << (count * 8)) - 1;
        if (write) {
            uint32_t word = 0;
            for (unsigned i = 0; i < count; ++i) word |= uint32_t(bytes[i]) << (8 * i);
            WriteRegister(offset & ~3u, word << shift, mask << shift);
        } else {
            const uint32_t word = ReadRegister(offset & ~3u) >> shift;
            for (unsigned i = 0; i < count; ++i) bytes[i] = word >> (8 * i);
        }
        size -= count;
        offset += count;
        bytes += count;
    }
    if (!write && size) std::memset(bytes, 0, size);
    return true;
}

unsigned W100Display::PllHz() const {
    const uint32_t div = registers[0x84 / 4];
    return uint64_t(xtal) * (8 * (1 + ((div >> 8) & 63)) + ((div >> 16) & 7)) /
           (8 * (1 + (div & 15)));
}

unsigned W100Display::ClockHz(uint32_t control) const {
    return ((control & 3) == 1 ? PllHz() : xtal) / (1 + ((control >> 4) & 15));
}

uint32_t W100Display::ReadRegister(unsigned offset) const {
    const uint32_t value = registers[offset / 4];
    if (offset == 0x54c) return (value & ~(1u << 10)) | (uint32_t(blank) << 10);
    if (offset == 0x4d8) return value & ~2u;
    return value;
}

void W100Display::WriteRegister(unsigned offset, uint32_t value, uint32_t mask) {
    auto& reg = registers[offset / 4];
    if (offset == 0 || offset == 4 || offset == 0x54c) return;
    if (offset == 0x204) {
        reg &= ~(value & mask);
        return;
    }
    const uint32_t old = reg;
    reg = (reg & ~mask) | (value & mask);
    if (offset == 0x220 && (registers[0x230 / 4] >> 28)) RunRing();
    if (offset == 0x1198 && (mask & 0xff000000)) Transform();
    if (offset == 0x94) {
        // The counter measures a reference window against the chosen test clock.
        unsigned hz = xtal;
        switch (reg & 15) {
            case 1: hz = PllHz(); break;
            case 2: hz = ClockHz(registers[0x8c / 4]); break;
            case 3: hz = ClockHz(registers[0x90 / 4]); break;
        }
        unsigned count = old >> 24;
        if (reg & 0x100) count = 0;
        else if (reg & 0x80) {
            const unsigned calibration = registers[0x88 / 4] >> 20 & 15;
            count = std::min<unsigned>(255, uint64_t(2800000000u) * (8 + calibration) / (16ull * hz));
        }
        reg = (reg & 0xffffff) | (count << 24);
    }
    if (offset == 0x148 && (value & mask & 0x20)) {
        registers[0x140 / 4] &= ~(1u << 31);
        registers[0x21c / 4] = registers[0x220 / 4] = 0;
    }
    // MAINTE writes the CRTC without setting double-buffer control. Linux locks updates with 0x78.
    const uint32_t updateControl = registers[0x4d8 / 4];
    if (offset == 0x4d8 ? (reg & 3) == 3 :
        offset >= crtcFirst && offset <= crtcLast && (!updateControl || (updateControl & 1)))
        LatchDisplay();
    else if (offset == 0x188 || offset == 0x190)
        SetFramebufferDirty();
}

void W100Display::LatchDisplay() {
    std::copy_n(registers.begin() + crtcFirst / 4, display.size(), display.begin());
    SetFramebufferDirty();
}

uint64_t W100Display::LinePeriod(unsigned columns) const {
    return std::max<uint64_t>(1, uint64_t(columns) * 1000000000 / ClockHz(registers[0x90 / 4]));
}

bool W100Display::Hsync(uint64_t now) const {
    const uint32_t total = DisplayRegister(0x420), sync = DisplayRegister(0x48c);
    if (!total || !(sync & (1u << 31)) || !(DisplayRegister(0x414) & (1u << 10))) return false;
    const unsigned columns = startOf(total) + 1;
    const uint64_t period = LinePeriod(columns);
    const uint64_t elapsed = now > scanTime ? now - scanTime : 0;
    const unsigned column = ((scanPhase + elapsed) % period) * columns / period;
    const bool active = column >= startOf(sync) && column < endOf(sync);
    return active != bool(sync & (1u << 29));
}

void W100Display::UpdateScan(uint64_t now) {
    if (now <= scanTime) return;
    const uint64_t elapsed = now - scanTime;
    scanTime = now;
    const uint32_t total = DisplayRegister(0x420);
    const unsigned columns = startOf(total) + 1, lines = endOf(total) + 1;
    if (!total || !(DisplayRegister(0x414) & (1u << 10))) return;
    const uint64_t linePeriod = LinePeriod(columns);
    const uint64_t period = linePeriod * lines;
    const unsigned end = std::min(endOf(DisplayRegister(0x428)), lines - 1);
    const unsigned irq = registers[0x488 / 4] & 0x3ff;
    const uint64_t edge = std::min(irq ? irq : end, lines - 1) * linePeriod;
    scanPhase %= period;
    const uint64_t toEdge = edge > scanPhase ? edge - scanPhase : period - scanPhase + edge;
    if ((registers[0x200 / 4] & frameIrq) && elapsed >= toEdge) registers[0x204 / 4] |= frameIrq;
    const bool newFrame = elapsed >= period - scanPhase;
    scanPhase = (scanPhase + elapsed % period) % period;
    scanLine = scanPhase / linePeriod;
    blank = scanLine < startOf(DisplayRegister(0x428)) || scanLine >= end;
    if (newFrame && dirtyLines.any()) Render();
}

unsigned W100Display::Scale() const {
    const auto active = DisplayRegister(0x424);
    return endOf(active) > startOf(active) && endOf(active) - startOf(active) < 360 ? 2 : 1;
}

bool W100Display::PanelEnabled() const {
    return brightness && (DisplayRegister(0x414) & (1u << 10)) && DisplayRegister(0x41c);
}

void W100Display::MarkVideoDirty(uint32_t address, unsigned size) {
    MarkOverlayDirty(address, size);
    const unsigned pitch = DisplayRegister(0x41c) & 0xffff;
    if (!pitch) return;
    const unsigned rotation = DisplayRegister(0x414) >> 3 & 3;
    const unsigned scale = Scale();
    const unsigned visibleWidth = width / scale, visibleHeight = height / scale;
    const int origin = (DisplayRegister(0x418) & 0xfffffc) + (rotation >= 2 ? 2 : 0);
    int first = address & ~1u;
    int last = (address + size - 1) & ~1u;
    int firstPixel = origin;
    if (rotation == 1 || rotation == 3) firstPixel -= int((rotation == 1 ? visibleWidth : visibleHeight) - 1) * pitch;
    if (rotation >= 2) firstPixel -= int((rotation == 2 ? visibleHeight : visibleWidth) - 1) * 2;
    first = std::max(0, first - firstPixel);
    last -= firstPixel;
    while (first <= last) {
        const unsigned row = first / pitch;
        const int rowEnd = std::min(last, int((row + 1) * pitch - 1));
        unsigned startY = row, endY = row;
        if (rotation == 1 || rotation == 2) {
            if (row >= visibleWidth) break;
            startY = first % pitch / 2;
            endY = std::min(visibleHeight - 1, unsigned(rowEnd) % pitch / 2);
            if (rotation == 2 && startY <= endY) {
                const unsigned reversedStart = visibleHeight - 1 - endY;
                endY = visibleHeight - 1 - startY;
                startY = reversedStart;
            }
        } else if (rotation == 3) {
            if (row >= visibleHeight) break;
            startY = endY = visibleHeight - 1 - row;
        }
        if (startY <= endY && endY < visibleHeight)
            for (unsigned y = startY * scale; y < (endY + 1) * scale; ++y) dirtyLines.set(y);
        first = rowEnd + 1;
    }
}

W100Display::Overlay W100Display::VideoOverlay() const {
    const uint32_t ctrl = DisplayRegister(0x434);
    const uint32_t horizontal = DisplayRegister(0x454), vertical = DisplayRegister(0x458);
    const int x = int(startOf(horizontal)) - int(startOf(DisplayRegister(0x424)));
    const int y = int(startOf(vertical)) - int(startOf(DisplayRegister(0x428)));
    const bool enabled = (ctrl & 0x00480014) == 0x00400014;
    return {x, y, enabled ? int(endOf(horizontal)) - int(startOf(horizontal)) : 0,
            int(endOf(vertical)) - int(startOf(vertical)), 1 + ((ctrl >> 5) & 3),
            1 + ((ctrl >> 7) & 3), ctrl & 1 ? 2u : 1u, bool(ctrl & (1u << 24)),
            bool(ctrl & (1u << 25)),
            {int(DisplayRegister(0x43c) & 0xffffff), int(DisplayRegister(0x444) & 0xffffff),
             int(DisplayRegister(0x44c) & 0xffffff)},
            {int(DisplayRegister(0x440) & 0x7ff), int(DisplayRegister(0x448) & 0x7ff),
             int(DisplayRegister(0x450) & 0x7ff)}};
}

void W100Display::MarkOverlayDirty(uint32_t address, unsigned size) {
    const auto overlay = VideoOverlay();
    if (overlay.width <= 0 || overlay.height <= 0) return;
    for (unsigned plane = 0; plane < 3; ++plane) {
        const int w = (overlay.width - 1) / (overlay.xScale * (plane ? 2 : 1));
        const int h = (overlay.height - 1) / (overlay.yScale * (plane ? overlay.chromaHeight : 1));
        const int xEnd = overlay.flipX ? -w : w;
        const int yEnd = h * (overlay.flipY ? -overlay.pitch[plane] : overlay.pitch[plane]);
        const int base = overlay.base[plane] + (overlay.flipX ? 3 : 0);
        const int first = base + std::min(0, xEnd) + std::min(0, yEnd);
        const int last = base + std::max(0, xEnd) + std::max(0, yEnd);
        if (int(address) <= last && int(address + size) > first) {
            const int scale = Scale();
            const int yEnd = std::min<int>(height, (overlay.y + overlay.height) * scale);
            for (int y = std::max(0, overlay.y * scale); y < yEnd; ++y) dirtyLines.set(y);
            break;
        }
    }
}

uint32_t W100Display::OverlayPixel(const Overlay& overlay, int x, int y, uint32_t graphic,
                                  uint32_t fallback) {
    x -= overlay.x;
    y -= overlay.y;
    if (x < 0 || x >= overlay.width || y < 0 || y >= overlay.height) return fallback;
    if (DisplayRegister(0x434) & 2) {
        const uint32_t key = DisplayRegister(0x438);
        if (graphic < (key & 0xffff) || graphic > (key >> 16)) return fallback;
    }

    x /= overlay.xScale;
    y /= overlay.yScale;
    const int samples = overlay.flipX ? 3 : 0;
    const auto sample = [&](unsigned plane, int column, int row, int missing) {
        const int address = overlay.base[plane] + samples + (overlay.flipX ? -column : column) +
                            (overlay.flipY ? -row : row) * overlay.pitch[plane];
        const auto* data = address >= 0 ? VideoMemory(address, 1) : nullptr;
        return data ? int(*data) : missing;
    };
    const int luma = 298 * (sample(0, x, y, 16) - 16);
    const int u = sample(1, x / 2, y / overlay.chromaHeight, 128) - 128;
    const int v = sample(2, x / 2, y / overlay.chromaHeight, 128) - 128;
    const auto component = [&](int chroma) {
        return unsigned(std::clamp((luma + chroma + 128) / 256, 0, 255)) * brightness / 255;
    };
    return 0xff000000 | (component(516 * u) << 16) | (component(-100 * u - 208 * v) << 8) |
           component(409 * v);
}

void W100Display::Render() {
    const uint32_t control = DisplayRegister(0x414);
    const int pitch = DisplayRegister(0x41c) & 0xffff;
    if (!pitch) return;
    const int alignedOrigin = DisplayRegister(0x418) & 0xfffffc;
    const unsigned scale = Scale();
    constexpr int xSign[] = {1, 0, 0, -1}, ySign[] = {0, -1, 1, 0};
    const unsigned rotation = (control >> 3) & 3;
    // The offset register holds a word address. Right-edge starts use its second RGB565 pixel.
    const int origin = alignedOrigin + (rotation >= 2 ? 2 : 0);
    const int dx = 2 * xSign[rotation] + pitch * ySign[rotation];
    const int dy = pitch * xSign[rotation] - 2 * ySign[rotation];
    const int xEdge = int(width / scale - 1) * dx, yEdge = int(height / scale - 1) * dy;
    const int firstByte = origin + std::min(0, xEdge) + std::min(0, yEdge);
    const unsigned span = unsigned(std::abs(xEdge) + std::abs(yEdge) + 2);
    const auto overlay = VideoOverlay();
    const bool overlayEnabled = PanelEnabled() && overlay.width > 0 && overlay.height > 0;
    const bool visible = PanelEnabled() && (control & (1u << 12));
    const auto* contiguous = visible && firstByte >= 0 ? VideoMemory(firstByte, span) : nullptr;
    for (unsigned y = 0; y < height; ++y) {
        if (!dirtyLines.test(y)) continue;
        const int row = origin + int(y / scale) * dy;
        for (unsigned x = 0; x < width; ++x) {
            const int address = row + int(x / scale) * dx;
            const auto* bytes = contiguous ? contiguous + (address - firstByte)
                : visible && address >= 0 ? VideoMemory(address, 2) : nullptr;
            const unsigned pixel = bytes ? bytes[0] | unsigned(bytes[1]) << 8 : 0;
            const unsigned r = ((pixel >> 11) & 31) * brightness / 31;
            const unsigned g = ((pixel >> 5) & 63) * brightness / 63;
            const unsigned b = (pixel & 31) * brightness / 31;
            const uint32_t graphic = 0xff000000 | (b << 16) | (g << 8) | r;
            frame[y * width + x] = overlayEnabled ? OverlayPixel(overlay, x / scale, y / scale, pixel, graphic)
                                                 : graphic;
        }
        firstPending = std::min(firstPending, y);
        lastPending = std::max(lastPending, y);
    }
    dirtyLines.reset();
}

void W100Display::Tick(uint64_t now, uint8_t level) {
    if (brightness != level) {
        brightness = level;
        SetFramebufferDirty();
    }
    UpdateScan(now);
}

uint32_t* W100Display::GetPendingFrame(uint32_t& first, uint32_t& last) {
    if (firstPending == height) return nullptr;
    first = firstPending;
    last = lastPending;
    return frame.data();
}

void W100Display::ResetPendingFrame() { firstPending = height; lastPending = 0; }

template <typename T> void W100Display::Save(T& state) {
    auto* chunk = state.GetChunk(ChunkType::w100Display, 0);
    if (!chunk) return state.NotifyError();
    SaveChunkHelper helper(*chunk);
    helper.DoBuffer(config.data(), config.size()).DoBuffer32(registers.data(), registers.size())
        .DoBuffer32(display.data(), display.size()).DoBuffer(internal.data(), internal.size())
        .DoBuffer(external.data(), external.size()).Do64(scanTime).Do64(scanPhase)
        .Do32(scanLine).Do8(brightness).DoBool(blank);
}

void W100Display::Load(SavestateLoader<ChunkType>& loader) {
    if (!loader.HasChunk(ChunkType::w100Display)) return;
    auto* chunk = loader.GetChunkOrFail(ChunkType::w100Display, 0, "W100 display");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    helper.DoBuffer(config.data(), config.size()).DoBuffer32(registers.data(), registers.size())
        .DoBuffer32(display.data(), display.size()).DoBuffer(internal.data(), internal.size())
        .DoBuffer(external.data(), external.size()).Do64(scanTime).Do64(scanPhase)
        .Do32(scanLine).Do8(brightness).DoBool(blank);
    ResetPendingFrame();
    SetFramebufferDirty();
}

template void W100Display::Save(Savestate<ChunkType>&);
template void W100Display::Save(SavestateProbe<ChunkType>&);
