#ifndef FROND_IMX1_GRAPHICS_COMMANDS_H
#define FROND_IMX1_GRAPHICS_COMMANDS_H

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include <deque>
#include <utility>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <type_traits>
#if defined(__linux__)
#include <pthread.h>
#endif
#include "imx1_graphics_memory.h"

class Imx1GraphicsWorker;
// Validated ring batches retain their register snapshot until guest-time completion.
class Imx1GraphicsCommands {
   public:
    // Back to a new object's state. In place, and nothing to do when nothing has changed since the last
    // reset: graphicsCommitted calls it on every advance while the ring is off.
    void reset() {
        if (!touched) return;
        values.fill(0);
        known.fill(false);
        batches.clear();
        queuedWords = 0;
        ticks = 0;
        refused = {};
        compare = 0;
        compareKey = 0;
        touched = false;
    }
    uint64_t duration() const { return ticks; }
    // Register values and every queued batch with its fills and inline pixels.
    static constexpr uint32_t stateVersion = 3;
    template <class A> void state(A& a) {
        touched = true;
        a.DoBuffer32(values.data(), values.size());
        for (auto& k : known) a.DoBool(k);
        a.Require(!known[idctScanSlot] || values[idctScanSlot] <= 2, "idct scan");
        uint64_t count = batches.size();
        a.Do64(count).Require(count <= 16384, "command batches");
        if (!a.ok()) return;
        batches.resize(size_t(count));
        for (auto& batch : batches) {
            a.Do32(batch.end).Do32(batch.words).Do32(batch.option);
            uint64_t fills = batch.fills.size();
            // A line packet is 4 words and draws up to 8192 runs, so the limit goes with the batch's words.
            a.Do64(fills).Require(fills <= 16384 || fills <= uint64_t(batch.words) * 2048, "command fills");
            if (!a.ok()) return;
            batch.fills.resize(size_t(fills));
            for (auto& f : batch.fills) {
                a.Do32(f.base).Do32(f.pitch).Do32(f.width).Do32(f.height).Do32(f.colour).Do32(f.sourceX).Do32(f.sourceY);
                a.Do32(f.sourceBase).Do32(f.sourcePitch).DoBool(f.keyed).DoBool(f.plain).DoBool(f.a4).DoBool(f.invert);
                a.Do32(f.paint).DoBool(f.doubled).DoBool(f.keyEqual).DoBool(f.painted);
                a.DoVector(f.pixels, 1 << 20);
                a.Require(f.pixels.empty() || f.pixels.size() >= uint64_t(f.width) * f.height, "command pixels");
                // Inter IDCT fills carry invert as their layout mark; one saved before it read its references
                // differently and can't continue.
                a.Require(!idctFill(f) || (f.sourceX & 64) || f.invert, "IDCT fill layout");
                if (!a.ok()) return;
            }
        }
        a.Do32(queuedWords).Do64(ticks);
    }
    // The colour compare the last keyed copy packet set (stateCompare), in an optional section of its own,
    // written only once one has been seen. A state without it loads with none seen.
    static constexpr uint32_t compareStateVersion = 1;
    bool compareSeen() const { return compare & compareKnown; }
    template <class A> void stateCompare(A& a) {
        touched = true;
        uint32_t flags = compare, key = compareKey;
        a.Do32(flags).Do32(key).Require((flags & compareKnown) && !(flags & ~3u) && key <= 0xffff, "colour compare");
        if (!a.ok()) return;
        compare = uint8_t(flags);
        compareKey = uint16_t(key);
    }
    Imx1BootstrapAccess prepare(const Imx1Cs5Configuration& configuration,
                                const Imx1Eim& eim, Imx1GraphicsMemory& memory) {
        touched = true;
        // Candidate decoding owns its inline pixels and publishes nothing on rejection.
        auto candidate = *this;
        candidate.refused = {};
        const auto status = candidate.decode(configuration, eim, memory);
        if (status == Imx1BootstrapAccess::ok) *this = std::move(candidate);
        else refused = candidate.refused;
        return status;
    }
    // Whether decode's room checks pass for a batch of left words on a ring of words words, with the queue as it is.
    // A completion only makes room, so a pass holds after one.
    bool roomFor(uint32_t words, uint32_t left) const {
        return words && batches.size() < words - 1 && left <= words - 1 - queuedWords;
    }
    // prepare for a copy the caller drops on refusal, reading only refusal() from it then: decodes in place, with
    // the same result as prepare where it succeeds.
    Imx1BootstrapAccess prepareCopy(const Imx1Cs5Configuration& configuration,
                                    const Imx1Eim& eim, Imx1GraphicsMemory& memory) {
        touched = true;
        refused = {};
        return decode(configuration, eim, memory);
    }
    // What the decoder named in the batch it last refused, with one value. Not saved.
    struct Refusal { const char* what = nullptr; uint32_t value = 0; };
    const Refusal& refusal() const { return refused; }
    // prepareCopy on this object for a caller that may still drop the result: keep before it and undo after puts the
    // object back as it was. decode changes only the registers, the counts and the refusal, and adds batches at the
    // end, so no queued batch is copied.
    struct Undo;
    void keep(Undo& u) const;
    void undo(const Undo& u);
   private:
    Imx1BootstrapAccess decode(const Imx1Cs5Configuration& configuration,
                               const Imx1Eim& eim, Imx1GraphicsMemory& memory) {
        using A = Imx1BootstrapAccess;
        const auto& engine = configuration.engineState();
        const uint32_t words = engine.ringBytes() / 4;
        if (!words || batches.size() >= words - 1) return A::sequence;
        uint32_t cursor = engine.submissionBegin();
        if (cursor != (batches.empty() ? engine.consumer() : batches.back().end)) return A::sequence;
        uint32_t left = (engine.producer() - cursor) & (words - 1);
        if (!left) { ticks = 1; return A::ok; }
        if (left > words - 1 - queuedWords) return A::sequence;
        Batch batch{};
        if (!spareFills.lists.empty()) {
            batch.fills = std::move(spareFills.lists.back());
            spareFills.lists.pop_back();
        }
        batch.end = engine.producer();
        batch.words = left;
        auto& fills = batch.fills;
        ticks = left + 1;
        // A ring that lies whole in one bank's mapped addresses is read straight from the bank storage, where every
        // accessGpu read would pass. Not with a host GPU, whose residency the reads go through.
        const uint32_t ringAddress = engine.ringAddress();
        const uint64_t ringEnd = uint64_t(ringAddress) + uint64_t(words) * 4;
        unsigned ringBank = 0;
        uint32_t ringOffset = 0;
        const uint8_t* ring = directRing && !memory.gpuResidency() && !(ringAddress & 3) &&
            ((ringAddress >= 0x100000 && ringEnd <= 0x160000) || (ringAddress >= 0x800000 && ringEnd <= 0x1000000)) ?
            memory.gpuSpan(configuration, eim, ringAddress, uint64_t(words) * 4, ringBank, ringOffset) : nullptr;
        auto take = [&](uint32_t& word) {
            if (!left) return false;
            if (ring) {
                const uint8_t* at = ring + cursor * 4;
                word = uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
            } else if (memory.accessGpu(configuration, eim, ringAddress + cursor * 4, 4, false, word) != A::ok) return false;
            cursor = (cursor + 1) & (words - 1);
            --left;
            return true;
        };
        // Without the policy every packed 1bpp path below is inert.
        const bool packedMono = configuration.packedMonoEnabled();
        uint32_t header, hostPackets = 0, copyPackets = 0, plainPackets = 0, a4Packets = 0, otherPackets = 0;
        const auto other = engine.otherSubmission();
        // 410 to 412, 422 and 464 to 466 come only with the stretch blit.
        // 464 to 466 come with the rotate and mirror blit too.
        auto put = [&](uint32_t reg, uint32_t value) {
            if ((other == Imx1GraphicsEngine::transform || other == Imx1GraphicsEngine::maskBlt) && reg >= 0x464 && reg <= 0x466)
                return store(reg, value, packedMono);
            if (other != Imx1GraphicsEngine::stretchBlit && ((reg >= 0x410 && reg <= 0x412) || reg == 0x422 ||
                                                             (reg >= 0x464 && reg <= 0x466))) return false;
            return store(reg, value, packedMono);
        };
        if (other == Imx1GraphicsEngine::player) {
            const auto status = decodePlayer(configuration, eim, memory, take, left, packedMono, fills);
            if (status != A::ok) return status;
            // The batch's overlay words go to a copy of the display after the queued batches' own, so a word the
            // display would refuse refuses the whole batch now.
            auto display = configuration.displayState();
            for (const auto& queued : batches) displayWords(configuration, display, queued);
            uint32_t failed = 0;
            if (displayWords(configuration, display, batch, &failed) != A::ok) return refuse("player-display", failed);
            batch.option = values[0x4a0];
            queuedWords += batch.words;
            batches.push_back(std::move(batch));
            return A::ok;
        }
        while (left) {
            if (!take(header)) return A::sequence;
            uint32_t first, second;
            if (other == Imx1GraphicsEngine::maskBlt && (header & 0xc000ffffu) == 0x84f0u) {
                // TwGfxMaskBlt's mask (200aaff8): after 464 to 466, w * h bits as host words, all to 4f0 (header
                // bit 15, one register), row after row with no padding (200aa97c).
                const auto status = maskBlit(configuration, eim, memory, ((header >> 16) & 0x3fff) + 1, take, left, fills);
                if (status != A::ok) return status;
                ++otherPackets;
            } else if ((header >> 30) == 0) {
                // (count - 1) << 16 | first register, then a value for each register in order. Only the
                // stretch blit sends more than one, in threes (200b0a10-200b0acc).
                const uint32_t count = ((header >> 16) & 0x3fff) + 1, reg = header & 0x7ff;
                if ((header & 0xf800u) || (count != 1 && (count != 3 || (reg != 0x410 && reg != 0x420 && reg != 0x464))))
                    return A::sideEffect;
                for (uint32_t i = 0; i < count; ++i)
                    if (!take(first) || !put(reg + i, first)) return A::sideEffect;
                if (reg + count - 1 == 0x466) {
                    // The write of 466 starts the stretch, or the rotate and mirror blit. TwGfxMaskBlt's waits for
                    // its mask.
                    if (count != 3) return A::sideEffect;
                    if (other == Imx1GraphicsEngine::maskBlt) {
                        if (!fills.empty() || otherPackets) return refuse("mask-batch", reg);
                        continue;
                    }
                    const bool turned = other == Imx1GraphicsEngine::transform;
                    if (!fills.empty() || ++otherPackets != 1) return refuse(turned ? "transform-batch" : "stretch-batch", reg);
                    Fill fill{};
                    const auto status = turned ? transformBlit(configuration, eim, memory, fill) :
                                                 stretchBlit(configuration, eim, memory, fill);
                    if (status != A::ok) return status;
                    ticks += uint64_t(fill.width) * fill.height;
                    fills.push_back(std::move(fill));
                }
            } else if ((header >> 30) == 1) {
                if (header & 0x3fc00000u || !take(first) || !take(second) ||
                    !put(header & 0x7ff, first) || !put((header >> 11) & 0x7ff, second)) return A::sideEffect;
            } else if ((header & 0xc000ffffu) == 0xc0001500u) {
                // The line routine (200afd00, from 2008ae14) clips each segment to the surface's clip rectangle
                // in software (200afba8) and sends it as its own packet: start, end and the end again
                // (200aff24-200affa0), each point x | y << 16.
                if (other != Imx1GraphicsEngine::line || header != 0xc0021500) return refuse("line-packet", header);
                otherPackets = 1;
                uint32_t points[3];
                for (auto& point : points) if (!take(point)) return A::sequence;
                if (points[2] != points[1]) return refuse("line-points", points[2]);
                const auto status = line(configuration, eim, memory, points[0], points[1], fills);
                if (status != A::ok) return status;
            } else if (other == Imx1GraphicsEngine::blend) {
                // TwGfxBlendBlt (200a9414 with flag 1, from 2009acc8): source 2 (418, 419, origin 416 as x << 16 | y,
                // size 420/421) blended over the destination rectangle of one paint packet at the global alpha (484).
                if (header != 0xc0011a00) return refuse("blend-packet", header);
                if (!fills.empty() || ++otherPackets != 1) return refuse("blend-batch", header);
                if (!take(first) || !take(second)) return A::sequence;
                Fill fill{};
                const auto status = rectangle(configuration, eim, memory, first, second, fill, false, false, false, false, false, true);
                if (status != A::ok) return status;
                const auto sourceStatus = blendSource(configuration, eim, memory, second, fill);
                if (sourceStatus != A::ok) return sourceStatus;
                ticks += uint64_t(fill.width) * fill.height;
                fills.push_back(std::move(fill));
            } else if (other == Imx1GraphicsEngine::monoBrush || other == Imx1GraphicsEngine::colourBrush) {
                // The brush upload of 200aedd0: a one row rectangle on the brush surface (423), then the
                // pattern as host words through 4f0. They land in memory as sent: 8 words with a pattern
                // row in each low byte (200af0d0-200af1fc), 4 words for a 32 by 1 brush, or 64 pixels
                // of 16 bits in 32 words (200af3a0-200af448). The scissor is off (41b bits 2 and 3 clear).
                const bool colour = other == Imx1GraphicsEngine::colourBrush;
                if (header != 0xc0011a00) return refuse("brush-header", header);
                if (!fills.empty() || ++otherPackets != 1) return refuse("brush-batch", header);
                uint32_t data;
                if (!take(first) || !take(second) || !take(data)) return A::sequence;
                for (auto reg : {0x4a1,0x41b,0x472,0x4b2,0x4b1,0x401,0x402,0x488,0x423,0x4a0}) if (!known[reg]) return A::sequence;
                const uint32_t words = colour ? 32 : (second >> 16) == 8 ? 4 : 8;
                if (first || second != ((words * 2) << 16 | 1) || data != (colour ? 0x001f84f0u : ((words - 1) << 16 | 0x4f0)))
                    return refuse("brush-packet", second);
                for (auto item : {std::pair<uint32_t,uint32_t>{0x41b, colour ? 0x5798b4f3u : 0x5798b303u},
                         {0x4b2, 0x00cc0b00}, {0x4b1, colour ? 0x40036f04u : 0x40036003u}, {0x402, words * 2},
                         {0x401, values[0x423]}, {0x472, 0x3f}, {0x488, 4}, {0x4a1, 0}, {0x4a0, 0}})
                    if (values[item.first] != item.second) return refuse("brush-state", item.first);
                if (left != words) return left < words ? A::sequence : A::sideEffect;
                Fill fill{};
                fill.base = values[0x401];
                fill.pitch = words * 4;
                fill.width = words * 2;
                fill.height = 1;
                if ((fill.base & 3) || !memory.contains(configuration, eim, fill.base, words * 4)) return A::sequence;
                for (uint32_t word = 0; word < words; ++word) {
                    if (!take(data)) return A::sequence;
                    fill.pixels.push_back(uint16_t(data));
                    fill.pixels.push_back(uint16_t(data >> 16));
                }
                ticks += fill.width;
                fills.push_back(std::move(fill));
            } else if ((header & 0xc000ffffu) == 0xc0001a00u) {
                // One packet holds n rectangles as 2n words. Only the fill routine (200b0038) sends more
                // than one: the strips of a frame, four at most (2008aae0).
                const uint32_t count = ((header >> 16) & 0x3fff) + 1;
                if (engine.hostDataSubmission() || engine.keyedCopySubmission() || engine.a4Submission() || other ||
                    engine.stretchCopySubmission() || (count & 1))
                    return A::sideEffect;
                if (count > (engine.fillSubmission() ? 8u : 2u)) return refuse("rectangle-count", count / 2);
                // Brush types 0 and 1 draw the 8x8 mono pattern uploaded to 423 (brushPattern), 13 the solid colour.
                // Types 6, 7 and a come only from the AHI brush upload (200aedd0, GetProc 1011), which nothing
                // outside the ROM's driver calls, and are refused.
                const uint32_t brush = known[0x41b] ? (values[0x41b] >> 4) & 15 : 13;
                if (brush != 13 && brush != 0 && brush != 1) return refuse("pattern-brush", brush);
                uint8_t pattern[8];
                if (brush != 13 && !brushPattern(configuration, eim, memory, pattern)) return refuse("pattern-brush-data", values[0x423]);
                // The fill routine sends type 1 for erase, mask and overlay with a pattern (2008a048-2008a0e0),
                // always with ROP f0.
                if (brush == 1 && ((values[0x41b] >> 17) & 255) != 0xf0) return refuse("pattern-brush-rop", (values[0x41b] >> 17) & 255);
                for (uint32_t pair = 0; pair < count; pair += 2) {
                    if (!take(first) || !take(second)) return A::sequence;
                    Fill fill{};
                    const auto status = rectangle(configuration, eim, memory, first, second, fill, false);
                    if (status != A::ok) return status;
                    if (brush == 1) {
                        ticks += uint64_t(fill.width) * fill.height;
                        transparentPattern(pattern, first, fill);
                        fills.push_back(std::move(fill));
                        continue;
                    }
                    if (brush == 0) patternPixels(pattern, first, fill);
                    // ROP3 5a is destination xor pattern, f0 is the pattern alone.
                    fill.invert = ((values[0x41b] >> 17) & 255) == 0x5a;
                    if (fill.invert && !engine.fillSubmission()) return A::sideEffect;
                    ticks += uint64_t(fill.width) * fill.height;
                    fills.push_back(std::move(fill));
                }
            } else if (header == 0xc0051c00 || (header & 0xc000ffffu) == 0xc0001b00u) {
                const bool plain = header != 0xc0051c00;
                // A plain copy packet holds n copies as 3n words. The copy helper (200a9cf8) sends one,
                // the software stretch (200b0644) one for each run of its x and y tables.
                const uint32_t copyWords = plain ? ((header >> 16) & 0x3fff) + 1 : 3;
                const bool stretch = engine.stretchCopySubmission(), tile = engine.tileSubmission();
                if (copyWords % 3 || (copyWords != 3 && !stretch)) return A::sideEffect;
                if (plain ? ((!engine.copyHelperSubmission() && !stretch) || !fills.empty() || ++plainPackets != 1) :
                            (!engine.keyedCopySubmission() || ++copyPackets != 1)) return A::sideEffect;
                uint32_t sourceKey = 0, sourceXY;
                bool keyEqual = false;
                if (!plain) {
                    uint32_t control, destinationKey;
                    if (!take(control) || !take(sourceKey) || !take(destinationKey)) return A::sequence;
                    // Source key alone: 5 for mask and overlay, 4 for erase (200aa30c-200aa374, 2008a870).
                    if (control != 0x01000005 && control != 0x01000004) return refuse("keyed-control", control);
                    if (sourceKey > 0xffff || destinationKey) return A::sideEffect;
                    keyEqual = control == 0x01000004;
                    // The compare words stay on the chip for a later stretch that finds this GMC (stretchBlit).
                    compare = uint8_t(compareKnown | (keyEqual ? compareEqual : 0));
                    compareKey = uint16_t(sourceKey);
                }
                std::vector<Area> sources, destinations;
                std::vector<bool> covered;
                for (uint32_t copy = 0; copy < copyWords; copy += 3) {
                    if (!take(sourceXY) || !take(first) || !take(second)) return A::sequence;
                    // Both copy producers send 48f with every copy and never 490 or 491. A colour source
                    // copy reads neither, so any colours a 1bpp text draw left there are allowed.
                    if ((copy + 3 == copyWords && left) || !known[0x48f] || values[0x48f] != 0xffffffff ||
                        !known[0x490] || !known[0x491]) return A::sideEffect;
                    // The software stretch sends a run of no width or height where a shrink drops a column or
                    // row (seen in Outpost). It doesn't filter them, so on the chip they draw nothing.
                    if (stretch && (!(second >> 16) || !(second & 0xffff))) continue;
                    Fill fill{};
                    const auto status = rectangle(configuration, eim, memory, first, second, fill, false, true, false, plain);
                    if (status != A::ok) return status;
                    const uint32_t x = sourceXY >> 16, y = sourceXY & 0xffff;
                    const uint32_t width = second >> 16, height = second & 0xffff;
                    const uint32_t pitch = values[0x46c];
                    // TileBlt sends every run a whole tile wide and high from the tile offset (200abbd0-200abc3c),
                    // so with an offset the first column and row of runs read on past the tile's rows.
                    if (!pitch || pitch > 8192 || (x + width > pitch && !tile) ||
                        x + width > 8191 || y + height > 8191)
                        return A::sideEffect;
                    const uint64_t address = uint64_t(values[0x46b]) + (uint64_t(y) * pitch + x) * 2;
                    const uint64_t length = (uint64_t(height - 1) * pitch + width) * 2;
                    if (address > 0xffffffffu || (address & 1) ||
                        !memory.contains(configuration, eim, uint32_t(address), length)) return A::sequence;
                    fill.sourcePitch = pitch * 2;
                    fill.sourceBase = uint32_t(address + uint64_t(fill.sourceY) * fill.sourcePitch + fill.sourceX * 2);
                    fill.keyed = !plain;
                    fill.plain = plain;
                    // With ROP f0 a keyed copy paints the solid brush colour through the key (mask and erase,
                    // set up by 2009c4ac). ASSUMPTION "keyed copy compare 4": 4 draws where the source equals
                    // the key. Compare 5 draws where it differs, as the overlay pictures show, and the driver
                    // sends 4 for erase alone, which paints where the source is transparent.
                    fill.painted = !plain && values[0x41b] == 0x45e0b4df;
                    fill.paint = fill.colour;
                    fill.keyEqual = keyEqual;
                    fill.colour = sourceKey;
                    // A plain copy with a ROP other than cc (rectangle checked it) is a ROP fill.
                    const uint32_t rop = (values[0x41b] >> 17) & 255;
                    if (plain && rop != 0xcc) {
                        fill.invert = true;
                        fill.colour = rop << 16 | fill.paint;
                    }
                    // Overlapping pixels need direction rules that this producer has not qualified. Rectangles
                    // side by side on one surface share no byte and are drawn.
                    const Area from{address, uint64_t(pitch) * 2, uint64_t(width) * 2, height};
                    const Area to{fill.base, fill.pitch, uint64_t(fill.width) * 2, fill.height};
                    // A plain copy reads only the source pixels under the clipped destination.
                    const Area read = stretch ? from : Area{fill.sourceBase, fill.sourcePitch, uint64_t(fill.width) * 2, fill.height};
                    if (read.overlaps(to)) {
                        // ASSUMPTION "overlapping copy": a single plain copy onto itself on one surface gives what
                        // reading the whole source first would (memmove), in any direction. The ROM's copy helper
                        // sends DP_CNTL 3f (top to bottom, left to right) whichever way it moves, and the Network
                        // panel moves 122 rows of the screen 18 rows down with it. Done as pieces that share no pixel.
                        const size_t before = fills.size();
                        if (!plain || copyWords != 3 || stretch || !splitOverlap(fill, values[0x401], fills)) {
                            fills.resize(before);
                            return refuse("copy-overlap", copy / 3);
                        }
                        ticks += uint64_t(fill.width) * fill.height;
                        continue;
                    }
                    if (copyWords != 3) {
                        // The stretch never sends two runs to the same place (its tables partition the
                        // destination), and what the chip does with an overlap is not known. Refused.
                        const uint32_t dx = first >> 16, dy = first & 0xffff;
                        if (dx + width > stretchLimit || dy + height > stretchLimit) return refuse("stretch-run-bounds", copy / 3);
                        if (covered.empty()) covered.resize(size_t(stretchLimit) * stretchLimit);
                        // ASSUMPTION "TileBlt runs draw in order": with a tile offset the runs of the first column and
                        // row reach under the next ones (see above), which the driver expects to draw over them.
                        for (uint32_t row = dy; row < dy + height && !tile; ++row)
                            for (uint32_t column = dx; column < dx + width; ++column) {
                                if (covered[size_t(row) * stretchLimit + column]) return refuse("stretch-runs-overlap", copy / 3);
                                covered[size_t(row) * stretchLimit + column] = true;
                            }
                        sources.push_back(from);
                        destinations.push_back(to);
                    }
                    ticks += uint64_t(fill.width) * fill.height;
                    fills.push_back(std::move(fill));
                }
                // With the sources clear of every destination the order of the copies changes nothing. A source
                // outside the span from the first destination byte to the last can't share one, so only the
                // rest are checked against each destination.
                uint64_t low = UINT64_MAX, high = 0;
                for (const Area& to : destinations)
                    if (to.rows && to.bytes) low = std::min(low, to.base), high = std::max(high, to.end());
                for (size_t i = 0; i < sources.size(); ++i) {
                    if (sources[i].base >= high || sources[i].end() <= low) continue;
                    for (size_t j = 0; j < destinations.size(); ++j)
                        if (sources[i].overlaps(destinations[j])) return refuse("stretch-source-overlap", uint32_t(i));
                }
            } else if ((header & 0xc000ffffu) == 0xc0001900u) {
                const bool a4 = engine.a4Submission();
                // The host producer writes source field 0 into GMC bits 12..14 for packed 1bpp.
                const bool mono = packedMono && !a4 && known[0x41b] && !((values[0x41b] >> 12) & 7);
                if (a4 ? (!configuration.a4SourceOverEnabled() || ++a4Packets != 1) :
                         (!engine.hostDataSubmission() || ++hostPackets != 1)) return A::sideEffect;
                if (!take(first) || !take(second)) return A::sequence;
                const uint32_t width = second & 0xffff, height = second >> 16;
                // A4 is linear, eight low-nibble-first samples per word, without row padding.
                // Packed 1bpp rows are padded to 32 pixels, one word per 32.
                const uint64_t payload = mono ? uint64_t(width / 32) * height :
                    a4 ? (uint64_t(width) * height + 7) / 8 : uint64_t(width / 2) * height;
                // A4 width and height may be odd: the ROM's word count is the linear one, (w * h + 7) / 8 words
                // (200a9888-200a98a0; 4002 for 252x127 at 200a9a9c), so rows don't start on a byte and the
                // last word is part used.
                if (!width || (width & (mono ? 31 : a4 ? 0 : 1)) || !height ||
                    payload + 1 != ((header >> 16) & 0x3fff))
                    return A::sideEffect;
                if (payload > left) return A::sequence;
                if (payload != left) return A::sideEffect;
                Fill fill{};
                const auto status = rectangle(configuration, eim, memory, first, second, fill, true, false, a4, false, mono);
                if (status != A::ok) return status;
                if (a4) {
                    const auto sourceStatus = a4Source(configuration, eim, memory, first, width, height, fill);
                    if (sourceStatus != A::ok) return sourceStatus;
                }
                fill.pixels.reserve(size_t(fill.width) * fill.height);
                const uint32_t samplesPerWord = mono ? 32 : a4 ? 8 : 2;
                // Samples run in rows of width; x and y follow the sample index, which stops at width * height.
                const uint64_t samples = uint64_t(width) * height;
                uint64_t index = 0;
                uint32_t x = 0, y = 0;
                for (uint64_t word = 0; word < payload; ++word) {
                    uint32_t pixels;
                    // payload <= left, so a ring read straight from the bank can't run out.
                    if (ring) {
                        const uint8_t* at = ring + cursor * 4;
                        pixels = uint32_t(at[0]) | uint32_t(at[1]) << 8 | uint32_t(at[2]) << 16 | uint32_t(at[3]) << 24;
                        cursor = (cursor + 1) & (words - 1);
                        --left;
                    } else if (!take(pixels)) return A::sequence;
                    for (uint32_t sample = 0; sample < samplesPerWord && index < samples; ++sample, ++index) {
                        if (y >= fill.sourceY && y - fill.sourceY < fill.height &&
                            x >= fill.sourceX && x - fill.sourceX < fill.width)
                            fill.pixels.push_back(mono ? virtualPackedMonoColour(virtualPackedMonoBit(pixels, sample)) :
                                uint16_t((pixels >> (sample * (a4 ? 4 : 16))) & (a4 ? 15 : 0xffff)));
                        if (++x == width) { x = 0; ++y; }
                    }
                }
                ticks += uint64_t(fill.width) * fill.height;
                fills.push_back(std::move(fill));
            } else return A::sideEffect;
        }
        if ((engine.hostDataSubmission() && hostPackets != 1) ||
            (engine.keyedCopySubmission() && copyPackets != 1) ||
            (engine.a4Submission() && a4Packets != 1) || (other && otherPackets != 1) ||
            (values[0x41b] == 0x5598b4df && plainPackets != 1 && other != Imx1GraphicsEngine::stretchBlit &&
             other != Imx1GraphicsEngine::transform)) return A::sideEffect;
        batch.option = values[0x4a0];
        queuedWords += batch.words;
        batches.push_back(std::move(batch));
        return A::ok;
    }
   public:
    // Tests: directFills off makes complete take every fill through accessGpu; directFillCount counts the fills
    // fastFill took.
    static inline bool directFills = true;
    // Tests: directRing off makes decode read every ring word through accessGpu.
    static inline bool directRing = true;
    static inline uint64_t directFillCount = 0;
    Imx1BootstrapAccess complete(Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                 Imx1GraphicsMemory& memory) {
        using A = Imx1BootstrapAccess;
        if (!configuration.engineState().completed()) return A::sequence;
        touched = true;
        while (configuration.engineState().completed()) {
            if (batches.empty()) return A::sequence;
            const auto& batch = batches.front();
            // Validate both surfaces before writing this batch, including after reset.
            for (const auto& fill : batch.fills) {
                if (displayFill(fill)) continue;
                if (idctFill(fill)) {
                    bool inside = memory.contains(configuration, eim, fill.base, 7 * fill.pitch + 8);
                    for (unsigned reference = 0; reference < ((fill.sourceX & 16) ? 2u : 1u) && !(fill.sourceX & 64); ++reference) {
                        const uint32_t pitch = (fill.sourcePitch >> (reference * 16)) & 0xffff;
                        const int32_t lastX = idctLast(fill, reference ? fill.paint : fill.sourceY, false);
                        const int32_t lastY = idctLast(fill, reference ? fill.paint : fill.sourceY, true);
                        inside = inside && pitch && memory.contains(configuration, eim, reference ? fill.colour : fill.sourceBase,
                                                                    uint64_t(lastY) * pitch + uint64_t(lastX) + 1);
                    }
                    if (!inside) return A::sequence;
                    continue;
                }
                if (planeFill(fill)) {
                    const uint32_t ratioX = fill.paint & 0xffff, ratioY = fill.paint >> 16;
                    if (fill.height && (!memory.contains(configuration, eim, fill.base, uint64_t(fill.height - 1) * fill.pitch + fill.width) ||
                        !memory.contains(configuration, eim, fill.sourceBase, uint64_t(stretchStep(fill.sourceY + fill.height - 1, ratioY) + 1) *
                                         fill.sourcePitch + stretchStep(fill.sourceX + fill.width - 1, ratioX) + 2))) return A::sequence;
                    continue;
                }
                const uint64_t destinationLength = fill.height ? uint64_t(fill.height - 1) * fill.pitch + fill.width * 2 : 0;
                const uint64_t sourceLength = !fill.height ? 0 : sourceBytes(fill);
                if (destinationLength && ((fill.base & 1) || !memory.contains(configuration, eim, fill.base, destinationLength) ||
                    ((fill.keyed || fill.plain || fill.a4) && !memory.contains(configuration, eim, sourceStart(fill), sourceLength)))) return A::sequence;
            }
            // The overlay words go to a copy first, so a refused one leaves none of the batch written.
            if (std::any_of(batch.fills.begin(), batch.fills.end(), [](const Fill& fill) { return displayFill(fill); })) {
                auto display = configuration.displayState();
                const auto status = displayWords(configuration, display, batch);
                if (status != A::ok) return status;
            }
            for (const auto& fill : batch.fills) {
                const auto status = displayFill(fill) ? configuration.ringDisplayWord(fill.base, fill.colour) :
                                                        completeFill(configuration, eim, memory, fill);
                if (status != A::ok) return status;
            }
            configuration.completeEngine(batch.option);
            queuedWords -= batch.words;
            keepFills(batches.front());
            batches.pop_front();
        }
        return A::ok;
    }
    struct Fill {
        uint32_t base = 0, pitch = 0, width = 0, height = 0, colour = 0, sourceX = 0, sourceY = 0;
        uint32_t sourceBase = 0, sourcePitch = 0;
        bool keyed = false, plain = false, a4 = false, invert = false;
        // An A4 fill without pixels is the constant blend, its alphas in colour as 484 holds them.
        // A plain fill with keyEqual is the rotate and mirror blit: its source moves by colour bytes for each
        // destination column and by sourcePitch bytes for each row, either of them negative (two's complement).
        // paint: the colour a keyed copy with ROP f0 writes. doubled: a stretch blit source, read at the ratios
        // in paint (8.8, x low, y high; 0 for 80 hex both ways, each pixel twice, as a fill saved before ratios).
        uint32_t paint = 0;
        bool doubled = false, keyEqual = false, painted = false;
        std::vector<uint16_t> pixels;
    };
    // One fill of a batch complete has checked: straight on the bank storage where fastFill can take it, else
    // through accessGpu. Public for tests.
    // With a host GPU attached (Fast only) the fill goes there where gpuFill can take it; in differential mode it
    // runs on the GPU's CPU-only shadow copy too and the GPU's pages are checked against it.
    static Imx1BootstrapAccess completeFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                            Imx1GraphicsMemory& memory, const Fill& fill) {
        if (auto* gpu = memory.gpuResidency()) {
            Imx1GraphicsMemory* shadow = gpu->mirror ? gpu->shadowMemory() : nullptr;
            if (shadow) completeFillCpu(configuration, eim, *shadow, fill);
            Imx1GpuFill drawn;
            if (gpuFill(configuration, eim, memory, fill, drawn) && gpu->fill(drawn)) {
                if (shadow) gpu->compare(drawn);
                return Imx1BootstrapAccess::ok;
            }
            ++gpu->cpuFills;
        }
        return completeFillCpu(configuration, eim, memory, fill);
    }
    // Tests: gpuFills off keeps every fill on the CPU.
    static inline bool gpuFills = true;
    // A fill for the host GPU, with both ranges resolved to bank offsets. Only fills the GPU draws exactly as the
    // CPU loop does: rows that don't overlap each other, and a source that shares no byte with the destination
    // (the CPU loop reads and writes pixel by pixel, the GPU reads the source as it was before the fill).
    static bool gpuFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim, const Imx1GraphicsMemory& memory,
                        const Fill& fill, Imx1GpuFill& out) {
        if (!gpuFills || !fill.width || !fill.height || planeFill(fill) || idctFill(fill) || smoothFill(fill) ||
            patternFill(fill) || maskFill(fill) || ropFill(fill) ||
            ((fill.base | fill.pitch) & 1) || (fill.a4 && fill.doubled) ||
            (fill.a4 && fill.pixels.empty()) || transformed(fill) ||
            (fill.doubled && (ratioX(fill) != 0x80 || ratioY(fill) != 0x80)) ||
            (fill.height > 1 && fill.pitch < fill.width * 2) ||
            (!fill.pixels.empty() && fill.pixels.size() != size_t(fill.width) * fill.height)) return false;
        const bool copy = fill.keyed || fill.plain, source = copy || fill.a4;
        if (source && ((fill.sourceBase | fill.sourcePitch) & 1)) return false;
        // TileBlt's runs that read on past the tile's rows stay on the CPU.
        if (fill.plain && !fill.doubled && fill.height > 1 && fill.sourcePitch < fill.width * 2) return false;
        const uint64_t length = uint64_t(fill.height - 1) * fill.pitch + fill.width * 2;
        if (!memory.contains(configuration, eim, fill.base, length, &out.bank, &out.base)) return false;
        out.pitch = fill.pitch;
        out.width = fill.width;
        out.height = fill.height;
        out.colour = fill.colour;
        out.copy = copy;
        out.keyed = fill.keyed;
        out.doubled = copy && fill.doubled;
        out.invert = fill.invert;
        out.a4 = fill.a4;
        out.painted = copy && fill.painted;
        out.keyEqual = fill.keyEqual;
        out.paint = fill.paint;
        out.pixels = !copy && !fill.pixels.empty() ? fill.pixels.data() : nullptr;
        if (source) {
            const uint64_t sourceLength = sourceBytes(fill);
            if (!memory.contains(configuration, eim, fill.sourceBase, sourceLength, &out.sourceBank, &out.sourceBase)) return false;
            if (out.sourceBank == out.bank && out.sourceBase < out.base + length && out.base < out.sourceBase + sourceLength)
                return false;
            out.sourcePitch = fill.sourcePitch;
            out.sourceLength = uint32_t(sourceLength);
            out.sourceX = fill.doubled ? fill.sourceX : 0;
            out.sourceY = fill.doubled ? fill.sourceY : 0;
        }
        return true;
    }
    // The CPU model's fill. Public for tests.
    static Imx1BootstrapAccess completeFillCpu(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                               Imx1GraphicsMemory& memory, const Fill& fill) {
        using A = Imx1BootstrapAccess;
        if (planeFill(fill)) return completePlaneFill(configuration, eim, memory, fill);
        if (idctFill(fill)) return completeIdctFill(configuration, eim, memory, fill);
        if (smoothFill(fill)) return completeSmoothFill(configuration, eim, memory, fill);
        if (patternFill(fill)) return completePatternFill(configuration, eim, memory, fill);
        if (fastFill(configuration, eim, memory, fill)) return A::ok;
        const bool masked = maskFill(fill), rop = ropFill(fill);
        for (uint32_t y = 0; y < fill.height; ++y)
            for (uint32_t x = 0; x < fill.width; ++x) {
                uint32_t colour = fill.pixels.empty() ? fill.colour : fill.pixels[size_t(y) * fill.width + x];
                if (masked && !colour) continue;
                if (fill.keyed || fill.plain) {
                    // A stretch source steps from the unclipped origin at the ratios.
                    const uint32_t at = fill.doubled ?
                        fill.sourceBase + stretchStep(fill.sourceY + y, ratioY(fill)) * fill.sourcePitch +
                        stretchStep(fill.sourceX + x, ratioX(fill)) * 2 :
                        transformed(fill) ? fill.sourceBase + y * fill.sourcePitch + x * fill.colour :
                        fill.sourceBase + y * fill.sourcePitch + x * 2;
                    const auto status = memory.accessGpu(configuration, eim, at, 2, false, colour);
                    if (status != A::ok) return status;
                    if (fill.keyed && (colour == fill.colour) != fill.keyEqual) continue;
                    if (fill.painted) colour = fill.paint;
                }
                if (fill.invert) {
                    uint32_t destination = 0;
                    if (memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x * 2,
                                         2, false, destination) != A::ok) return A::sequence;
                    colour = rop ? rop3(fill.colour >> 16, fill.colour, colour, destination) : (destination ^ colour) & 0xffff;
                }
                if (fill.a4) {
                    uint32_t source = 0, destination = 0;
                    if (memory.accessGpu(configuration, eim, fill.sourceBase + y * fill.sourcePitch + x * 2,
                                         2, false, source) != A::ok ||
                        memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x * 2,
                                         2, false, destination) != A::ok) return A::sequence;
                    colour = fill.pixels.empty() ? virtualBlend(destination, source, fill.colour) :
                                                   virtualA4Blend(destination, source, colour);
                }
                const auto status = memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x * 2,
                                                      2, true, colour);
                if (status != A::ok) return status;
            }
        return A::ok;
    }
   private:
    static uint32_t read16(const uint8_t* at) { return uint32_t(at[0]) | uint32_t(at[1]) << 8; }
    // fastFill's pixels for one kind of fill, picked at compile time: inline pixels, a source copy (keyed or
    // not, doubled or not), invert and A4. Each pixel reads and writes in the accessGpu loop's order, so a source
    // or row that overlaps the destination gives the same result. first and end take each row's written span.
    template <bool kPixels, bool kCopy, bool kKeyed, bool kDoubled, bool kInvert, bool kA4>
    static void fillRows(const Fill& fill, uint8_t* destination, const uint8_t* from, uint32_t offset,
                         uint64_t& writes, uint32_t& first, uint32_t& end) {
        // The fill's fields as locals: the byte stores below may alias them, so the compiler would load them again
        // for every pixel.
        const uint32_t width = fill.width, height = fill.height, pitch = fill.pitch, sourcePitch = fill.sourcePitch;
        const uint32_t fillColour = fill.colour, paint = fill.paint, sourceX = fill.sourceX, sourceY = fill.sourceY;
        const uint32_t xRatio = ratioX(fill), yRatio = ratioY(fill);
        const bool painted = fill.painted, keyEqual = fill.keyEqual, inlineAlpha = !fill.pixels.empty();
        const uint16_t* pixels = fill.pixels.data();
        // The key four times over as source bytes, for keyed copies whose key fits a pixel.
        const bool skipKeys = !keyEqual && fillColour <= 0xffff;
        uint64_t keyFour = 0;
        {
            uint8_t bytes[8];
            for (unsigned i = 0; i < 8; i += 2) { bytes[i] = uint8_t(fillColour); bytes[i + 1] = uint8_t(fillColour >> 8); }
            std::memcpy(&keyFour, bytes, 8);
        }
        uint32_t rowFirst = first, rowEnd = end;
        uint64_t written = writes;
        for (uint32_t y = 0; y < height; ++y) {
            const uint32_t row = y * pitch;
            uint8_t* out = destination + row;
            const uint16_t* in = kPixels ? pixels + size_t(y) * width : nullptr;
            const uint8_t* source = !kCopy ? nullptr :
                from + (kDoubled ? stretchStep(sourceY + y, yRatio) * sourcePitch : y * sourcePitch);
            const uint8_t* alphaSource = kA4 ? from + y * sourcePitch : nullptr;
            // The source row starts at or after the destination row or shares no byte with it, so a pixel by pixel
            // copy reads nothing it wrote.
            const bool moveSafe = kCopy && !painted && (uintptr_t(source) >= uintptr_t(out) ||
                                                        uintptr_t(source) + uintptr_t(width) * 2 <= uintptr_t(out));
            // A plain copy row where moveSafe holds is a move.
            if constexpr (kCopy && !kKeyed && !kDoubled && !kInvert && !kA4) {
                if (moveSafe) {
                    std::memmove(out, source, size_t(width) * 2);
                    written += width;
                    rowFirst = std::min(rowFirst, offset + row);
                    rowEnd = std::max(rowEnd, offset + row + width * 2);
                    continue;
                }
            }
            uint32_t low = 0, high = 0;
            for (uint32_t x = 0; x < width; ++x) {
                if constexpr (kKeyed && !kDoubled) {
                    // Four source pixels that all hold the key are skipped at once: none of them is written, so
                    // nothing they read can have changed in between. Four that none of them holds are copied at
                    // once where the row reads nothing it wrote (as for the plain copy's move).
                    if (skipKeys && !(x & 3) && x + 4 <= width) {
                        uint64_t four;
                        std::memcpy(&four, source + x * 2, 8);
                        const uint64_t lanes = four ^ keyFour;
                        if (!lanes) {
                            x += 3;
                            continue;
                        }
                        const bool anyKey = (lanes - 0x0001000100010001ull) & ~lanes & 0x8000800080008000ull;
                        if (!kInvert && !kA4 && !anyKey && moveSafe) {
                            std::memcpy(out + x * 2, &four, 8);
                            if (high == 0) low = x * 2;
                            high = x * 2 + 8;
                            written += 4;
                            x += 3;
                            continue;
                        }
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
                        if (!kInvert && !kA4 && moveSafe) {
                            // Some of the four hold the key: the others go in at once over the destination's
                            // pixels, which the key lanes keep. Bit 15 of each lane is set where the lane isn't
                            // the key (exact per lane, no borrow between lanes).
                            const uint64_t low15 = 0x7fff7fff7fff7fffull;
                            const uint64_t set = (((lanes & low15) + low15) | lanes) & 0x8000800080008000ull;
                            const uint64_t mask = (set >> 15) * 0xffff;
                            uint64_t old;
                            std::memcpy(&old, out + x * 2, 8);
                            const uint64_t merged = (old & ~mask) | (four & mask);
                            std::memcpy(out + x * 2, &merged, 8);
                            const uint32_t firstLane = uint32_t(__builtin_ctzll(set)) >> 4;
                            const uint32_t lastLane = uint32_t(63 - __builtin_clzll(set)) >> 4;
                            if (high == 0) low = x * 2 + firstLane * 2;
                            high = x * 2 + lastLane * 2 + 2;
                            written += uint32_t(__builtin_popcountll(set));
                            x += 3;
                            continue;
                        }
#endif
                    }
                }
                uint32_t colour = kPixels ? in[x] : fillColour;
                if constexpr (kCopy) {
                    colour = read16(source + (kDoubled ? stretchStep(sourceX + x, xRatio) * 2 : x * 2));
                    if (kKeyed && (colour == fillColour) != keyEqual) continue;
                    if (painted) colour = paint;
                }
                if constexpr (kInvert) colour = (read16(out + x * 2) ^ colour) & 0xffff;
                if constexpr (kA4) {
                    // Alpha 0 keeps the destination and 15 takes the source, as virtualA4Blend gives.
                    const uint32_t under = read16(out + x * 2), over = read16(alphaSource + x * 2);
                    if (inlineAlpha) colour = colour == 0 ? under : colour == 15 ? over : virtualA4Blend(under, over, colour);
                    else colour = virtualBlend(under, over, fillColour);
                }
                out[x * 2] = uint8_t(colour);
                out[x * 2 + 1] = uint8_t(colour >> 8);
                if constexpr (kKeyed) {
                    if (high == 0) low = x * 2;
                    high = x * 2 + 2;
                    ++written;
                }
            }
            if constexpr (!kKeyed) {
                high = width * 2;
                written += width;
            }
            if (high) {
                rowFirst = std::min(rowFirst, offset + row + low);
                rowEnd = std::max(rowEnd, offset + row + high);
            }
        }
        first = rowFirst;
        end = rowEnd;
        writes = written;
    }
    template <bool... kFixed>
    static void fillKind(const bool* kinds, const Fill& fill, uint8_t* destination, const uint8_t* from,
                         uint32_t offset, uint64_t& writes, uint32_t& first, uint32_t& end) {
        if constexpr (sizeof...(kFixed) == 6) fillRows<kFixed...>(fill, destination, from, offset, writes, first, end);
        else if (kinds[sizeof...(kFixed)]) fillKind<kFixed..., true>(kinds, fill, destination, from, offset, writes, first, end);
        else fillKind<kFixed..., false>(kinds, fill, destination, from, offset, writes, first, end);
    }
    // A fill complete runs straight on the bank storage, with the same reads and writes in the same order as the
    // accessGpu loop. Only for fills where every one of those accesses is aligned and inside the ranges the batch
    // checked, so none can fail; false, with nothing done, for the rest.
    static bool fastFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim, Imx1GraphicsMemory& memory,
                         const Fill& fill) {
        if (directFills && transformed(fill) && !fill.keyed && !fill.a4 && !fill.invert && !fill.doubled && !fill.painted &&
            fill.pixels.empty()) return fastTransform(configuration, eim, memory, fill);
        if (!directFills || !fill.width || !fill.height || planeFill(fill) || idctFill(fill) || smoothFill(fill) ||
            patternFill(fill) || maskFill(fill) || ropFill(fill) ||
            ((fill.base | fill.pitch) & 1) || (fill.a4 && fill.doubled) ||
            transformed(fill) ||
            (!fill.pixels.empty() && fill.pixels.size() != size_t(fill.width) * fill.height)) return false;
        const bool source = fill.keyed || fill.plain || fill.a4;
        if (source && ((fill.sourceBase | fill.sourcePitch) & 1)) return false;
        unsigned bank = 0, sourceBank = 0;
        uint32_t offset = 0, sourceOffset = 0;
        // With a fill worker attached the spans skip the fence: the job runs after every one queued before it.
        Imx1GraphicsWorker* const worker = fillWorker(memory);
        const uint64_t length = uint64_t(fill.height - 1) * fill.pitch + fill.width * 2;
        uint8_t* destination = worker ? memory.queuedSpan(configuration, eim, fill.base, length, bank, offset) :
                                        memory.gpuSpan(configuration, eim, fill.base, length, bank, offset);
        if (!destination) return false;
        const uint8_t* from = nullptr;
        // The source range the batch check worked out.
        const uint64_t sourceLength = source ? sourceBytes(fill) : 0;
        if (source) {
            from = worker ? memory.queuedSpan(configuration, eim, fill.sourceBase, sourceLength, sourceBank, sourceOffset) :
                            memory.gpuSpan(configuration, eim, fill.sourceBase, sourceLength, sourceBank, sourceOffset);
            if (!from) return false;
        }
        const bool copy = fill.keyed || fill.plain;
        const bool kinds[6] = {!copy && !fill.pixels.empty(), copy, fill.keyed, copy && fill.doubled, fill.invert, fill.a4};
        ++directFillCount;
        if (worker) {
            queueFill(*worker, fill, kinds, false, destination, from, 0, bank, offset, length, sourceBank, sourceOffset,
                      sourceLength);
            return true;
        }
        uint64_t writes = 0;
        uint32_t first = UINT32_MAX, end = 0;
        fillKind<>(kinds, fill, destination, from, offset, writes, first, end);
        memory.noteWrites(bank, first, end, writes);
        return true;
    }
    // The rotate and mirror blit straight on the bank storage: each pixel read from its source and then written,
    // in the accessGpu loop's order, so a source that overlaps the destination gives the same result. Only with
    // even bases and steps, so every access is aligned and inside the ranges the batch checked.
    static bool fastTransform(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim, Imx1GraphicsMemory& memory,
                              const Fill& fill) {
        if (!fill.width || !fill.height || ((fill.base | fill.pitch | fill.sourceBase | fill.colour | fill.sourcePitch) & 1))
            return false;
        const uint64_t length = uint64_t(fill.height - 1) * fill.pitch + fill.width * 2;
        unsigned bank = 0, sourceBank = 0;
        uint32_t offset = 0, sourceOffset = 0;
        Imx1GraphicsWorker* const worker = fillWorker(memory);
        uint8_t* destination = worker ? memory.queuedSpan(configuration, eim, fill.base, length, bank, offset) :
                                        memory.gpuSpan(configuration, eim, fill.base, length, bank, offset);
        if (!destination) return false;
        const uint32_t start = sourceStart(fill);
        const uint64_t sourceLength = sourceBytes(fill);
        const uint8_t* from = worker ? memory.queuedSpan(configuration, eim, start, sourceLength, sourceBank, sourceOffset) :
                                       memory.gpuSpan(configuration, eim, start, sourceLength, sourceBank, sourceOffset);
        if (!from) return false;
        const int64_t origin = int64_t(uint32_t(fill.sourceBase - start));
        ++directFillCount;
        if (worker) {
            queueFill(*worker, fill, nullptr, true, destination, from, origin, bank, offset, length, sourceBank,
                      sourceOffset, sourceLength);
            return true;
        }
        transformRows(fill, destination, from, origin);
        memory.noteWrites(bank, offset, uint32_t(offset + length), uint64_t(fill.width) * fill.height);
        return true;
    }
    // fastTransform's pixels. origin: the byte offset of the fill's source base from from.
    static void transformRows(const Fill& fill, uint8_t* destination, const uint8_t* from, int64_t origin) {
        // Byte offsets from the source start: column x of row y reads at origin + y * row + x * column.
        const int64_t column = signedStep(fill.colour), row = signedStep(fill.sourcePitch);
        for (uint32_t y = 0; y < fill.height; ++y) {
            uint8_t* to = destination + uint64_t(y) * fill.pitch;
            int64_t at = origin + int64_t(y) * row;
            for (uint32_t x = 0; x < fill.width; ++x, to += 2, at += column) {
                const uint8_t low = from[at], high = from[at + 1];
                to[0] = low;
                to[1] = high;
            }
        }
    }
    // The memory's fence as the fill worker, or none.
    static Imx1GraphicsWorker* fillWorker(const Imx1GraphicsMemory& memory);
    // Hands one fill fastFill or fastTransform has checked to the worker (kinds: fillKind's, or none for a transform).
    static void queueFill(Imx1GraphicsWorker& worker, const Fill& fill, const bool* kinds, bool transform,
                          uint8_t* destination, const uint8_t* from, int64_t origin, unsigned bank, uint32_t offset,
                          uint64_t length, unsigned sourceBank, uint32_t sourceOffset, uint64_t sourceLength);
    friend class Imx1GraphicsWorker;
    // A plain copy whose source and destination share pixels, as pieces that don't, in an order where no piece
    // reads what an earlier one wrote, or whole when it doesn't move. A move with a row part goes in pieces of that many whole rows, last rows
    // first when moving down; one along a row goes in pieces of that many columns, last columns first when moving
    // right. A move that isn't whole rows needs both rectangles inside the rows of the surface at surface.
    static bool splitOverlap(const Fill& fill, uint32_t surface, std::vector<Fill>& out) {
        const int64_t pitch = fill.pitch, width = fill.width, height = fill.height;
        const int64_t move = int64_t(fill.base) - int64_t(fill.sourceBase);
        if (!width || !height || pitch != int64_t(fill.sourcePitch) || width * 2 > pitch || (move & 1)) return false;
        // A copy onto the very same pixels writes back what it reads, in any order (MicroQuad copies the whole
        // 320x320 screen onto itself). Each pixel is read before it is written, so it goes as one piece.
        if (!move) {
            out.push_back(fill);
            return true;
        }
        int64_t rowMove = move / pitch, columnMove = 0;
        if (move % pitch) {
            auto inRow = [&](uint32_t at) { return at >= surface && (at - surface) % pitch + width * 2 <= pitch; };
            if (!inRow(fill.base) || !inRow(fill.sourceBase)) return false;
            const int64_t to = int64_t(fill.base) - surface, from = int64_t(fill.sourceBase) - surface;
            rowMove = to / pitch - from / pitch;
            columnMove = (to % pitch - from % pitch) / 2;
        }
        const bool rows = rowMove != 0;
        const int64_t step = std::abs(rows ? rowMove : columnMove);
        if (!step) return false;
        if (rows ? step >= height : step >= width) {
            out.push_back(fill);
            return true;
        }
        const int64_t length = rows ? height : width;
        for (int64_t i = 0; i < length; i += step) {
            const int64_t size = std::min(step, length - i);
            const int64_t start = move > 0 ? length - i - size : i;
            Fill piece = fill;
            const uint32_t offset = uint32_t(rows ? start * pitch : start * 2);
            piece.base += offset;
            piece.sourceBase += offset;
            (rows ? piece.height : piece.width) = uint32_t(size);
            out.push_back(std::move(piece));
        }
        return true;
    }
    // The software stretch takes at most 400 hex pixels each way (200b0c10).
    static constexpr uint32_t stretchLimit = 0x400;
    // A rectangle in memory: rows of bytes from base, pitch apart.
    struct Area {
        uint64_t base, pitch, bytes, rows;
        uint64_t end() const { return base + (rows - 1) * pitch + bytes; }
        // Whether a row of this one shares a byte with a row of the other.
        bool overlaps(const Area& other) const {
            if (!rows || !bytes || !other.rows || !other.bytes) return false;
            if (base >= other.end() || other.base >= end()) return false;
            if ((rows > 1 && !pitch) || (other.rows > 1 && !other.pitch)) return true;
            for (uint64_t row = 0; row < rows; ++row) {
                const uint64_t first = base + row * pitch, last = first + bytes;
                if (first >= other.end()) break;
                if (last <= other.base) continue;
                // The other's rows that start before this row ends and end after it starts.
                const uint64_t high = other.rows == 1 ? 0 : std::min(other.rows - 1, (last - other.base - 1) / other.pitch);
                const uint64_t low = first < other.base + other.bytes ? 0 :
                    other.rows == 1 ? 1 : (first - other.base - other.bytes) / other.pitch + 1;
                if (low <= high) return true;
            }
            return false;
        }
    };
    // A stretch fill's x and y ratios in 8.8.
    static uint32_t ratioX(const Fill& fill) { return fill.paint ? fill.paint & 0xffff : 0x80; }
    static uint32_t ratioY(const Fill& fill) { return fill.paint ? fill.paint >> 16 : 0x80; }
    // The source column or row a stretch reads for destination column or row i of the unclipped rectangle.
    static uint32_t stretchStep(uint32_t i, uint32_t ratio) { return uint32_t((uint64_t(i) * ratio) >> 8); }
    static bool transformed(const Fill& fill) { return fill.plain && fill.keyEqual; }
    // A smooth stretch (stretchBlit with 488 02020008): plain, doubled and painted, which no other fill is
    // (only keyed copies are painted).
    static bool smoothFill(const Fill& fill) { return fill.plain && fill.doubled && fill.painted && !fill.keyed && !fill.a4; }
    // A plain copy with a ROP other than cc: invert set, the ROP in colour bits 16-23 and the solid brush colour in
    // 0-15. No other plain copy sets invert.
    static bool ropFill(const Fill& fill) {
        return fill.plain && fill.invert && !fill.keyed && !fill.a4 && !fill.doubled && !fill.keyEqual;
    }
    // TwGfxMaskBlt's copy: a plain copy with pixels, 1 where the source is drawn and 0 where the destination stays.
    // No other plain copy carries pixels.
    static bool maskFill(const Fill& fill) {
        return fill.plain && !fill.pixels.empty() && !fill.keyed && !fill.a4 && !fill.doubled && !fill.keyEqual && !fill.invert;
    }
    // ROP3 on 16 bits: bit i of rop is the result for pattern bit i >> 2, source bit (i >> 1) & 1 and destination
    // bit i & 1.
    static uint32_t rop3(uint32_t rop, uint32_t pattern, uint32_t source, uint32_t destination) {
        uint32_t result = 0;
        for (unsigned i = 0; i < 8; ++i)
            if ((rop >> i) & 1)
                result |= ((i & 4) ? pattern : ~pattern) & ((i & 2) ? source : ~source) & ((i & 1) ? destination : ~destination);
        return result & 0xffff;
    }
    // A transform's source step for one destination column (colour) or row (sourcePitch), signed.
    static int64_t signedStep(uint32_t step) { return int64_t(int32_t(step)); }
    // Where the bytes a fill reads begin: sourceBase, or for a transform the lowest pixel it reaches.
    static uint32_t sourceStart(const Fill& fill) {
        if (!transformed(fill) || !fill.width || !fill.height) return fill.sourceBase;
        const int64_t x = signedStep(fill.colour) * (fill.width - 1), y = signedStep(fill.sourcePitch) * (fill.height - 1);
        return uint32_t(int64_t(fill.sourceBase) + std::min<int64_t>(x, 0) + std::min<int64_t>(y, 0));
    }
    // The bytes from sourceStart a fill reads. A stretch's sourceBase is the unclipped origin's pixel.
    static uint64_t sourceBytes(const Fill& fill) {
        if (transformed(fill)) return uint64_t(std::abs(signedStep(fill.colour)) * (fill.width - 1) +
                                               std::abs(signedStep(fill.sourcePitch)) * (fill.height - 1) + 2);
        if (!fill.doubled) return uint64_t(fill.height - 1) * fill.sourcePitch + fill.width * 2;
        // The smooth filter reads one more column and row.
        const uint32_t more = smoothFill(fill) ? 1 : 0;
        return uint64_t(stretchStep(fill.sourceY + fill.height - 1, ratioY(fill)) + more) * fill.sourcePitch +
               (stretchStep(fill.sourceX + fill.width - 1, ratioX(fill)) + 1 + more) * 2;
    }
    struct Batch {
        uint32_t end = 0, words = 0, option = 0;
        std::vector<Fill> fills;
    };
    static constexpr std::array<uint32_t,42> registers{{0x410,0x411,0x412,0x422,0x464,0x465,0x466,0x4a1,0x41b,0x41f,0x472,0x4b2,0x4b1,
        0x490,0x491,0x46f,0x470,0x401,0x402,0x46b,0x46c,0x41e,0x488,0x484,0x471,
        0x423,0x41d,0x4b3,0x30f,0x42e,0x42f,0x430,0x431,0x432,0x433,0x4a0,0x48f,0x418,0x419,0x420,0x421,0x416}};
    // The registers rectangle needs known, without and with A4 or blend: registers but 48f, 422, 410-412 and 464-466,
    // and 416, 418-419 and 420-421 only with A4 or blend.
    struct RectangleKnown { std::array<std::array<uint16_t, registers.size()>, 2> list; std::array<size_t, 2> count; };
    static constexpr RectangleKnown rectangleKnown = [] {
        RectangleKnown out{};
        for (unsigned blend = 0; blend < 2; ++blend)
            for (auto reg : registers)
                if (reg != 0x48f && reg != 0x422 && (reg < 0x410 || reg > 0x412) && (reg < 0x464 || reg > 0x466) &&
                    (blend || (reg != 0x418 && reg != 0x419 && reg != 0x420 && reg != 0x421 && reg != 0x416)))
                    out.list[blend][out.count[blend]++] = uint16_t(reg);
        return out;
    }();
    // registers as a table by number.
    static constexpr std::array<bool, 0x800> storable = [] {
        std::array<bool, 0x800> out{};
        for (auto reg : registers) out[reg] = true;
        return out;
    }();
    bool store(uint32_t reg, uint32_t value, bool packedMono) {
        if (reg >= storable.size() || !storable[reg]) return false;
        values[reg] = value;
        known[reg] = true;
        // GMC selects the same source and ROP fields as DP_MIX in the native helpers.
        if (reg == 0x41b && known[0x4b2] &&
            (mixAlias(value) || (packedMono && value == 0x579804df)))
            values[0x4b2] = (values[0x4b2] & ~0x01ff0700u) |
                ((value >> 1) & 0x00ff0000u) | ((value >> 17) & 0x700u) | ((value >> 7) & 0x01000000u);
        return true;
    }
    // GMC words whose source and ROP fields store() copies into DP_MIX, so 4b2 holds what the engine uses after
    // any of them, whichever of 41b and 4b2 came last. d598b4df is the stretch blit's own (200b085c-200b0868).
    // The brush type in bits 4-7 doesn't touch those fields: 8x8 brush types 0 and 1 count as the solid brush's d.
    static uint32_t solidBrushGmc(uint32_t value) {
        return (value & 0xff) == 0x0f || (value & 0xff) == 0x1f ? (value & ~0xffu) | 0xdf : value;
    }
    static bool mixAlias(uint32_t value) {
        value = solidBrushGmc(value);
        return value == 0x5798b4df || value == 0x4598b4df || value == 0x45e0b4df || value == 0x55e0b4df ||
               value == 0xd798d4df || value == 0x5598b4df || value == 0xd598b4df;
    }
    // Packed 1bpp drawing below is explicit virtual policy. The original writer copies
    // source halfwords unchanged and proves none of it, and physical W4200 behaviour is unknown.
    // virtualPackedMonoMsbFirst: source bytes run left to right, bit 7 of each byte first.
    static bool virtualPackedMonoBit(uint32_t word, uint32_t sample) {
        return (word >> ((sample & ~7u) + 7 - (sample & 7))) & 1;
    }
    // virtualPackedMonoSetBitForeground: set bits take register 490, clear bits 491, as RGB565.
    // 490 and 491 as the copy and A4 producers have met them: ffffffff and 0 from the setup, or 0 and
    // 0000ffff left by the ROM's 1bpp text draw. The ROM wrote nothing else to them from boot to the launcher.
    bool staleTextColours() const {
        return known[0x490] && known[0x491] && ((values[0x490] == 0xffffffff && !values[0x491]) ||
                                                (!values[0x490] && values[0x491] == 0xffff));
    }
    uint16_t virtualPackedMonoColour(bool bit) const { return uint16_t(values[bit ? 0x490 : 0x491]); }
    // virtualPackedMonoOpaqueCopy: every visible pixel replaces the destination.
    // virtualPackedMonoZeroPhase: bit 0 of each row lands on the encoded X, with no other offset.
    // Explicit virtual normalisation and truncation in native 5/6/5 channels.
    // alpha is used as it is, as the host GPU's blend does, so a fill with a wider value gives the same on both.
    static uint32_t virtualA4Blend(uint32_t destination, uint32_t source, uint32_t alpha) {
        return blendChannels(destination, source, alpha, alpha, alpha);
    }
    // The same for an alpha per channel, as 484 holds it: 4 bits each, red in 16-19, green 8-11, blue 0-3
    // (2009c1a0 scales each 8 bit channel of TwGfxBlendBlt's alpha by 15 / 255, rounding down).
    static uint32_t virtualBlend(uint32_t destination, uint32_t source, uint32_t alphas) {
        return blendChannels(destination, source, alphas & 15, (alphas >> 8) & 15, (alphas >> 16) & 15);
    }
    static uint32_t blendChannels(uint32_t destination, uint32_t source, uint32_t blue, uint32_t green, uint32_t red) {
        uint32_t result = 0;
        for (unsigned shift : {0u, 5u, 11u}) {
            const uint32_t mask = shift == 5 ? 63 : 31;
            const uint32_t alpha = shift == 0 ? blue : shift == 5 ? green : red;
            const uint32_t d = (destination >> shift) & mask, s = (source >> shift) & mask;
            result |= ((d * (15 - alpha) + s * alpha) / 15) << shift;
        }
        return result;
    }
    // Source 2 of the constant blend. Its origin follows the destination's clipping, as A4's does. The ROM sends
    // 420/421 as the rectangle's size and source 1 (46b/46c) as source 2's surface; other values are refused.
    Imx1BootstrapAccess blendSource(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                    const Imx1GraphicsMemory& memory, uint32_t wh, Fill& fill) const {
        using A = Imx1BootstrapAccess;
        const uint32_t pitch = values[0x419], width = wh >> 16, height = wh & 0xffff;
        const uint32_t sx = values[0x416] >> 16, sy = values[0x416] & 0xffff;
        if (values[0x420] != width || values[0x421] != height || values[0x46b] != values[0x418] || values[0x46c] != pitch)
            return refuse("blend-words", values[0x416]);
        if (!pitch || pitch > 8192 || sx + width > pitch || sy + height > 8191) return refuse("blend-geometry", values[0x416]);
        const uint64_t source = uint64_t(values[0x418]) + (uint64_t(sy) * pitch + sx) * 2;
        const uint64_t sourceLength = (uint64_t(height - 1) * pitch + width) * 2;
        if (source > 0xffffffffu || (source & 1) || !memory.contains(configuration, eim, uint32_t(source), sourceLength))
            return A::sequence;
        fill.a4 = true;
        fill.colour = values[0x484];
        fill.sourcePitch = pitch * 2;
        if (!fill.width || !fill.height) return A::ok;
        fill.sourceBase = uint32_t(source + uint64_t(fill.sourceY) * fill.sourcePitch + fill.sourceX * 2);
        // Reading what the blend writes needs an order the driver never relies on. Refused.
        const Area from{source, uint64_t(pitch) * 2, uint64_t(width) * 2, height};
        const Area to{fill.base, fill.pitch, uint64_t(fill.width) * 2, fill.height};
        return from.overlaps(to) ? refuse("blend-overlap", values[0x416]) : A::ok;
    }
    // TwGfxMaskBlt (200aaff8, from 2009aae4): a copy from source 1 (46b, 46c, 464 as x << 16 | y) to the destination
    // rectangle 465, 466 through a 1bpp mask sent as host words, in bands of rows the ring holds, each its own batch.
    // The producer turns the TwGfx mask's bits over (mvn, 200aa97c) and the ROP4 is ccaa.
    // ASSUMPTION "mask blt ROP4 as Windows MaskBlt": a mask bit of 1 takes DP_MIX bits 16-23 (aa, the destination
    // stays) and 0 bits 0-7 (cc, the source), so a TwGfx mask bit of 1 draws the source. The bits are in
    // virtualPackedMonoMsbFirst order, as the TwGfx mask holds them: the producer copies aligned rows as they are and
    // shifts the others big-endian (byte swaps around its shifts, 200aaa90 on). ASSUMPTION "mask byte order": with GMC
    // bit 15 clear the chip reads the mask bytes MSB first.
    template <class Take>
    Imx1BootstrapAccess maskBlit(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                 const Imx1GraphicsMemory& memory, uint32_t count, Take& take, const uint32_t& left,
                                 std::vector<Fill>& fills) {
        using A = Imx1BootstrapAccess;
        if (!fills.empty() || !known[0x464] || !known[0x465] || !known[0x466]) return refuse("mask-batch", count);
        const uint32_t wh = values[0x466], width = wh >> 16, height = wh & 0xffff;
        if (!width || !height || count != (uint64_t(width) * height + 31) / 32) return refuse("mask-packet", count);
        if (count > left) return A::sequence;
        if (count != left || !known[0x48f] || values[0x48f] != 0xffffffff) return A::sideEffect;
        Fill fill{};
        const auto status = rectangle(configuration, eim, memory, values[0x465], wh, fill, false, true, false, true, false, false, true);
        if (status != A::ok) return status;
        const uint32_t sx = values[0x464] >> 16, sy = values[0x464] & 0xffff, pitch = values[0x46c];
        if (!pitch || pitch > 8192 || sx + width > pitch || sx + width > 8191 || sy + height > 8191)
            return refuse("mask-geometry", values[0x464]);
        const uint64_t address = uint64_t(values[0x46b]) + (uint64_t(sy) * pitch + sx) * 2;
        const uint64_t length = (uint64_t(height - 1) * pitch + width) * 2;
        if (address > 0xffffffffu || (address & 1) || !memory.contains(configuration, eim, uint32_t(address), length))
            return A::sequence;
        fill.plain = true;
        fill.sourcePitch = pitch * 2;
        fill.sourceBase = uint32_t(address + uint64_t(fill.sourceY) * fill.sourcePitch + fill.sourceX * 2);
        fill.paint = fill.colour;
        fill.colour = 0;
        if (Area{fill.sourceBase, fill.sourcePitch, uint64_t(fill.width) * 2, fill.height}.overlaps(
                Area{fill.base, fill.pitch, uint64_t(fill.width) * 2, fill.height})) return refuse("mask-overlap", values[0x464]);
        fill.pixels.reserve(size_t(fill.width) * fill.height);
        for (uint32_t word = 0; word < count; ++word) {
            uint32_t bits;
            if (!take(bits)) return A::sequence;
            for (uint32_t sample = 0; sample < 32; ++sample) {
                const uint64_t index = uint64_t(word) * 32 + sample;
                if (index >= uint64_t(width) * height) break;
                const uint32_t y = uint32_t(index / width), x = uint32_t(index % width);
                if (y >= fill.sourceY && y - fill.sourceY < fill.height && x >= fill.sourceX && x - fill.sourceX < fill.width)
                    fill.pixels.push_back(virtualPackedMonoBit(bits, sample) ? 0 : 1);
            }
        }
        ticks += uint64_t(fill.width) * fill.height;
        fills.push_back(std::move(fill));
        return A::ok;
    }
    // The 8x8 mono brush the brush upload (200aedd0) put at 423: a row in the low byte of each of 8 words
    // (200af0d0-200af1fc). The newest queued upload to it, else memory, as the chip finds it once the queued
    // batches are done. False if a queued fill other than an upload writes there, or 41d isn't 0.
    // Read at decode, not when the batch runs, so a CPU write to the brush in between would be missed; the pattern
    // setter (2009c540) only writes it through the upload.
    bool brushPattern(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim, Imx1GraphicsMemory& memory,
                      uint8_t* pattern) const {
        // The pattern setter (2009c540) passes no origin, so the upload always writes 41d 0 (200aef18-200aef4c).
        const uint32_t base = values[0x423];
        if (values[0x41d] || (base & 3)) return false;
        for (auto batch = batches.rbegin(); batch != batches.rend(); ++batch)
            for (auto fill = batch->fills.rbegin(); fill != batch->fills.rend(); ++fill) {
                if (!fill->width || !fill->height || fill->base >= base + 32 ||
                    uint64_t(fill->base) + uint64_t(fill->height - 1) * fill->pitch + fill->width * 2 <= base) continue;
                if (fill->base != base || fill->height != 1 || fill->width != 16 || fill->pixels.size() != 16 ||
                    fill->keyed || fill->plain || fill->a4 || fill->invert) return false;
                for (unsigned row = 0; row < 8; ++row) pattern[row] = uint8_t(fill->pixels[row * 2]);
                return true;
            }
        for (unsigned row = 0; row < 8; ++row) {
            uint32_t word = 0;
            if (memory.accessGpu(configuration, eim, base + row * 4, 4, false, word) != Imx1BootstrapAccess::ok) return false;
            pattern[row] = uint8_t(word);
        }
        return true;
    }
    // A fill's pixels from the 8x8 mono brush: set bits take 41f, clear ones 41e (brush type 0, foreground and
    // background).
    // ASSUMPTION "pattern anchored at the surface origin": pixel x, y of the destination surface takes row y & 7 and
    // column x & 7, as Palm OS lines up patterns on the screen, with 41d 0.
    // ASSUMPTION "brush rows MSB first": column 0 is bit 7 of the row, as Palm OS patterns are and as
    // virtualPackedMonoMsbFirst.
    void patternPixels(const uint8_t* pattern, uint32_t xy, Fill& fill) const {
        const uint32_t left = (xy >> 16) + fill.sourceX, top = (xy & 0xffff) + fill.sourceY;
        fill.pixels.resize(size_t(fill.width) * fill.height);
        for (uint32_t y = 0; y < fill.height; ++y)
            for (uint32_t x = 0; x < fill.width; ++x)
                fill.pixels[size_t(y) * fill.width + x] = uint16_t(values[((pattern[(top + y) & 7] >> (7 - ((left + x) & 7))) & 1) ?
                                                                         0x41f : 0x41e]);
    }
    // A fill with brush type 1 (8x8 mono, foreground and leave alone): set bits take 41f and clear ones leave the
    // destination, as solid fills of each row's runs of set bits. Rows and columns line up as patternPixels.
    // ASSUMPTION "brush type 1 transparent": the Radeon's BRUSH_8X8_MONO_FG_LA. The ROM sends it for erase (with the
    // pattern inverted), mask and overlay, each of which draws one colour and leaves the rest.
    void transparentPattern(const uint8_t* pattern, uint32_t xy, Fill& fill) const {
        // One fill for the rectangle: the pattern's rows in sourceBase and sourcePitch, the pattern origin in
        // sourceX and sourceY, painted on a fill that is no copy marking it (patternFill).
        fill.sourceBase = pattern[0] | pattern[1] << 8 | pattern[2] << 16 | uint32_t(pattern[3]) << 24;
        fill.sourcePitch = pattern[4] | pattern[5] << 8 | pattern[6] << 16 | uint32_t(pattern[7]) << 24;
        fill.sourceX += xy >> 16;
        fill.sourceY += xy & 0xffff;
        fill.colour = values[0x41f];
        fill.painted = true;
    }
    // A brush type 1 fill (transparentPattern). Saved states that predate it never carry painted without a copy.
    static bool patternFill(const Fill& fill) {
        return fill.painted && !fill.plain && !fill.keyed && !fill.a4 && !fill.doubled && !fill.invert && !fill.keyEqual;
    }
    // Draws a pattern fill: colour where a pattern bit is set, the destination left where clear, row (y + sourceY) & 7
    // and column (x + sourceX) & 7 of the pattern, bit 7 first. Rows in order, each pixel one write.
    static Imx1BootstrapAccess completePatternFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                                   Imx1GraphicsMemory& memory, const Fill& fill) {
        using A = Imx1BootstrapAccess;
        uint8_t rows[8];
        for (unsigned i = 0; i < 8; ++i) rows[i] = uint8_t((i < 4 ? fill.sourceBase : fill.sourcePitch) >> ((i & 3) * 8));
        const auto set = [&](uint32_t x, uint32_t y) {
            return (rows[(fill.sourceY + y) & 7] >> (7 - ((fill.sourceX + x) & 7))) & 1;
        };
        unsigned bank = 0;
        uint32_t offset = 0;
        uint8_t* destination = (!directFills || ((fill.base | fill.pitch) & 1)) ? nullptr :
            memory.gpuSpan(configuration, eim, fill.base, uint64_t(fill.height - 1) * fill.pitch + fill.width * 2, bank, offset);
        uint64_t writes = 0;
        uint32_t first = UINT32_MAX, end = 0;
        for (uint32_t y = 0; y < fill.height; ++y)
            for (uint32_t x = 0; x < fill.width; ++x) {
                if (!set(x, y)) continue;
                if (destination) {
                    uint8_t* out = destination + y * fill.pitch + x * 2;
                    out[0] = uint8_t(fill.colour);
                    out[1] = uint8_t(fill.colour >> 8);
                    first = std::min(first, offset + y * fill.pitch + x * 2);
                    end = std::max(end, offset + y * fill.pitch + x * 2 + 2);
                    ++writes;
                    continue;
                }
                uint32_t colour = fill.colour;
                const auto status = memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x * 2, 2, true, colour);
                if (status != A::ok) return status;
            }
        if (destination) {
            if (writes) memory.noteWrites(bank, first, end, writes);
            ++directFillCount;
        }
        return A::ok;
    }
    Imx1BootstrapAccess a4Source(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                               const Imx1GraphicsMemory& memory, uint32_t xy,
                               uint32_t width, uint32_t height, Fill& fill) const {
        using A = Imx1BootstrapAccess;
        // 1:1 rectangle extents. 416 is source 2's origin, x << 16 | y, as the constant blend sends it (the same
        // routine, 200a9998-200a99c4 here).
        // ASSUMPTION "A4 source origin per packet": the routine splits a mask taller than the ring holds into bands
        // and sends the same 416 with each; each packet reads source 2 from 416. Only a mask of more than about 270
        // rows at full width splits.
        const uint32_t pitch = values[0x419], destinationPitch = values[0x402];
        const uint32_t sx = values[0x416] >> 16, sy = values[0x416] & 0xffff;
        if (values[0x420] != width || values[0x421] != height ||
            !pitch || pitch > 8192 || sx + width > pitch || width > 8191 || height > 8191 || sy + height > 8191 ||
            values[0x46b] != values[0x418] || values[0x46c] != pitch) return A::sideEffect;
        const uint64_t source = uint64_t(values[0x418]) + (uint64_t(sy) * pitch + sx) * 2;
        const uint64_t sourceLength = (uint64_t(height - 1) * pitch + width) * 2;
        const uint64_t destination = uint64_t(values[0x401]) +
            (uint64_t(xy >> 16) * destinationPitch + (xy & 0xffff)) * 2;
        const uint64_t destinationLength = (uint64_t(height - 1) * destinationPitch + width) * 2;
        if (source > 0xffffffffu || (source & 1) || destination > 0xffffffffu || (destination & 1) ||
            !memory.contains(configuration, eim, uint32_t(source), sourceLength) ||
            !memory.contains(configuration, eim, uint32_t(destination), destinationLength)) return A::sequence;
        if (source < destination + destinationLength && destination < source + sourceLength) return A::sideEffect;
        fill.a4 = true;
        fill.sourcePitch = pitch * 2;
        if (fill.width && fill.height)
            fill.sourceBase = uint32_t(source + uint64_t(fill.sourceY) * fill.sourcePitch + fill.sourceX * 2);
        return A::ok;
    }
    Imx1BootstrapAccess rectangle(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                   const Imx1GraphicsMemory& memory, uint32_t xy, uint32_t wh, Fill& fill, bool host, bool copy = false, bool a4 = false, bool plain = false, bool mono = false, bool blend = false, bool mask = false) const {
        using A = Imx1BootstrapAccess;
        for (size_t i = 0; i < rectangleKnown.count[a4 || blend]; ++i)
            if (!known[rectangleKnown.list[a4 || blend][i]]) return A::sequence;
        const auto gmc = values[0x41b];
        // Host SRCCOPY is limited to the observed native RGB565 control words.
        // ASSUMPTION "host upload takes its source type from 41b": the ROM sends RGB565 rows with 4b1 source
        // type 0 left by the stretch restore (200b0b48 on), so 4b1 may hold type 3 or 0 here.
        // ASSUMPTION "host upload ignores the brush": after a pattern fill the bitmap routine (ROP cc, no pattern term)
        // leaves the 8x8 brush set up: GMC brush type 0 or 1 (bits 4-7), 4b1 bit 30 clear and its brush type
        // (bits 8-12) the same (seen after WinPaintRectangle with the gray pattern, 4b1 00030004).
        const uint32_t hostBrush = values[0x4b1], brushType = (gmc >> 4) & 15;
        const bool solidBrush = gmc == 0x5798b4df && (hostBrush == 0x40030d04 || hostBrush == 0x40000d04);
        const bool patternBrush = brushType <= 1 && gmc == (0x5798b40fu | brushType << 4) &&
            (hostBrush & ~0x1f00u) == 0x00030004 && ((hostBrush >> 8) & 31) == brushType;
        const bool patternBrush0 = brushType <= 1 && gmc == (0x5798b40fu | brushType << 4) &&
            (hostBrush & ~0x1f00u) == 0x00000004 && ((hostBrush >> 8) & 31) == brushType;
        if (host && !a4 && !mono && (!(solidBrush || patternBrush || patternBrush0) || values[0x4b2] != 0x00cc0b00 ||
                     values[0x472] != 0x3f))
            return refuse("host-upload-state", values[0x4b1]);
        // Admitted GMC and shadow words are those of the 9 November 2026 empty-card run.
        // The producer changes its datatype shadow without emitting it, so that field is not compared.
        if (mono && (gmc != 0x579804df || values[0x4b2] != 0x00cc0b00 ||
                     (values[0x4b1] & ~0x00070000u) != 0x40000d04 || values[0x472] != 0x3f)) return A::sideEffect;
        // A keyed copy keeps the ROP that was set: cc, or f0 with the solid brush (200aa2e4-200aa2f4).
        // A copy whose ROP has no pattern term (cc, 99, 33) may also find the 8x8 brush left by a pattern fill: GMC brush
        // type 0 or 1 and 4b1's brush type (bits 8-12) the same, bit 30 either way. Counted as the solid brush here.
        const bool ropNoBrush = ((gmc >> 21) & 15) == ((gmc >> 17) & 15);
        const uint32_t copyGmc = copy && ropNoBrush ? solidBrushGmc(gmc) : gmc;
        const uint32_t copyMix = copyGmc != gmc && ((values[0x4b1] >> 8) & 31) == ((gmc >> 4) & 15) ?
            (values[0x4b1] & ~0x40001f00u) | 0x40000d00u : values[0x4b1];
        const bool keyedPaint = copy && !plain && gmc == 0x45e0b4df && values[0x4b2] == 0x00f00a00;
        if (copy && !plain && copyGmc != 0x4598b4df && !keyedPaint) return refuse("keyed-copy-41b", gmc);
        // A plain copy takes any ROP3. The ROP setter (200af9e4) writes only GMC bits 17-24 and DP_MIX 16-23 (and
        // 0-7 with bit 25 for a ROP4), both sent; the copy helper then leaves DP_MIX's ROP as it is (200a9d1c, shadow
        // only). The bitmap routine sets 99 for winInvert and 33 for winPaintInverse (2008a744-2008a77c).
        // TwGfxMaskBlt's ROP4 is ccaa (2009aaa0): GMC 555434df, DP_MIX 0eaa0acc after its producer (200ab02c-200ab0ac).
        // GMC bit 15 is clear: 200afa74 clears it before the producer (2009aac4) and sets it again after (2009aaf0).
        const uint32_t copyRop = (gmc >> 17) & 255;
        if (copy && plain && (mask ? gmc != 0x555434df : (copyGmc & ~0x01fe0000u) != 0x5400b4dfu))
            return refuse(mask ? "mask-blt-41b" : "plain-copy-41b", gmc);
        if (copy && !keyedPaint && values[0x4b2] != (mask ? 0x0eaa0accu : plain ? 0x00000a00u | copyRop << 16 : 0x00cc0a00u))
            return mask ? refuse("mask-blt-mix", values[0x4b2]) : A::sideEffect;
        // A copy may also find 4b1 with source type 0, left by the stretch restore as for the host upload above
        // (seen keyed, in Date Book's Delete Event dialog). The copy GMCs checked above carry source type 3.
        if (copy && (
                     (copyMix != 0x40030d04 && copyMix != 0x40000d04) || values[0x472] != 0x3f ||
                     values[0x471] != 0x1fff1fff)) return A::sideEffect;
        if (plain && (values[0x4b3] != 0xffffffff || values[0x41d] ||
                      values[0x41e] || values[0x30f] != 0x20)) return A::sideEffect;
        // Only native solid PATCOPY in RGB565, without transforms or blending.
        // Solid brush with ROP3 f0 (pattern) or 5a (destination xor pattern), the two the fill routine's
        // caller sets with a solid colour (2008a97c, 2008a0c8).
        const uint32_t rop = (gmc >> 17) & 255;
        // The constant blend's state as 200a94cc-200a95b0 sets it after ROP cc (2009c5cc): the A4 compositor's GMC, MIX
        // and datatypes, with E2 488 bit 19 (alpha from the mask) clear. 484 is any global alpha.
        if (blend && (gmc != 0xd798d4df || values[0x4b2] != 0x01cc1300 || values[0x4b1] != 0x40057d04 ||
            values[0x472] != 0x3f || values[0x471] != 0x1fff1fff || values[0x488] != 4 || !known[0x48f] ||
            values[0x48f] != 0xffffffff || values[0x4b3] != 0xffffffff || values[0x41d] || values[0x30f] != 0x20 ||
            (values[0x484] & ~0x000f0f0fu))) return refuse("blend-state", gmc);
        // Brush 13 is the solid colour, 0 and 1 the 8x8 mono pattern (brushPattern); 4b1 bits 8-11 name the same type.
        // The pattern fill (2008a154) clears GMC bit 15 and 4b1 bit 30 through 200afa74 first (2008a170), so
        // those two bits are set for the solid brush and clear for the pattern.
        const uint32_t brush = (gmc >> 4) & 15;
        const bool msbOrder = brush == 0 || brush == 1;
        if (!host && !copy && !blend && ((brush != 13 && brush != 0 && brush != 1) || ((gmc >> 8) & 15) != 4 ||
            (rop != 0xf0 && rop != 0x5a) || !(gmc & (1u << 28)) ||
            !(gmc & (1u << 30)) || bool(gmc & (1u << 15)) == msbOrder || (gmc & 0x80000000u) || values[0x488] != 4 ||
            (gmc & (1u << 16)) || !(gmc & 2) || values[0x4a1] || values[0x4a0])) return A::sideEffect;
        if (values[0x488] != (a4 ? 0x00080004u : 4u) || values[0x4a1] || values[0x4a0]) return A::sideEffect;
        // The A4 producer never sends 490 or 491. The policy composes source2 through the mask and reads neither.
        // With 488 bit 19 the mask is the alpha and 484 isn't read: MaskBlendBlt (2009af14) never sets 484, so it
        // holds whatever the last BlendBlt (2009c1a0) left there.
        if (a4 && (gmc != 0xd798d4df || values[0x4b2] != 0x01cc1300 ||
            values[0x4b1] != 0x40057d04 || values[0x472] != 0x3f || values[0x471] != 0x1fff1fff ||
            !known[0x48f] || values[0x48f] != 0xffffffff ||
            values[0x4b3] != 0xffffffff || values[0x41d] || values[0x30f] != 0x20)) return A::sideEffect;
        const auto datatype = values[0x4b1], mix = values[0x4b2], direction = values[0x472];
        if (!host && !copy && !blend && ((datatype & 15) != 4 || ((datatype >> 8) & 15) != brush ||
            bool(datatype & (1u << 30)) == msbOrder ||
            (datatype & ~0x4007ff0fu) || ((mix >> 16) & 255) != rop || (mix & ~0x00ff3f00u) ||
            (direction & 3) != 3 || (direction & ~0x3fu))) return A::sideEffect;
        for (auto reg : {0x42e,0x42f,0x430,0x431,0x432,0x433}) if (values[reg]) return A::sideEffect;
        if ((values[0x46f] | values[0x470]) & ~0x1fff1fffu) return A::sideEffect;
        const uint32_t x = host ? xy & 0xffff : xy >> 16, y = host ? xy >> 16 : xy & 0xffff;
        const uint32_t width = host ? wh & 0xffff : wh >> 16, height = host ? wh >> 16 : wh & 0xffff;
        const uint32_t pitch = values[0x402];
        // With the scissor on (GMC bit 3) the bounds apply to what is left after it: the software stretch's
        // runs (200b0644 from 200b0c10) may reach past a small surface, as TwGfxStretchBlt2 allows.
        if (!width || !height || !pitch || pitch > 8192 || x + width > 8192 || y + height > 8192 ||
            (!(gmc & 8) && (x + width > pitch ||
                            !configuration.engineState().clipContains(x + width - 1, y + height - 1)))) return A::sideEffect;
        uint32_t left = x, top = y, right = x + width, bottom = y + height;
        if (gmc & 8) {
            left = std::max(left, values[0x46f] & 0x1fff);
            top = std::max(top, (values[0x46f] >> 16) & 0x1fff);
            // ASSUMPTION "scissor far edge not included": 470 holds the first column and row not drawn.
            // The driver writes its clip rectangle's right and bottom there as they are (200af614-200af63c),
            // the surface's width and height for a whole surface (200af5b4-200af5dc), and sends a 16 bit
            // upload of odd width one pixel wider for the scissor to trim (200abde4).
            right = std::min(right, values[0x470] & 0x1fff);
            bottom = std::min(bottom, (values[0x470] >> 16) & 0x1fff);
        }
        if ((gmc & 8) && left < right && top < bottom &&
            (right > pitch || !configuration.engineState().clipContains(right - 1, bottom - 1))) return A::sideEffect;
        fill.sourceX = left - x;
        fill.sourceY = top - y;
        fill.colour = values[0x41f] & 0xffff;
        fill.pitch = pitch * 2;
        if (left >= right || top >= bottom) return A::ok;
        const uint64_t address = uint64_t(values[0x401]) + uint64_t(top) * fill.pitch + left * 2;
        if (address > 0xffffffffu || (address & 1)) return A::sideEffect;
        fill.base = uint32_t(address);
        fill.width = right - left;
        fill.height = bottom - top;
        return memory.contains(configuration,eim,fill.base,
            uint64_t(fill.height - 1) * fill.pitch + fill.width * 2) ? A::ok : A::sequence;
    }
    // One segment of the line packet, as runs of pixels in fills (rows for an x-major line, columns for a
    // y-major one), drawn like a solid fill: same state, scissor and bounds.
    // ASSUMPTION "line ends drawn": both ends are drawn. The driver repeats the end point after each segment
    // (200aff74-200aff98), which only makes sense if the chip leaves out a segment's last pixel and draws a
    // zero length one as one pixel.
    // A pixel is the one nearest the line across the major axis. Where the line passes exactly half way
    // between two (a Bresenham tie) a line going down (y increasing) keeps the minor coordinate it had and one
    // going up takes the next one.
    // ASSUMPTION "line ties as the Radeon two-point line": the chip's 2D engine is the ATI one the Radeon has (the
    // W100 register map), and the X Radeon driver sets the zero-line bias to octants 5 to 8 (y increasing) so
    // software lines match its hardware lines (radeon_accelfuncs.c, miSetZeroLineBias). Neither TwGfx nor the
    // ROM says; the ROM's clipper (200afba8) rounds its intersections toward zero with no tie care.
    // Only ROP f0 is drawn: with 5a the end pixel's two draws would matter.
    Imx1BootstrapAccess line(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                             const Imx1GraphicsMemory& memory, uint32_t start, uint32_t end, std::vector<Fill>& fills) {
        using A = Imx1BootstrapAccess;
        if (((values[0x41b] >> 17) & 255) != 0xf0) return refuse("line-rop", (values[0x41b] >> 17) & 255);
        if (((values[0x41b] >> 4) & 15) != 13) return refuse("pattern-brush", (values[0x41b] >> 4) & 15);
        const int32_t x0 = start & 0xffff, y0 = start >> 16, x1 = end & 0xffff, y1 = end >> 16;
        if (x0 > 8191 || y0 > 8191 || x1 > 8191 || y1 > 8191) return refuse("line-points", end);
        const int32_t dx = x1 - x0, dy = y1 - y0;
        const bool xMajor = std::abs(dx) >= std::abs(dy);
        const int64_t major = xMajor ? std::abs(dx) : std::abs(dy), minor = xMajor ? std::abs(dy) : std::abs(dx);
        const int32_t majorStep = (xMajor ? dx : dy) < 0 ? -1 : 1, minorStep = (xMajor ? dy : dx) < 0 ? -1 : 1;
        // The bias takes a tie down to the lower offset: (2 i minor + major) is a multiple of 2 major only there.
        const int64_t bias = dy > 0 ? 1 : 0;
        // Runs of pixels that share the minor coordinate, in drawing order.
        int64_t runStart = 0;
        for (int64_t i = 0; i <= major; ++i) {
            const int64_t offset = major ? (2 * i * minor + major - bias) / (2 * major) : 0;
            const int64_t next = i < major ? (2 * (i + 1) * minor + major - bias) / (2 * major) : -1;
            if (next == offset) continue;
            // Pixels runStart to i of the major axis at this minor offset.
            const int64_t first = runStart, count = i - runStart + 1;
            runStart = i + 1;
            int64_t along = (xMajor ? x0 : y0) + majorStep * first;
            if (majorStep < 0) along -= count - 1;
            const int64_t across = (xMajor ? y0 : x0) + minorStep * offset;
            const uint32_t x = uint32_t(xMajor ? along : across), y = uint32_t(xMajor ? across : along);
            const uint32_t width = xMajor ? uint32_t(count) : 1, height = xMajor ? 1 : uint32_t(count);
            Fill fill{};
            const auto status = rectangle(configuration, eim, memory, x << 16 | y, width << 16 | height, fill, false);
            if (status != A::ok) return status;
            ticks += uint64_t(fill.width) * fill.height;
            fills.push_back(std::move(fill));
        }
        return A::ok;
    }
    Imx1BootstrapAccess refuse(const char* what, uint32_t value) const {
        refused = {what, value};
        touched = true;
        return Imx1BootstrapAccess::sideEffect;
    }
    // TwGfxTransformBlt with a rotation or mirror (200aa564, from 2009b538): the copy state with DP_CNTL (472) giving
    // the directions, then 464 (source x << 16 | y on 46b/46c), 465 (the destination pixel the first source pixel
    // goes to) and 466 (destination width << 16 | height), whose write starts it. The source is read a row at a
    // time from its top left (472 bits 2, 3 and 5 set). Bit 4 set steps the destination along x for each source
    // pixel and along y for each source row, clear the other way round; bits 0 and 1 set step x and y up, clear
    // down. The ROM sends 2e, 3c, 2d, 3e, 3d, 2f and 2c (200aa6d8-200aa720); with 3f it is a plain copy.
    // The scissor drops destination pixels as it does for a copy.
    // ASSUMPTION "transform from DP_CNTL": the bit meanings are the W100's DP_CNTL (dst/src x and y direction,
    // dst/src major x). The ROM's corner and size for each case match them and TwGfx.h's table of results.
    Imx1BootstrapAccess transformBlit(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                      const Imx1GraphicsMemory& memory, Fill& fill) const {
        using A = Imx1BootstrapAccess;
        for (auto reg : {0x4a1,0x41b,0x472,0x4b2,0x4b1,0x46f,0x470,0x401,0x402,0x46b,0x46c,0x488,0x471,0x4a0,0x48f,
                         0x4b3,0x41d,0x41e,0x30f,0x464,0x465,0x466,0x42e,0x42f,0x430,0x431,0x432,0x433})
            if (!known[reg]) return A::sequence;
        // 200aa744-200aa7ac: GMC (x & ~8e007000) | 54003000, DP_MIX (x & ~c1000700) | 80000200 after ROP cc
        // (2009c5cc), source datatype 3. The rest as the plain copy has it. Only the GMC the copy state leaves
        // (5598b4df) is taken; 4b1's source 2 type (bits 12-14) is unused by a copy.
        const uint32_t gmc = values[0x41b], mix = values[0x4b2], control = values[0x472];
        if (gmc != 0x5598b4df) return refuse("transform-state", gmc);
        if ((mix & 0xc1ff0700u) != 0x80cc0200u || (values[0x4b1] & ~0x7000u) != 0x40030d04 ||
            values[0x488] != 4 || values[0x471] != 0x1fff1fff || values[0x48f] != 0xffffffff ||
            values[0x4b3] != 0xffffffff || values[0x41d] ||
            values[0x41e] || values[0x30f] != 0x20 || values[0x4a0] || values[0x4a1] ||
            (control != 0x2e && control != 0x3c && control != 0x2d && control != 0x3e && control != 0x3d &&
             control != 0x2f && control != 0x2c && control != 0x3f)) return refuse("transform-state", control);
        for (auto reg : {0x42e,0x42f,0x430,0x431,0x432,0x433}) if (values[reg]) return refuse("transform-state", reg);
        if ((values[0x46f] | values[0x470]) & ~0x1fff1fffu) return refuse("transform-state", 0x46f);
        const bool majorX = control & 0x10, right = control & 1, down = control & 2;
        const uint32_t sx = values[0x464] >> 16, sy = values[0x464] & 0xffff;
        const uint32_t x0 = values[0x465] >> 16, y0 = values[0x465] & 0xffff;
        const uint32_t width = values[0x466] >> 16, height = values[0x466] & 0xffff;
        const uint32_t sourceWidth = majorX ? width : height, sourceHeight = majorX ? height : width;
        const uint32_t pitch = values[0x402], sourcePitch = values[0x46c];
        // The destination rectangle the start corner and directions cover. TwGfxTransformBlt (2009b2f0) checks
        // only the source rectangle against its surface, and 200aa564 only that the destination meets the clip
        // rectangle (200a9c00), so the destination may reach past the surface and the scissor trims it, as for
        // the plain copy: the surface bounds apply to what is left.
        const uint32_t x = right ? x0 : x0 - (width - 1), y = down ? y0 : y0 - (height - 1);
        if (!width || !height || x0 > 8191 || y0 > 8191 || (!right && x0 < width - 1) || (!down && y0 < height - 1) ||
            !pitch || pitch > 8192 || x + width > 8192 || y + height > 8192 ||
            !sourcePitch || sourcePitch > 8192 || sx + sourceWidth > sourcePitch || sy + sourceHeight > 8191)
            return refuse("transform-geometry", values[0x466]);
        // GMC 5598b4df has the scissor on (bit 3).
        const uint32_t left = std::max(x, values[0x46f] & 0x1fff), top = std::max(y, (values[0x46f] >> 16) & 0x1fff);
        const uint32_t end = std::min(x + width, values[0x470] & 0x1fff);
        const uint32_t bottom = std::min(y + height, (values[0x470] >> 16) & 0x1fff);
        if (left < end && top < bottom && (end > pitch || !configuration.engineState().clipContains(end - 1, bottom - 1)))
            return refuse("transform-geometry", values[0x466]);
        const uint64_t source = uint64_t(values[0x46b]) + (uint64_t(sy) * sourcePitch + sx) * 2;
        const uint64_t sourceLength = (uint64_t(sourceHeight - 1) * sourcePitch + sourceWidth) * 2;
        if (source > 0xffffffffu || (source & 1) || !memory.contains(configuration, eim, uint32_t(source), sourceLength)) return A::sequence;
        fill.pitch = pitch * 2;
        fill.plain = fill.keyEqual = true;
        if (left >= end || top >= bottom) return A::ok;
        const uint64_t address = uint64_t(values[0x401]) + uint64_t(top) * fill.pitch + left * 2;
        if (address > 0xffffffffu || (address & 1)) return refuse("transform-geometry", values[0x465]);
        fill.base = uint32_t(address);
        fill.width = end - left;
        fill.height = bottom - top;
        if (!memory.contains(configuration, eim, fill.base, uint64_t(fill.height - 1) * fill.pitch + fill.width * 2)) return A::sequence;
        // Source column i and row j of the destination pixel at (left, top), and how they move for each
        // destination column and row.
        const int64_t dx = right ? 1 : -1, dy = down ? 1 : -1;
        const int64_t u = (int64_t(left) - x0) * dx, v = (int64_t(top) - y0) * dy;
        const int64_t i = majorX ? u : v, j = majorX ? v : u;
        const int64_t row = int64_t(sourcePitch) * 2;
        fill.sourceBase = uint32_t(int64_t(source) + j * row + i * 2);
        fill.colour = uint32_t(int32_t(majorX ? dx * 2 : dx * row));
        fill.sourcePitch = uint32_t(int32_t(majorX ? dy * row : dy * 2));
        // Reading what the blit writes needs an order the driver never relies on. Refused.
        const Area from{source, uint64_t(sourcePitch) * 2, uint64_t(sourceWidth) * 2, sourceHeight};
        const Area to{fill.base, fill.pitch, uint64_t(fill.width) * 2, fill.height};
        return from.overlaps(to) ? refuse("transform-overlap", values[0x465]) : A::ok;
    }
    // The chip's stretch blit as FUN_200b0644 sends it (220 at 200b0b14): source surface 46b/46c from
    // 464 in quarter pixels, destination 401/402 at 465, output size in 466, 8.8 ratios in 412 (x low, y high,
    // source pixels per destination pixel, the ROM keeps them in 10 to 1ff hex), with 416 to 422 repeating them
    // (200b0998-200b0acc). It writes destination memory like a copy.
    // Destination column i of the unclipped rectangle reads source column i * ratio >> 8 from the origin, and the
    // same for rows: at ratio 80 hex each source pixel twice, which the bitmap routine's half density bitmaps
    // (2008a72c) and its keyed modes must have.
    // ASSUMPTION "stretch steps from the origin": the step starts at 464 with no half pixel offset; 464 carries
    // the start phase in quarter pixels and the ROM only sends whole pixels (464 & 30003 is always 0).
    // Smooth (488 bit 0 clear, twGfxStretchSmooth) filters through source 2, one row down (416).
    // ASSUMPTION "smooth stretch bilinear": the chip's taps are not known (485 is never written); it is drawn as
    // the plane stretch filters, per 5/6/5 channel (completeSmoothFill). Also with a stale GMC without bit 31
    // (dp_op), as Street Hoops sends after the copy helper's 5598b4df: Thruster's stretches with that GMC stretch,
    // so bit 31 doesn't gate the 488 op either (assumed). Not with the keyed stale GMC, never seen.
    // ASSUMPTION "stale compare in the stretch": a stale GMC with bit 28 (compare disable) clear, 4598b4df as the
    // keyed copy leaves it, runs the stretch keyed with the last keyed copy packet's control and source key
    // (Thruster). Without one seen it stays refused.
    Imx1BootstrapAccess stretchBlit(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                    const Imx1GraphicsMemory& memory, Fill& fill) const {
        using A = Imx1BootstrapAccess;
        for (auto reg : {0x4a1,0x41b,0x472,0x4b2,0x4b1,0x46f,0x470,0x401,0x402,0x46b,0x46c,0x488,0x471,0x4a0,0x48f,
                         0x416,0x418,0x419,0x410,0x411,0x412,0x420,0x421,0x422,0x464,0x465,0x466,
                         0x42e,0x42f,0x430,0x431,0x432,0x433}) if (!known[reg]) return A::sequence;
        // The state words 200b0830-200b08dc leave: ROP cc, colour sources, scissor on, left to right and down.
        // The ROM sets GMC to (GMC & ~8e007000) | d4003000 in its shadow but sends it only when another word in
        // the same group changed, so the chip may hold the GMC of the operation before. Its source and ROP
        // fields alias DP_MIX, which the stretch always sends after it, so only the rest must match: the
        // clipping, datatypes and the bits above the source field. And DP_MIX must be current (mixAlias).
        const uint32_t gmc = values[0x41b];
        const bool keyed = gmc == 0x4598b4df && compareSeen();
        if (!keyed && ((solidBrushGmc(gmc) & 0x7001ffffu) != 0x5000b4dfu || !mixAlias(gmc))) return refuse("stretch-state", 0x41b);
        // After a pattern fill the 8x8 brush is still set up: 4b1's brush type (bits 8-12) is the GMC's, not d.
        const bool smooth = values[0x488] == 0x02020008;
        if (smooth && keyed) return refuse("stretch-smooth", values[0x412]);
        for (auto item : {std::pair<uint32_t,uint32_t>{0x4b2,0x01cc1200}, {0x4b1,gmc != solidBrushGmc(gmc) ? 0x40037004u | ((gmc >> 4) & 15) << 8 : 0x40037d04u},
                 {0x472,0x3f}, {0x488,smooth ? 0x02020008u : 0x02020009u}, {0x471,0x1fff1fff}, {0x48f,0xffffffff}, {0x4a1,0}, {0x4a0,0},
                 {0x42e,0}, {0x42f,0}, {0x430,0}, {0x431,0}, {0x432,0}, {0x433,0}})
            if (values[item.first] != item.second) return refuse("stretch-state", item.first);
        if ((values[0x416] >> 16) != (values[0x464] >> 16) || (values[0x416] & 0xffff) != ((values[0x464] + 4) & 0xffff) ||
            values[0x418] != values[0x46b] || values[0x419] != values[0x46c] || values[0x420] != values[0x410] ||
            values[0x421] != values[0x411] || values[0x422] != values[0x412] ||
            values[0x410] != (values[0x466] >> 16) + 1 || values[0x411] != (values[0x466] & 0xffff) ||
            (values[0x464] & 0x00030003) || ((values[0x46f] | values[0x470]) & ~0x1fff1fffu))
            return refuse("stretch-words", values[0x464]);
        const uint32_t ratioX = values[0x412] & 0xffff, ratioY = values[0x412] >> 16;
        if (ratioX < 0x10 || ratioX > 0x1ff || ratioY < 0x10 || ratioY > 0x1ff) return refuse("stretch-ratio", values[0x412]);
        const uint32_t sx = values[0x464] >> 18, sy = (values[0x464] & 0xffff) >> 2;
        const uint32_t x = values[0x465] >> 16, y = values[0x465] & 0xffff;
        const uint32_t width = values[0x466] >> 16, height = values[0x466] & 0xffff;
        const uint32_t pitch = values[0x402], sourcePitch = values[0x46c];
        const uint32_t sourceWidth = width ? stretchStep(width - 1, ratioX) + 1 : 0;
        const uint32_t sourceHeight = height ? stretchStep(height - 1, ratioY) + 1 : 0;
        // The output size is ceil(src << 8 / ratio), so a 320 to 480 stretch at ratio aa is 482 wide (ZQuake): the
        // bounds apply to what is left after the scissor (always on here), as for the plain copy.
        if (!width || !height || !pitch || pitch > 8192 || x + width > 8192 || y + height > 8192 ||
            !sourcePitch || sourcePitch > 8192 || sx + sourceWidth > sourcePitch || sy + sourceHeight > 8191)
            return refuse("stretch-geometry", values[0x466]);
        const uint32_t left = std::max(x, values[0x46f] & 0x1fff), top = std::max(y, (values[0x46f] >> 16) & 0x1fff);
        const uint32_t right = std::min(x + width, values[0x470] & 0x1fff), bottom = std::min(y + height, (values[0x470] >> 16) & 0x1fff);
        if (left < right && top < bottom && (right > pitch || !configuration.engineState().clipContains(right - 1, bottom - 1)))
            return refuse("stretch-geometry", values[0x466]);
        const uint64_t source = uint64_t(values[0x46b]) + (uint64_t(sy) * sourcePitch + sx) * 2;
        // The smooth filter reads one more column and row, past the rectangle with no clamping, as the plane
        // stretch does (ASSUMPTION "filter reads past the rect"): the column after a row's last is the next
        // row's first.
        const uint32_t readWidth = sourceWidth + (smooth ? 1 : 0), readHeight = sourceHeight + (smooth ? 1 : 0);
        const uint64_t sourceLength = (uint64_t(readHeight - 1) * sourcePitch + readWidth) * 2;
        if (source > 0xffffffffu || (source & 1) || !memory.contains(configuration, eim, uint32_t(source), sourceLength)) return A::sequence;
        fill.sourceX = left - x;
        fill.sourceY = top - y;
        fill.pitch = pitch * 2;
        fill.sourcePitch = sourcePitch * 2;
        fill.sourceBase = uint32_t(source);
        fill.doubled = true;
        fill.plain = !keyed;
        fill.painted = smooth;
        if (keyed) {
            fill.keyed = true;
            fill.colour = compareKey;
            fill.keyEqual = compare & compareEqual;
        }
        fill.paint = values[0x412] == 0x00800080 ? 0 : values[0x412];
        if (left >= right || top >= bottom) return A::ok;
        const uint64_t address = uint64_t(values[0x401]) + uint64_t(top) * fill.pitch + left * 2;
        if (address > 0xffffffffu || (address & 1)) return refuse("stretch-geometry", values[0x465]);
        fill.base = uint32_t(address);
        fill.width = right - left;
        fill.height = bottom - top;
        const uint64_t length = uint64_t(fill.height - 1) * fill.pitch + fill.width * 2;
        if (!memory.contains(configuration, eim, fill.base, length)) return A::sequence;
        // Reading a source the blit is writing needs an order the driver never relies on. Refused.
        const Area from{source, uint64_t(sourcePitch) * 2, uint64_t(readWidth) * 2, readHeight};
        const Area to{fill.base, fill.pitch, uint64_t(fill.width) * 2, fill.height};
        return from.overlaps(to) ? refuse("stretch-overlap", values[0x465]) : A::ok;
    }
    // A player's own packets (TCPMP's ati4200.c). ASSUMPTION "player nops": its NOP2 (0, one word after it)
    // and NOP3 (40000800, two words after it) write registers 0 and 1, which the engine ignores; the words they
    // skip are left over from earlier packets. Single register writes go to the 2D and IDCT words it saves and
    // restores around its work (BackupRegs, 30e and the scissors), the plane stretch (StretchPlane, started by
    // 466) and the overlay words its flip sends (4d8 and 43c-450, at registers 136 and 10f-114).
    template <class Take> Imx1BootstrapAccess decodePlayer(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                                           const Imx1GraphicsMemory& memory, Take& take,
                                                           const uint32_t& left, bool packedMono, std::vector<Fill>& fills) {
        using A = Imx1BootstrapAccess;
        uint32_t header, value;
        while (left) {
            if (!take(header)) return A::sequence;
            if (header == 0x40000800u || header == 0) {
                for (uint32_t skip = header ? 2 : 1; skip; --skip) if (!take(value)) return A::sequence;
                continue;
            }
            // Type 3 packets: 10 is the NOP, 32 a macroblock for the IDCT. The count is the words after it less one.
            if ((header & 0xc000ffffu) == 0xc0001000u || (header & 0xc000ffffu) == 0xc0003200u) {
                const uint32_t count = ((header >> 16) & 0x3fff) + 1;
                if (count > left) return A::sequence;
                std::vector<uint32_t> words(count);
                for (auto& word : words) if (!take(word)) return A::sequence;
                if ((header & 0xff00) == 0x1000) continue;
                const auto status = macroblock(configuration, eim, memory, words, fills);
                if (status != A::ok) return status;
                ticks += 6 * 64;
                continue;
            }
            if ((header >> 16) || (header & 0xf800u)) return refuse("player-packet", header);
            const uint32_t reg = header & 0x7ff;
            if (!take(value)) return A::sequence;
            // ati4200.c writes 4a1 = 0 before a macroblock of another kind than the last.
            if (reg == 0x4a1) {
                if (value || !store(reg, value, packedMono)) return refuse("player-register", reg);
                continue;
            }
            if (reg == 0x136 || (reg >= 0x10f && reg <= 0x114)) {
                Fill fill{};
                fill.keyed = fill.plain = fill.a4 = true;
                fill.base = reg * 4;
                fill.colour = value;
                fills.push_back(std::move(fill));
                continue;
            }
            const bool stretchWord = (reg >= 0x410 && reg <= 0x412) || reg == 0x416 || reg == 0x418 || reg == 0x419 ||
                                     (reg >= 0x420 && reg <= 0x422) || (reg >= 0x464 && reg <= 0x466);
            if (stretchWord) {
                if (!store(reg, value, packedMono)) return refuse("player-register", reg);
                if (reg == 0x466) {
                    Fill fill{};
                    const auto status = planeStretch(configuration, eim, memory, fill);
                    if (status != A::ok) return status;
                    ticks += uint64_t(fill.width) * fill.height;
                    fills.push_back(std::move(fill));
                }
                continue;
            }
            if (!playerRegister(reg)) return refuse("player-register", reg);
            // 30e is outside the 2D words the ROM's packets need known; ati4200.c's IDCT set-up sends it 0.
            if (reg == 0x30e) {
                if (value) return refuse("player-register", reg);
                values[reg] = value;
                known[reg] = true;
            } else if (!store(reg, value, packedMono)) return refuse("player-register", reg);
        }
        return A::ok;
    }
    // Not a chip register: the IDCT's scan order as the last 7 word in a macroblock chose it (0 to 2), saved with
    // the rest of values.
    static constexpr uint32_t idctScanSlot = 0x7ff;
    // The IDCT's scan orders, coefficient k going to position scan[k] of the block (rows of 8). ati4200.c sends
    // its coefficients in these orders, 7 then 0 for the first, 800 for the second and 10 for the third.
    static constexpr uint8_t idctScans[3][64] = {
        {0,1,8,16,9,2,3,10,17,24,32,25,18,11,4,5,12,19,26,33,40,48,41,34,27,20,13,6,7,14,21,28,
         35,42,49,56,57,50,43,36,29,22,15,23,30,37,44,51,58,59,52,45,38,31,39,46,53,60,61,54,47,55,62,63},
        {0,1,2,3,8,9,16,17,10,11,4,5,6,7,15,14,13,12,19,18,24,25,32,33,26,27,20,21,22,23,28,29,
         30,31,34,35,40,41,48,49,42,43,36,37,38,39,44,45,46,47,50,51,56,57,58,59,52,53,54,55,60,61,62,63},
        {0,8,16,24,1,9,2,10,17,25,32,40,48,56,57,49,41,33,26,18,3,11,4,12,19,27,34,42,50,58,35,43,
         51,59,20,28,5,13,6,14,21,29,36,44,52,60,37,45,53,61,22,30,7,15,23,31,38,46,54,62,39,47,55,63}};
    // The 8 point inverse DCT basis, C(u) / 2 * cos((2x + 1) u pi / 16) times 16384, rounded.
    static constexpr int32_t idctBasis[8][8] = {
        {5793,5793,5793,5793,5793,5793,5793,5793}, {8035,6811,4551,1598,-1598,-4551,-6811,-8035},
        {7568,3135,-3135,-7568,-7568,-3135,3135,7568}, {6811,-1598,-8035,-4551,4551,8035,1598,-6811},
        {5793,-5793,-5793,5793,5793,-5793,-5793,5793}, {4551,-8035,1598,6811,-6811,-1598,8035,-4551},
        {3135,-7568,7568,-3135,-3135,7568,-7568,3135}, {1598,-4551,6811,-8035,8035,-6811,4551,-1598}};
    // ASSUMPTION "IDCT arithmetic": a separable inverse DCT in integers (rows, then columns), rounded to nearest
    // at the end, as close to the IEEE 1180 reference as 14 bit coefficients get. The chip's own rounding isn't
    // known.
    static void inverseDct(const int32_t* in, int16_t* out) {
        int64_t rows[64];
        for (unsigned y = 0; y < 8; ++y)
            for (unsigned x = 0; x < 8; ++x) {
                int64_t sum = 0;
                for (unsigned u = 0; u < 8; ++u) sum += int64_t(in[y * 8 + u]) * idctBasis[u][x];
                rows[y * 8 + x] = sum;
            }
        for (unsigned x = 0; x < 8; ++x)
            for (unsigned y = 0; y < 8; ++y) {
                int64_t sum = 0;
                for (unsigned v = 0; v < 8; ++v) sum += rows[v * 8 + x] * idctBasis[v][y];
                const int64_t value = (sum + (int64_t(1) << 27)) >> 28;
                out[y * 8 + x] = int16_t(std::min<int64_t>(2047, std::max<int64_t>(-2048, value)));
            }
    }
    // One macroblock for the IDCT (ati4200.c's IDCTIntraEnd and IDCTInterEnd). Six blocks first, each 0 (no
    // coefficients), or 7 and a scan word, or 2, then the number of word triples and the triples: run lengths
    // in the first word (top byte first, ff ends the block), coefficients in the other two (high half first).
    // A block whose last triple is full has a 0 word after it. Inter macroblocks without coefficients have no
    // block words. Then 5 (6 with two references), the mode (f intra, d inter, e both ways, b and c the same
    // without coefficients; 200 set, bit 31 the rounding control) and the destinations: the Y plane word, the
    // four luma blocks, the U block, the U plane word, the V block and the V plane word. A plane word holds the
    // plane's offset (bits 0-23), bit 24 for luma (its pitch is twice 402's), the first reference in bits 0-2
    // and the second in bits 26-28 (REF1-6, 42e-433: pitch << 19 | offset >> 4, the pitch even so the offset
    // has bits 0-19). Each block gives its position
    // (x << 16 | y) and for intra the same in quarter pixels, for inter its source in quarter pixels in each
    // reference used.
    // ASSUMPTION "IDCT prediction": half pixel sources average as MPEG does ((a + b + 1) / 2, (a + b + c + d + 2)
    // / 4, one less before the divide with the rounding control set), two references average rounding up, and
    // the residual adds with saturation. Quarter pixel sources are refused.
    // ASSUMPTION "IDCT reference edges": source positions are signed (x high, y low, quarter pixels) and each
    // sample clamps to the reference: to 0 and to the source scissor's far edge (471). ati4200.c sets 471 to the
    // picture's last chroma column and row before its macroblocks, and MPEG-4 vectors may point past the
    // picture (TCPMP sends -2 at the top edge).
    Imx1BootstrapAccess macroblock(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                   const Imx1GraphicsMemory& memory, const std::vector<uint32_t>& words,
                                   std::vector<Fill>& fills) {
        using A = Imx1BootstrapAccess;
        size_t at = 0;
        auto next = [&](uint32_t& word) {
            if (at >= words.size()) return false;
            word = words[at++];
            return true;
        };
        int16_t residual[6][64] = {};
        bool coded[6] = {};
        uint32_t word = 0;
        const bool blocks = words[0] != 5 && words[0] != 6;
        for (unsigned block = 0; blocks && block < 6; ++block) {
            if (!next(word)) return refuse("idct-packet", block);
            if (!word) continue;
            if (word == 7) {
                if (!next(word) || (word && word != 0x800 && word != 0x10)) return refuse("idct-scan", word);
                values[idctScanSlot] = word == 0x800 ? 1 : word == 0x10 ? 2 : 0;
                known[idctScanSlot] = true;
            } else if (word != 2) return refuse("idct-block", word);
            if (!known[idctScanSlot]) return refuse("idct-scan", word);
            const uint8_t* scan = idctScans[values[idctScanSlot]];
            uint32_t length = 0;
            if (!next(length) || !length || length > 16) return refuse("idct-length", length);
            int32_t coefficients[64] = {};
            uint32_t k = 0;
            bool ended = false;
            for (uint32_t triple = 0; triple < length; ++triple) {
                uint32_t runs, first, second;
                if (!next(runs) || !next(first) || !next(second)) return refuse("idct-packet", block);
                if (ended) return refuse("idct-run", runs);
                const int16_t data[4] = {int16_t(first >> 16), int16_t(first), int16_t(second >> 16), int16_t(second)};
                for (unsigned n = 0; n < 4; ++n) {
                    const uint32_t run = (runs >> (24 - 8 * n)) & 255;
                    if (run == 255) { ended = true; break; }
                    k += run;
                    if (k >= 64) return refuse("idct-run", runs);
                    coefficients[scan[k++]] = data[n];
                }
            }
            if (!ended && (!next(word) || word)) return refuse("idct-end", word);
            coded[block] = true;
            inverseDct(coefficients, residual[block]);
        }
        uint32_t count = 0, mode = 0;
        if (!next(count) || !next(mode)) return refuse("idct-packet", 6);
        const uint32_t kind = mode & 0xff;
        const bool intra = kind == 0xf, both = kind == 0xe || kind == 0xc, rounding = mode >> 31;
        if ((mode & ~0x800000ffu) != 0x200 || (!intra && (kind < 0xb || kind > 0xe))) return refuse("idct-mode", mode);
        if (count != (both ? 6u : 5u) || blocks != (intra || kind == 0xd || kind == 0xe)) return refuse("idct-mode", count);
        if (!known[0x402] || !values[0x402] || values[0x402] > 4096) return refuse("idct-pitch", values[0x402]);
        if (!intra && !known[0x471]) return refuse("idct-scissor", 0x471);
        uint32_t planes[3] = {}, entries[6][3] = {};
        const uint32_t perBlock = intra ? 2 : both ? 3 : 2;
        if (!next(planes[0])) return refuse("idct-packet", 7);
        for (unsigned block = 0; block < 6; ++block) {
            for (uint32_t n = 0; n < perBlock; ++n) if (!next(entries[block][n])) return refuse("idct-packet", 8);
            if (block >= 4 && !next(planes[block - 3])) return refuse("idct-packet", 9);
        }
        if (at != words.size()) return refuse("idct-packet", uint32_t(words.size()));
        for (unsigned plane = 0; plane < 3; ++plane) {
            const uint32_t top = planes[plane] >> 24, first = planes[plane] & 7, second = (planes[plane] >> 26) & 7;
            const uint32_t expected = intra ? (plane ? 0x2c : 0x2d) : plane == 0 ? 0x2d : plane == 1 ? 0x30 : 0x34;
            if (top != expected || (intra ? first != 3 : both ? first != plane || second != plane + 3 :
                                                       first != plane && first != plane + 3))
                return refuse("idct-plane", planes[plane]);
        }
        for (unsigned block = 0; block < 6; ++block) {
            const unsigned plane = block < 4 ? 0 : block - 3;
            const uint32_t position = entries[block][0], x = position >> 16, y = position & 0xffff;
            Fill fill{};
            fill.keyed = fill.plain = true;
            fill.width = fill.height = 8;
            fill.pitch = values[0x402] * (plane ? 1 : 2);
            fill.base = (planes[plane] & 0x00fffff8u) + y * fill.pitch + x;
            if (x + 8 > fill.pitch || !memory.contains(configuration, eim, fill.base, 7 * fill.pitch + 8))
                return refuse("idct-destination", position);
            // SRC_SC_BOTTOM_RIGHT (471) holds the last chroma column (low) and row (high); luma's are twice that
            // plus one. Kept to 12 bits in the fill, more than any picture the chip can hold.
            const uint32_t chromaX = std::min<uint32_t>(values[0x471] & 0x1fff, 0xfff);
            const uint32_t chromaY = std::min<uint32_t>((values[0x471] >> 16) & 0x1fff, 0xfff);
            const int32_t limitX = plane ? chromaX : chromaX * 2 + 1, limitY = plane ? chromaY : chromaY * 2 + 1;
            if (intra) {
                if (entries[block][1] != position * 4) return refuse("idct-source", entries[block][1]);
                fill.sourceX = 1 << 6;
            } else {
                for (unsigned reference = 0; reference < (both ? 2u : 1u); ++reference) {
                    const uint32_t index = reference ? planes[plane] >> 26 & 7 : planes[plane] & 7;
                    const uint32_t source = entries[block][1 + reference];
                    if (!known[0x42e + index]) return A::sequence;
                    const uint32_t ref = values[0x42e + index], pitch = (ref >> 20) * 2, base = (ref & 0xfffff) << 4;
                    if (source & 0x00010001) return refuse("idct-quarter-pel", source);
                    // Samples clamp to the source scissor (see completeIdctFill).
                    const int32_t sx = int16_t(source >> 16) >> 2, halfX = (source >> 17) & 1;
                    const int32_t sy = int16_t(source) >> 2, halfY = (source >> 1) & 1;
                    const int64_t lastX = std::min<int64_t>(std::max(sx + 7 + halfX, 0), limitX);
                    const int64_t lastY = std::min<int64_t>(std::max(sy + 7 + halfY, 0), limitY);
                    if (!pitch || !memory.contains(configuration, eim, base, uint64_t(lastY) * pitch + uint64_t(lastX) + 1))
                        return refuse("idct-source", source);
                    (reference ? fill.colour : fill.sourceBase) = base;
                    (reference ? fill.paint : fill.sourceY) = source;
                    fill.sourcePitch |= pitch << (reference * 16);
                }
                if (both) fill.sourceX |= 1 << 4;
                fill.sourceX |= uint32_t(!plane) << 7 | chromaX << 8 | chromaY << 20;
                fill.invert = true;
            }
            if (rounding) fill.sourceX |= 1 << 5;
            if (coded[block]) fill.pixels.assign(residual[block], residual[block] + 64);
            fills.push_back(std::move(fill));
        }
        return A::ok;
    }
    // ati4200.c's StretchPlane: one 8 bit plane of a YUV 4:2:0 picture scaled into another with the smooth filter.
    // Its words: GMC d598b2df, DP_DATATYPE 40037d02 (8 bit), DP_MIX 01cc1200, 488 02020008 (smooth), the
    // scissor 46f/470, destination 401/402 (pitch in bytes) at 465 (y low, x high) for 466 (height low, width
    // high), source 46b/46c from 464 in quarter pixels (y low, x high), 412 the 8.8 ratios (source pixels per
    // destination pixel, x low), and source 2 (416-422) the same one row down.
    // ASSUMPTION "plane stretch filter": destination pixel i reads source position i * ratio from the unclipped
    // origin, as the ROM's stretch steps, and blends it bilinearly with the pixel to its right and the two below
    // (source 2), weights from the position's low 8 bits, rounded to nearest. ati4200.c shrinks its source by
    // 2 pixels each way so the filter stays inside it.
    Imx1BootstrapAccess planeStretch(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                     const Imx1GraphicsMemory& memory, Fill& fill) const {
        using A = Imx1BootstrapAccess;
        for (auto reg : {0x41b,0x472,0x4b2,0x4b1,0x488,0x46f,0x470,0x401,0x402,0x46b,0x46c,0x410,0x411,0x412,
                         0x416,0x418,0x419,0x420,0x421,0x422,0x464,0x465,0x466}) if (!known[reg]) return A::sequence;
        for (auto item : {std::pair<uint32_t,uint32_t>{0x41b,0xd598b2df}, {0x472,0x3f}, {0x4b2,0x01cc1200},
                 {0x4b1,0x40037d02}, {0x488,0x02020008}})
            if (values[item.first] != item.second) return refuse("plane-stretch-state", item.first);
        if (values[0x416] != ((values[0x464] & 0xffff0000u) | ((values[0x464] + 4) & 0xffff)) ||
            values[0x418] != values[0x46b] || values[0x419] != values[0x46c] || values[0x420] != values[0x410] ||
            values[0x421] != values[0x411] || values[0x422] != values[0x412] ||
            values[0x410] != (values[0x466] >> 16) + 1 || values[0x411] != (values[0x466] & 0xffff) ||
            (values[0x464] & 0x00030003) || ((values[0x46f] | values[0x470]) & ~0x1fff1fffu))
            return refuse("plane-stretch-words", values[0x464]);
        const uint32_t ratioX = values[0x412] & 0xffff, ratioY = values[0x412] >> 16;
        if (ratioX < 0x10 || ratioX > 0x1ff || ratioY < 0x10 || ratioY > 0x1ff) return refuse("plane-stretch-ratio", values[0x412]);
        const uint32_t sx = values[0x464] >> 18, sy = (values[0x464] & 0xffff) >> 2;
        const uint32_t x = values[0x465] >> 16, y = values[0x465] & 0xffff;
        const uint32_t width = values[0x466] >> 16, height = values[0x466] & 0xffff;
        const uint32_t pitch = values[0x402], sourcePitch = values[0x46c];
        // The filter reads one more column and row than the steps reach. ati4200.c's first stretch, before the
        // picture size is known, has source pitch 0: every row reads the same one.
        const uint32_t sourceWidth = width ? stretchStep(width - 1, ratioX) + 2 : 0;
        const uint32_t sourceHeight = height ? stretchStep(height - 1, ratioY) + 2 : 0;
        // The scissor (46f, 470 exclusive) trims the destination before the pitch and clip checks: TCPMP's
        // full screen stretches one column and row past the plane (161 wide at pitch 160) and scissors them off.
        const uint32_t left = std::max(x, values[0x46f] & 0x1fff), top = std::max(y, (values[0x46f] >> 16) & 0x1fff);
        const uint32_t right = std::min(x + width, values[0x470] & 0x1fff), bottom = std::min(y + height, (values[0x470] >> 16) & 0x1fff);
        const bool drawn = left < right && top < bottom;
        if (!width || !height || !pitch || pitch > 8192 || x + width > 8192 || y + height > 8192 ||
            (drawn && (right > pitch || !configuration.engineState().clipContains(right - 1, bottom - 1))) ||
            sourcePitch > 8192 || sx + sourceWidth > (sourcePitch ? sourcePitch : 8192) || sy + sourceHeight > 8191)
            return refuse("plane-stretch-geometry", values[0x466]);
        const uint64_t source = uint64_t(values[0x46b]) + uint64_t(sy) * sourcePitch + sx;
        const uint64_t sourceLength = uint64_t(sourceHeight - 1) * sourcePitch + sourceWidth;
        if (source > 0xffffffffu || !memory.contains(configuration, eim, uint32_t(source), sourceLength)) return A::sequence;
        fill.keyed = fill.plain = fill.doubled = true;
        fill.sourceX = left - x;
        fill.sourceY = top - y;
        fill.pitch = pitch;
        fill.sourcePitch = sourcePitch;
        fill.sourceBase = uint32_t(source);
        fill.paint = values[0x412];
        if (!drawn) return A::ok;
        const uint64_t address = uint64_t(values[0x401]) + uint64_t(top) * pitch + left;
        if (address > 0xffffffffu) return refuse("plane-stretch-geometry", values[0x465]);
        fill.base = uint32_t(address);
        fill.width = right - left;
        fill.height = bottom - top;
        if (!memory.contains(configuration, eim, fill.base, uint64_t(fill.height - 1) * fill.pitch + fill.width))
            return A::sequence;
        const Area from{source, sourcePitch, sourceWidth, sourcePitch ? sourceHeight : 1};
        const Area to{fill.base, fill.pitch, fill.width, fill.height};
        return from.overlaps(to) ? refuse("plane-stretch-overlap", values[0x465]) : A::ok;
    }
   public:
    // A player's fills are keyed and plain at once, which no other fill is: a plane stretch (8 bit pixels,
    // planeStretch, doubled), an IDCT block (neither doubled nor a4) and a display word its packet sets (a4,
    // base the offset, colour the value).
    static bool planeFill(const Fill& fill) { return fill.keyed && fill.plain && fill.doubled && !fill.a4; }
    static bool displayFill(const Fill& fill) { return fill.keyed && fill.plain && fill.a4; }
    // A batch's overlay words (4d8, 43c-450) given to display in order, stopping at the first refused, whose
    // offset goes in failed.
    static Imx1BootstrapAccess displayWords(const Imx1Cs5Configuration& configuration, Imx1GraphicsDisplay& display,
                                            const Batch& batch, uint32_t* failed = nullptr) {
        for (const auto& fill : batch.fills) {
            if (!displayFill(fill)) continue;
            uint32_t value = fill.colour;
            const auto status = display.playerAccess(configuration.memoryWindows(), 0x16010000 + fill.base, true, value);
            if (status != Imx1BootstrapAccess::ok) {
                if (failed) *failed = fill.base;
                return status;
            }
        }
        return Imx1BootstrapAccess::ok;
    }
    // An IDCT block (macroblock): 8 by 8 bytes at base, pitch apart, from the residual in pixels (none for no
    // coefficients) and the references: sourceBase and colour their first bytes, sourcePitch their pitches
    // (first low, second high), sourceY and paint the block's source in each (x << 16 | y, quarter pixels,
    // signed). sourceX: bit 4 both references, bit 5 the rounding control, bit 6 intra, bit 7 luma, bits 8-19
    // and 20-31 the source scissor's last chroma column and row. invert marks an inter fill in this layout.
    static bool idctFill(const Fill& fill) { return fill.keyed && fill.plain && !fill.doubled && !fill.a4; }
    // The last column (or row) an inter IDCT fill reads from a reference at source, clamped as completeIdctFill does.
    static int32_t idctLast(const Fill& fill, uint32_t source, bool row) {
        const int32_t chroma = row ? int32_t(fill.sourceX >> 20) : int32_t((fill.sourceX >> 8) & 0xfff);
        const int32_t limit = (fill.sourceX & 128) ? chroma * 2 + 1 : chroma;
        const int32_t start = row ? int16_t(source) >> 2 : int16_t(source >> 16) >> 2;
        const int32_t half = row ? (source >> 1) & 1 : (source >> 17) & 1;
        return std::min(std::max(start + 7 + half, 0), limit);
    }
    static Imx1BootstrapAccess completeIdctFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                                Imx1GraphicsMemory& memory, const Fill& fill) {
        using A = Imx1BootstrapAccess;
        int32_t prediction[64] = {};
        const bool intra = fill.sourceX & 64, rounding = fill.sourceX & 32;
        for (unsigned reference = 0; !intra && reference < ((fill.sourceX & 16) ? 2u : 1u); ++reference) {
            const uint32_t base = reference ? fill.colour : fill.sourceBase, pitch = (fill.sourcePitch >> (reference * 16)) & 0xffff;
            const uint32_t source = reference ? fill.paint : fill.sourceY;
            const int32_t sx = int16_t(source >> 16) >> 2, sy = int16_t(source) >> 2;
            const uint32_t halfX = (source >> 17) & 1, halfY = (source >> 1) & 1;
            // The 9 by 9 samples the block reads, each clamped as "IDCT reference edges" says.
            const bool luma = fill.sourceX & 128;
            const int32_t chromaX = (fill.sourceX >> 8) & 0xfff, chromaY = fill.sourceX >> 20;
            const int32_t limitX = luma ? chromaX * 2 + 1 : chromaX, limitY = luma ? chromaY * 2 + 1 : chromaY;
            const int32_t left = std::min(std::max(sx, 0), limitX);
            const int32_t right = std::min(std::max(sx + 7 + int32_t(halfX), 0), limitX);
            uint8_t rows[9][9] = {}, line[9] = {};
            for (uint32_t y = 0; y < 8 + halfY; ++y) {
                const uint32_t row = uint32_t(std::min(std::max(sy + int32_t(y), 0), limitY));
                if (!memory.copyGpuRange(configuration, eim, base + row * pitch + left, uint32_t(right - left + 1), line))
                    return A::sequence;
                for (uint32_t x = 0; x < 8 + halfX; ++x)
                    rows[y][x] = line[std::min(std::max(sx + int32_t(x), left), right) - left];
            }
            for (uint32_t y = 0; y < 8; ++y)
                for (uint32_t x = 0; x < 8; ++x) {
                    const int32_t a = rows[y][x], b = rows[y][x + halfX], c = rows[y + halfY][x], d = rows[y + halfY][x + halfX];
                    const int32_t value = halfX && halfY ? (a + b + c + d + 2 - rounding) >> 2 :
                                          halfX || halfY ? (a + d + 1 - rounding) >> 1 : a;
                    prediction[y * 8 + x] = reference ? (prediction[y * 8 + x] + value + 1) >> 1 : value;
                }
        }
        for (uint32_t y = 0; y < 8; ++y)
            for (uint32_t x = 0; x < 8; ++x) {
                const int32_t sum = prediction[y * 8 + x] + (fill.pixels.empty() ? 0 : int16_t(fill.pixels[y * 8 + x]));
                uint32_t value = uint32_t(std::min(255, std::max(0, sum)));
                const auto status = memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x, 1, true, value);
                if (status != A::ok) return status;
            }
        return A::ok;
    }
    static Imx1BootstrapAccess completePlaneFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                                 Imx1GraphicsMemory& memory, const Fill& fill) {
        using A = Imx1BootstrapAccess;
        const uint32_t ratioX = fill.paint & 0xffff, ratioY = fill.paint >> 16;
        std::vector<uint8_t> above, below;
        for (uint32_t y = 0; y < fill.height; ++y) {
            const uint32_t position = (fill.sourceY + y) * ratioY, row = position >> 8, wy = position & 255;
            const uint32_t first = (fill.sourceX * ratioX) >> 8, last = ((fill.sourceX + fill.width - 1) * ratioX >> 8) + 1;
            above.resize(last - first + 1);
            below.resize(last - first + 1);
            const uint32_t at = fill.sourceBase + row * fill.sourcePitch + first;
            if (!memory.copyGpuRange(configuration, eim, at, uint32_t(above.size()), above.data()) ||
                !memory.copyGpuRange(configuration, eim, at + fill.sourcePitch, uint32_t(below.size()), below.data()))
                return A::sequence;
            for (uint32_t x = 0; x < fill.width; ++x) {
                const uint32_t across = (fill.sourceX + x) * ratioX, column = (across >> 8) - first, wx = across & 255;
                const uint32_t top = above[column] * (256 - wx) + above[column + 1] * wx;
                const uint32_t bottom = below[column] * (256 - wx) + below[column + 1] * wx;
                uint32_t value = (top * (256 - wy) + bottom * wy + 32768) >> 16;
                const auto status = memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x, 1, true, value);
                if (status != A::ok) return status;
            }
        }
        return A::ok;
    }
    // A smooth stretch's RGB565 pixels, filtered as completePlaneFill does on each 5/6/5 channel
    // (ASSUMPTION "smooth stretch bilinear").
    static Imx1BootstrapAccess completeSmoothFill(const Imx1Cs5Configuration& configuration, const Imx1Eim& eim,
                                                  Imx1GraphicsMemory& memory, const Fill& fill) {
        using A = Imx1BootstrapAccess;
        const uint32_t rx = ratioX(fill), ry = ratioY(fill);
        const uint32_t first = stretchStep(fill.sourceX, rx), last = stretchStep(fill.sourceX + fill.width - 1, rx) + 1;
        std::vector<uint8_t> above((last - first + 1) * 2), below(above.size());
        for (uint32_t y = 0; y < fill.height; ++y) {
            const uint32_t position = (fill.sourceY + y) * ry, row = position >> 8, wy = position & 255;
            const uint32_t at = fill.sourceBase + row * fill.sourcePitch + first * 2;
            if (!memory.copyGpuRange(configuration, eim, at, uint32_t(above.size()), above.data()) ||
                !memory.copyGpuRange(configuration, eim, at + fill.sourcePitch, uint32_t(below.size()), below.data()))
                return A::sequence;
            for (uint32_t x = 0; x < fill.width; ++x) {
                const uint32_t across = (fill.sourceX + x) * rx, column = (across >> 8) - first, wx = across & 255;
                const uint32_t a = read16(&above[column * 2]), b = read16(&above[column * 2 + 2]);
                const uint32_t c = read16(&below[column * 2]), d = read16(&below[column * 2 + 2]);
                uint32_t value = 0;
                for (unsigned shift : {0u, 5u, 11u}) {
                    const uint32_t mask = shift == 5 ? 63 : 31;
                    const uint32_t top = ((a >> shift) & mask) * (256 - wx) + ((b >> shift) & mask) * wx;
                    const uint32_t bottom = ((c >> shift) & mask) * (256 - wx) + ((d >> shift) & mask) * wx;
                    value |= ((top * (256 - wy) + bottom * wy + 32768) >> 16) << shift;
                }
                const auto status = memory.accessGpu(configuration, eim, fill.base + y * fill.pitch + x * 2, 2, true, value);
                if (status != A::ok) return status;
            }
        }
        return A::ok;
    }
    // The words a player may write through the ring and read back with the engine idle.
    static bool playerRegister(uint32_t reg) {
        for (uint32_t known : {0x41bu, 0x472u, 0x4b2u, 0x4b1u, 0x401u, 0x402u, 0x46bu, 0x46cu, 0x488u, 0x30eu, 0x30fu,
                               0x42eu, 0x42fu, 0x430u, 0x431u, 0x432u, 0x433u, 0x46fu, 0x470u, 0x471u})
            if (reg == known) return true;
        return false;
    }
    // A player's read of an engine word (16011000-16011fff and the IDCT words at 16010c38, c3c), with the ring
    // empty, gives what the last packet left in it.
    Imx1BootstrapAccess playerRead(uint32_t address, uint32_t& value) const {
        using A = Imx1BootstrapAccess;
        const uint32_t reg = (address - 0x16010000) / 4;
        if ((address & 3) || !playerRegister(reg) || reg == 0x30e || reg == 0x46f || reg == 0x470 || reg == 0x471)
            return A::externalInput;
        if (!batches.empty() || !known[reg]) return A::sequence;
        value = values[reg];
        return A::ok;
    }
   private:
    std::array<uint32_t,0x800> values{};
    std::array<bool,0x800> known{};
    std::deque<Batch> batches;
    uint32_t queuedWords = 0;
    // Whether anything may have changed since construction or the last reset. Not saved; it sits in the
    // padding after queuedWords, so the size is the same.
    mutable bool touched = false;
    // The last keyed copy packet's compare (compareKnown once one came, compareEqual for control 4) and its
    // source key. Saved by stateCompare; they sit in the padding before ticks, so the size is the same.
    // The padding here is full, so the size asserts below and in imx1_boot_probe.cpp catch any field added. Moving
    // these out would change the size word in stateLayoutFingerprint and so refuse every older save.
    static constexpr uint8_t compareKnown = 1, compareEqual = 2;
    uint8_t compare = 0;
    uint16_t compareKey = 0;
    uint64_t ticks = 0;
    mutable Refusal refused;
    // Fill lists of finished and dropped batches, emptied, so a new batch reuses their storage. Host side, not
    // saved: a copy or move leaves each object its own.
    struct SpareFills {
        std::vector<std::vector<Fill>> lists;
        SpareFills() = default;
        SpareFills(const SpareFills&) {}
        SpareFills& operator=(const SpareFills&) { return *this; }
    } spareFills;
    void keepFills(Batch& batch) {
        if (spareFills.lists.size() >= 8 || !batch.fills.capacity()) return;
        batch.fills.clear();
        spareFills.lists.push_back(std::move(batch.fills));
    }

   public:
    static constexpr size_t unsavedBytes = sizeof(SpareFills);
};
// decode writes only the registers store() takes, 30e and the IDCT scan slot, so only those are kept.
struct Imx1GraphicsCommands::Undo {
    static constexpr size_t count = registers.size() + 2;
    static constexpr std::array<uint32_t, count> kept = [] {
        std::array<uint32_t, count> out{};
        for (size_t i = 0; i < registers.size(); ++i) out[i] = registers[i];
        out[registers.size()] = 0x30e;
        out[registers.size() + 1] = idctScanSlot;
        return out;
    }();
    std::array<uint32_t, count> values;
    std::array<bool, count> known;
    size_t batches;
    uint32_t queuedWords;
    bool touched;
    uint8_t compare;
    uint16_t compareKey;
    uint64_t ticks;
    Refusal refused;
};
inline void Imx1GraphicsCommands::keep(Undo& u) const {
    for (size_t i = 0; i < Undo::count; ++i) {
        u.values[i] = values[Undo::kept[i]];
        u.known[i] = known[Undo::kept[i]];
    }
    u.batches = batches.size();
    u.queuedWords = queuedWords;
    u.touched = touched;
    u.compare = compare;
    u.compareKey = compareKey;
    u.ticks = ticks;
    u.refused = refused;
}
inline void Imx1GraphicsCommands::undo(const Undo& u) {
    for (size_t i = 0; i < Undo::count; ++i) {
        values[Undo::kept[i]] = u.values[i];
        known[Undo::kept[i]] = u.known[i];
    }
    for (size_t i = u.batches; i < batches.size(); ++i) keepFills(batches[i]);
    batches.resize(u.batches);
    queuedWords = u.queuedWords;
    touched = u.touched;
    compare = u.compare;
    compareKey = u.compareKey;
    ticks = u.ticks;
    refused = u.refused;
}
// Stats over every worker, printed with FROND_ZODIAC_GFX_STATS once the process exits and every worker has gone:
// jobs, drains that waited and for how long, fence hits that waited for part of the queue or passed, pushes that found the ring full, wakes, the workers' time on jobs.
// Constant initialised and trivially destroyed, so a worker owned by a static can use it at any point.
struct Imx1GraphicsWorkerStats {
    std::atomic<uint64_t> jobs{0}, waits{0}, waitNs{0}, fullWaits{0}, wakes{0}, partWaits{0}, passes{0};
    alignas(64) std::atomic<uint64_t> busyNs{0};
    std::atomic<uint32_t> live{0};
    std::atomic<bool> registered{false}, exiting{false}, printed{false};
    // A worker starts: the first one registers the exit print.
    void started() {
        live.fetch_add(1, std::memory_order_acq_rel);
        if (!registered.exchange(true, std::memory_order_acq_rel) && std::getenv("FROND_ZODIAC_GFX_STATS"))
            std::atexit(atExit);
    }
    // A worker has stopped and written its last counts: the last one after exit prints.
    void stopped() {
        if (live.fetch_sub(1, std::memory_order_acq_rel) == 1 && exiting.load(std::memory_order_acquire)) print();
    }
    static void atExit();
    void print();
};
inline Imx1GraphicsWorkerStats imx1GraphicsWorkerStats;
static_assert(std::is_trivially_destructible<Imx1GraphicsWorkerStats>::value, "kept usable during static destruction");
inline void Imx1GraphicsWorkerStats::atExit() {
    auto& s = imx1GraphicsWorkerStats;
    s.exiting.store(true, std::memory_order_release);
    if (s.live.load(std::memory_order_acquire) == 0) s.print();
}
inline void Imx1GraphicsWorkerStats::print() {
    if (printed.exchange(true, std::memory_order_acq_rel)) return;
    std::fprintf(stderr, "zodiac gfx thread: %llu jobs, %llu drains waited %.1f ms, %llu partial, %llu passed, %llu full waits, "
                 "%llu wakes, worker ran %.1f ms\n", (unsigned long long)jobs.load(), (unsigned long long)waits.load(),
                 waitNs.load() / 1e6, (unsigned long long)partWaits.load(), (unsigned long long)passes.load(),
                 (unsigned long long)fullWaits.load(), (unsigned long long)wakes.load(),
                 busyNs.load() / 1e6);
}
// Fast only: a host thread that runs the pixel work of the fills fastFill and fastTransform take, in queue order.
// The emu thread keeps everything the guest sees (complete's checks, the engine, each fill's ranges) and queues the
// fill after them; it applies each fill's noteWrites when it takes the result back. The fence (Imx1GraphicsFence)
// holds every queued job's destination and source, so graphics memory drains the worker before any access that
// meets them and before the dirty state or a whole bank is read with results out. Each job is a pure function of
// the bytes it reads and nothing else touches those bytes until a drain, so the bytes and the dirty state are
// the synchronous path's wherever anything reads them, and no guest timing waits on the worker's progress.
// Single producer (the emu thread) and single consumer (the worker). Not saved.
class Imx1GraphicsWorker final : public Imx1GraphicsFence {
   public:
    // FROND_ZODIAC_GFX_THREAD=0 keeps the fills on the emu thread.
    static bool enabledByEnvironment() {
        const char* value = std::getenv("FROND_ZODIAC_GFX_THREAD");
        return !value || std::strcmp(value, "0") != 0;
    }
    Imx1GraphicsWorker() : slots(capacity), results(capacity), thread([this] { run(); }) {
        imx1GraphicsWorkerStats.started();
    }
    Imx1GraphicsWorker(const Imx1GraphicsWorker&) = delete;
    Imx1GraphicsWorker& operator=(const Imx1GraphicsWorker&) = delete;
    ~Imx1GraphicsWorker() override {
        attach(nullptr);
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopping = true;
        }
        wake.notify_one();
        thread.join();
        imx1GraphicsWorkerStats.stopped();
    }
    // Moves to memory (or none), draining and letting go of the one before.
    void attach(Imx1GraphicsMemory* to) {
        if (to == memory) return;
        if (memory) {
            drain();
            memory->setFence(nullptr);
        }
        memory = to;
        if (memory) memory->setFence(this);
    }
    Imx1GraphicsMemory* attachedMemory() const { return memory; }
    void forget(const Imx1GraphicsMemory* gone) override {
        if (gone == memory) memory = nullptr;
    }
    void drain() override {
        if (!queued) return;
        publish();
        if (tail.load(std::memory_order_acquire) != pushed) {
            const auto started = std::chrono::steady_clock::now();
            imx1GraphicsWorkerStats.waits.fetch_add(1, std::memory_order_relaxed);
            wakeWorker();
            for (unsigned i = 1; tail.load(std::memory_order_acquire) != pushed; ++i) spin(i);
            imx1GraphicsWorkerStats.waitNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count()), std::memory_order_relaxed);
        }
        collect();
    }
    // The access meets the bounding ranges: waits only up to the last queued job whose own destination or source
    // range meets it. Jobs after that one touch none of its bytes, so it can go on while they run.
    void drainFor(unsigned bank, uint64_t first, uint64_t end) override {
        uint64_t j = pushed;
        while (j > applied) {
            const Span& s = spans[--j % capacity];
            if ((s.bank == bank && first < s.end && end > s.first) ||
                (s.sourceBank == bank && first < s.sourceEnd && end > s.sourceFirst)) {
                if (j + 1 == pushed) {
                    drain();
                    return;
                }
                imx1GraphicsWorkerStats.partWaits.fetch_add(1, std::memory_order_relaxed);
                publish();
                if (tail.load(std::memory_order_acquire) <= j) {
                    const auto started = std::chrono::steady_clock::now();
                    imx1GraphicsWorkerStats.waits.fetch_add(1, std::memory_order_relaxed);
                    wakeWorker();
                    for (unsigned i = 1; tail.load(std::memory_order_acquire) <= j; ++i) spin(i);
                    imx1GraphicsWorkerStats.waitNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now() - started).count()), std::memory_order_relaxed);
                }
                collect();
                return;
            }
        }
        imx1GraphicsWorkerStats.passes.fetch_add(1, std::memory_order_relaxed);
    }
    // Jobs queued and jobs the worker has run, for tests.
    uint64_t jobs() const { return pushed; }
    uint64_t finished() const { return tail.load(std::memory_order_acquire); }
    // Tests: the worker waits while this holds, before each run of jobs.
    static inline std::atomic<bool> holdForTests{false};
    // What the emu thread hands over; the worker only reads it. For a transform, its results too.
    struct Job {
        Imx1GraphicsCommands::Fill fill;
        uint8_t* destination = nullptr;
        const uint8_t* from = nullptr;
        int64_t origin = 0;
        uint32_t offset = 0, transformEnd = 0;
        bool transform = false;
        bool kinds[6] = {};
    };
    // What the worker hands back: fillRows' write count and written range in the bank.
    struct Result {
        uint64_t writes = 0;
        uint32_t first = 0, end = 0;
    };
    // The next free slot for push.
    Job& next() {
        if (pushed - applied == capacity) {
            imx1GraphicsWorkerStats.fullWaits.fetch_add(1, std::memory_order_relaxed);
            // publish collects what the worker has done, which may be every job, so it only waits when that left
            // the ring full: the worker then still has jobs to do.
            publish();
            if (pushed - applied == capacity) {
                wakeWorker();
                for (unsigned i = 1; tail.load(std::memory_order_acquire) == applied; ++i) spin(i);
                collect();
            }
        }
        return slots[pushed % capacity];
    }
    // Queues the slot next gave, whose job may read and write those bank ranges. Jobs go to the worker in groups
    // (publish), so each one costs the emu thread no shared cache line.
    void push(unsigned bank, uint64_t first, uint64_t end, unsigned sourceBank, uint64_t sourceFirst, uint64_t sourceEnd,
              uint64_t pixels) {
        addRange(bank, first, end);
        if (sourceEnd > sourceFirst) addRange(sourceBank, sourceFirst, sourceEnd);
        slotBanks[pushed % capacity] = uint8_t(bank);
        spans[pushed % capacity] = {first, end, sourceFirst, sourceEnd, uint8_t(bank), uint8_t(sourceEnd > sourceFirst ? sourceBank : 0xff)};
        ++pushed;
        stagedPixels += pixels;
        if (pushed - published >= publishJobs || stagedPixels >= publishPixels) publish();
    }
   private:
    // Jobs go to the worker 128 at a time or once 16384 pixels are staged, and it spins 20 us before sleeping.
    // On the Tab a 200 us spin (and 32 jobs) gains about 1.5% more of the emu thread but keeps a big core half
    // busy; this costs the worker about a tenth of a core.
    static constexpr uint64_t capacity = 2048, publishJobs = 128, publishPixels = 16384;
    static constexpr unsigned spinMicroseconds = 20;
    static void pause() {
#if defined(__x86_64__) || defined(__i386__)
        __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(__arm__)
        __asm__ __volatile__("yield");
#endif
    }
    // A wait's i-th turn: a pause, and now and then the core to another thread.
    static void spin(unsigned i) {
        if (i & 1023) pause();
        else std::this_thread::yield();
    }
    // Hands the staged jobs to the worker, waking it if it sleeps, and takes back the results it has finished.
    void publish() {
        if (published != pushed) {
            imx1GraphicsWorkerStats.jobs.fetch_add(pushed - published, std::memory_order_relaxed);
            published = pushed;
            stagedPixels = 0;
            head.store(published, std::memory_order_seq_cst);
            wakeWorker();
        }
        collect();
    }
    void wakeWorker() {
        if (!sleeping.load(std::memory_order_seq_cst)) return;
        imx1GraphicsWorkerStats.wakes.fetch_add(1, std::memory_order_relaxed);
        { std::lock_guard<std::mutex> lock(mutex); }
        wake.notify_one();
    }
    // Takes back the results the worker has finished, in order, and clears the ranges once none is queued.
    void collect() {
        const uint64_t done = tail.load(std::memory_order_acquire);
        for (; applied < done; ++applied) {
            const Result& result = results[applied % capacity];
            memory->noteWrites(slotBanks[applied % capacity], result.first, result.end, result.writes);
        }
        if (applied == pushed) clearRanges();
    }
    static void runJob(const Job& job, Result& result) {
        if (job.transform) {
            Imx1GraphicsCommands::transformRows(job.fill, job.destination, job.from, job.origin);
            result.writes = uint64_t(job.fill.width) * job.fill.height;
            result.first = job.offset;
            result.end = job.transformEnd;
            return;
        }
        uint64_t writes = 0;
        uint32_t first = UINT32_MAX, end = 0;
        Imx1GraphicsCommands::fillKind<>(job.kinds, job.fill, job.destination, job.from, job.offset, writes, first, end);
        result.writes = writes;
        result.first = first;
        result.end = end;
    }
    void run() {
#if defined(__linux__)
        pthread_setname_np(pthread_self(), "FrondGfx");
#endif
        uint64_t done = 0;
        for (;;) {
            uint64_t last = head.load(std::memory_order_acquire);
            if (last == done) {
                // Spins for a while before sleeping, so a busy producer seldom has to wake it.
                const auto until = std::chrono::steady_clock::now() + std::chrono::microseconds(spinMicroseconds);
                for (unsigned i = 1; (last = head.load(std::memory_order_acquire)) == done; ++i) {
                    pause();
                    if (!(i & 255) && std::chrono::steady_clock::now() > until) break;
                }
                if (last == done) {
                    std::unique_lock<std::mutex> lock(mutex);
                    sleeping.store(true, std::memory_order_seq_cst);
                    wake.wait(lock, [&] {
                        return stopping || head.load(std::memory_order_seq_cst) != done;
                    });
                    sleeping.store(false, std::memory_order_relaxed);
                    if (stopping && head.load(std::memory_order_acquire) == done) return;
                    continue;
                }
            }
            while (holdForTests.load(std::memory_order_relaxed)) pause();
            const auto started = std::chrono::steady_clock::now();
            for (; done < last; ++done) {
                runJob(slots[done % capacity], results[done % capacity]);
                tail.store(done + 1, std::memory_order_release);
            }
            imx1GraphicsWorkerStats.busyNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - started).count()), std::memory_order_relaxed);
        }
    }
    std::vector<Job> slots;
    std::vector<Result> results;
    // Each slot's destination and source bank ranges, for drainFor (emu thread only).
    struct Span {
        uint64_t first = 0, end = 0, sourceFirst = 0, sourceEnd = 0;
        uint8_t bank = 0, sourceBank = 0;
    };
    std::array<Span, capacity> spans{};
    // Each slot's destination bank, for its noteWrites (emu thread only).
    std::array<uint8_t, capacity> slotBanks{};
    Imx1GraphicsMemory* memory = nullptr;
    // Emu thread: jobs written to slots (pushed), handed to the worker (published), results taken back (applied).
    uint64_t pushed = 0, published = 0, applied = 0, stagedPixels = 0;
    // head: jobs published (emu thread), tail: jobs run (worker). On cache lines of their own, as each is written by
    // one thread and read by the other.
    alignas(64) std::atomic<uint64_t> head{0};
    alignas(64) std::atomic<uint64_t> tail{0};
    alignas(64) std::atomic<bool> sleeping{false};
    bool stopping = false;
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
};
inline Imx1GraphicsWorker* Imx1GraphicsCommands::fillWorker(const Imx1GraphicsMemory& memory) {
    return static_cast<Imx1GraphicsWorker*>(memory.graphicsFence());
}
inline void Imx1GraphicsCommands::queueFill(Imx1GraphicsWorker& worker, const Fill& fill, const bool* kinds, bool transform,
                                            uint8_t* destination, const uint8_t* from, int64_t origin, unsigned bank,
                                            uint32_t offset, uint64_t length, unsigned sourceBank, uint32_t sourceOffset,
                                            uint64_t sourceLength) {
    auto& job = worker.next();
    // Copy-assigned, so the slot's pixel vector keeps its capacity.
    job.fill = fill;
    job.destination = destination;
    job.from = from;
    job.origin = origin;
    job.offset = offset;
    job.transform = transform;
    if (transform) job.transformEnd = uint32_t(offset + length);
    else std::memcpy(job.kinds, kinds, sizeof job.kinds);
    worker.push(bank, offset, offset + length, sourceBank, sourceOffset, sourceOffset + sourceLength,
                uint64_t(fill.width) * fill.height);
}
#if defined(__GLIBCXX__) && defined(__x86_64__)
static_assert(sizeof(Imx1GraphicsCommands) - Imx1GraphicsCommands::unsavedBytes == 10352, "update state() and stateVersion");
#endif
#endif
