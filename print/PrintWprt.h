#pragma once
// Text pages from EPOC's Printer via PC. The spool holds a little-endian 32-bit
// size before each WPRT reply, so a reply can end part way through a drawing command.
#include "PrintText.h"

#include <utility>

namespace frond {
namespace wprt {

inline constexpr size_t maxSpoolBytes = 16u << 20;
inline constexpr int maxTwips = 200000;
inline constexpr size_t maxPages = 1000, maxRuns = 65536;
inline constexpr int defaultWidthTwips = 11907, defaultHeightTwips = 16840;

class Reader {
public:
    Reader(const uint8_t* data, size_t size) : data(data), size(size) {}
    size_t left() const { return size - at; }
    const uint8_t* take(size_t count) {
        if (count > left()) return nullptr;
        const auto* result = data + at;
        at += count;
        return result;
    }
    int byte() {
        const auto* p = take(1);
        return p ? *p : -1;
    }
    bool word(uint32_t& value) {
        const auto* p = take(4);
        if (!p) return false;
        value = uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
        return true;
    }
    bool coordinate(int& value) {
        uint32_t encoded = 0;
        if (!word(encoded)) return false;
        const int64_t signedValue = encoded & 0x80000000 ? int64_t(encoded) - 0x100000000LL : encoded;
        if (signedValue < -maxTwips || signedValue > maxTwips) return false;
        value = int(signedValue);
        return true;
    }
    bool rectangle(PrintClip& r) {
        return coordinate(r.leftTwips) && coordinate(r.topTwips) &&
            coordinate(r.rightTwips) && coordinate(r.bottomTwips) &&
            r.rightTwips >= r.leftTwips && r.bottomTwips >= r.topTwips;
    }
    bool string(std::string& value, size_t maxBytes) {
        const int first = byte();
        if (first < 0) return false;
        uint32_t encoded = unsigned(first);
        unsigned shift = 1;
        if (encoded & 1) {
            const unsigned extra = encoded & 2 ? 3u : 1u;
            if ((encoded & 7) == 7) return false;
            const auto* bytes = take(extra);
            if (!bytes) return false;
            for (unsigned i = 0; i < extra; ++i) encoded |= uint32_t(bytes[i]) << (8 * (i + 1));
            shift = extra == 1 ? 2 : 3;
        }
        const uint32_t descriptor = encoded >> shift;
        if (!(descriptor & 1) || (descriptor >> 1) > maxBytes) return false;
        const size_t length = descriptor >> 1;
        const auto* bytes = take(length);
        if (!bytes) return false;
        value.clear();
        for (size_t i = 0; i < length; ++i) {
            if ((bytes[i] < 0x20 && bytes[i] != '\t') || bytes[i] == 0x7f) return false;
            printAppendUtf8(value, bytes[i]);
        }
        return true;
    }

private:
    const uint8_t* data;
    size_t size, at = 0;
};

inline bool decodePage(const std::vector<uint8_t>& commands, PositionedPrintPage& page, size_t& totalRuns) {
    Reader in(commands.data(), commands.size());
    PrintRun style;
    int baselineOffset = 0;
    while (in.left()) {
        const int opcode = in.byte();
        switch (opcode) {
            case 0x00:
                if (!in.take(4)) return false;
                style = PrintRun{};
                baselineOffset = 0;
                break;
            case 0x01:
                return in.left() == 0;
            case 0x03:
                if (in.byte() != 0x20) return false;
                break;
            case 0x04: {
                PrintClip clip{};
                if (!in.rectangle(clip)) return false;
                style.clip = clip;
                break;
            }
            case 0x05:
                style.clip.reset();
                break;
            case 0x07: {
                uint32_t flags = 0;
                if (!in.string(style.font, 256) || !in.take(3) || !in.word(flags) ||
                    !in.coordinate(style.fontTwips) || !in.coordinate(baselineOffset) ||
                    style.fontTwips <= 0 || style.fontTwips > 20000)
                    return false;
                style.italic = (flags & 1) != 0;
                style.bold = (flags & 2) != 0;
                break;
            }
            case 0x08:
                break;
            case 0x09:
            case 0x0a: {
                const int enabled = in.byte();
                if (enabled < 0 || enabled > 1) return false;
                (opcode == 0x09 ? style.underline : style.strikeout) = enabled != 0;
                break;
            }
            case 0x0b:
            case 0x0c:
            case 0x0f:
                if (!in.take(8)) return false;
                break;
            case 0x0d: {
                const auto* rgb = in.take(3);
                if (!rgb) return false;
                style.rgb = uint32_t(rgb[0]) << 16 | uint32_t(rgb[1]) << 8 | rgb[2];
                break;
            }
            case 0x0e:
            case 0x11:
                if (!in.take(1)) return false;
                break;
            case 0x10:
                if (!in.take(3)) return false;
                break;
            case 0x27:
            case 0x28: {
                PrintRun run = style;
                if (!in.string(run.text, 1u << 16)) return false;
                if (opcode == 0x27) {
                    if (!in.coordinate(run.xTwips) || !in.coordinate(run.yTwips)) return false;
                    run.yTwips += baselineOffset;
                } else {
                    PrintClip box{};
                    int baseline = 0, margin = 0;
                    if (!in.rectangle(box) || !in.coordinate(baseline)) return false;
                    const int alignment = in.byte();
                    if (alignment < 0 || alignment > 2 || !in.coordinate(margin)) return false;
                    const bool right = alignment == 2;
                    run.xTwips = box.leftTwips + (right ? 0 : margin);
                    run.widthTwips = box.rightTwips - box.leftTwips - margin;
                    if (run.widthTwips < 0) return false;
                    run.yTwips = box.topTwips + baseline + baselineOffset;
                    run.alignment = alignment == 0 ? PrintAlignment::left :
                        right ? PrintAlignment::right : PrintAlignment::centre;
                }
                if (!run.text.empty() && (run.underline || run.strikeout ||
                    run.text.find_first_not_of(" \t") != std::string::npos)) {
                    if (++totalRuns > maxRuns) return false;
                    page.runs.push_back(std::move(run));
                }
                break;
            }
            default:
                return false;
        }
    }
    return false;
}

}  // namespace wprt

inline PrintText renderWprtText(const uint8_t* data, size_t size) {
    const auto fail = [](const char* reason) {
        PrintText text;
        text.renderable = false;
        text.reason = reason;
        return text;
    };
    if (!data || !size || size > wprt::maxSpoolBytes) return fail("Invalid Printer via PC job");
    wprt::Reader spool(data, size);
    PrintText result;
    std::vector<uint8_t> commands;
    size_t remaining = 0, totalRuns = 0;
    int paperWidth = 0, paperHeight = 0;
    PositionedPrintPage page;
    bool jobEnd = false, jobHasPage = false;
    while (spool.left()) {
        uint32_t packetSize = 0;
        if (!spool.word(packetSize)) return fail("Incomplete Printer via PC job");
        const auto* packet = spool.take(packetSize);
        if (!packet || packetSize < 2) return fail("Invalid Printer via PC packet");
        wprt::Reader reply(packet, packetSize);
        const int status = reply.byte();
        if (status != 0x2a && status != 0xff) return fail("Invalid Printer via PC packet");
        jobEnd = status == 0xff;
        if (!remaining) {
            const int kind = reply.byte();
            uint32_t pageBytes = 0;
            int width = 0, height = 0;
            if ((kind != 0x2a && kind != 0xff) || !reply.word(pageBytes) ||
                pageBytes <= 8 || pageBytes - 8 > wprt::maxSpoolBytes ||
                !reply.coordinate(width) || !reply.coordinate(height) || width <= 0 || height <= 0)
                return fail("Invalid Printer via PC page header");
            // Word's paper size record can be omitted. Its drawing pages can report 1000 by 1000.
            if (kind == 0x2a && status == 0x2a && pageBytes == 9 && reply.left() == 1 && packet[14] == 0) {
                paperWidth = width;
                paperHeight = height;
                continue;
            }
            page = {};
            if (width == 1000 && height == 1000) {
                page.widthTwips = paperWidth ? paperWidth : wprt::defaultWidthTwips;
                page.heightTwips = paperHeight ? paperHeight : wprt::defaultHeightTwips;
            } else {
                page.widthTwips = width;
                page.heightTwips = height;
            }
            remaining = pageBytes - 8;
            commands.clear();
        }
        const size_t count = reply.left();
        if (count > remaining || (jobEnd && count != remaining)) return fail("Invalid Printer via PC page length");
        const auto* body = reply.take(count);
        commands.insert(commands.end(), body, body + count);
        remaining -= count;
        if (!remaining) {
            if (result.positionedPages.size() >= wprt::maxPages || !wprt::decodePage(commands, page, totalRuns))
                return fail("Printer via PC page contains unsupported drawing commands");
            result.positionedPages.push_back(std::move(page));
            jobHasPage = true;
        }
        if (jobEnd) {
            if (!jobHasPage) return fail("Empty Printer via PC job");
            paperWidth = paperHeight = 0;
            jobHasPage = false;
        }
    }
    if (!jobEnd || remaining) return fail("Incomplete Printer via PC job");
    return result;
}

}  // namespace frond
