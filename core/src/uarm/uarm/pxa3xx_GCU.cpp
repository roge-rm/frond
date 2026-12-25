#include "pxa3xx_GCU.h"

#include "cputil.h"
#include "mem.h"
#include "pxa3xx_Registers.h"
#include "pxa3xx_gcu_2d.h"
#include "pxa_IC.h"
#include "savestate/savestateAll.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
// GCCR
constexpr uint32_t destMode = 3, currentDest = 0xc, stop = 1u << 4, abortAll = 1u << 6, syncClear = 1u << 9,
                   errorEnable = 1u << 10;
constexpr uint32_t controlBits = 0x75f;
// GCISCR and GCIECR
constexpr uint32_t endOfBuffer = 1, instruction = 2, flip = 4, badOpcode = 8, badType = 0x10, executedAll = 0x20,
                   badFormat = 0x40, stopped = 0x80, interrupts = 0xff;
constexpr uint32_t masterAbort = 0xffffc, errorSkipped = 0xffffb, errorHeld = 0xffffa;
constexpr uint32_t rgba16 = 0xb;
// The top byte of a stretch, the one drawing instruction that can hang.
constexpr uint32_t stretchWord = 0x45;
// The LCD's branch, end of frame and real end of frame events in GC_WAIT.
constexpr uint32_t lcdEvents = 0x7fffe;
constexpr unsigned cpuEvent = 0, cameraEvent = 19, clearEvents = 31;
// ASSUMPTION: the manual has no timings, so an instruction takes two steps (four core clocks) a word, and drawing takes
// what pxa3xxGcu2d::Estimate gives.
constexpr uint32_t stepsPerWord = 2, clocksPerStep = 2;
// The error counter's clocks of system bus 2.
constexpr uint32_t errorClocks = 65536;
// Over the dearest instruction at 624 MHz with the memory at its slowest, and low enough for the board's 32 bit clocks.
constexpr uint32_t maxDelay = 1u << 30;

// Version 1 had no stalled flag or debt.
constexpr uint32_t chunkVersion = 2;

enum Opcode { batchStart, batchEnd, bufferInfo, loadRegister = 4, nop, bufferFlip, storeRegister, interrupt, waitEvent };

// The fewest and most words after the first, by opcode. No entry: reserved.
struct Words {
    uint8_t least = 0xff, most = 0;
};
constexpr std::array<Words, 32> controlWords{{
    {1, 1}, {0, 0}, {2, 2}, {}, {1, 2}, {0, 0}, {0, 0}, {1, 1}, {0, 0}, {0, 0},
}};
// Fill, chroma key, line, smooth line, (reserved, raises nothing), stretch, -, blend, scale, bias, rotate, raster op,
// pattern, decimate (the manual leaves its encoding out).
constexpr std::array<Words, 32> drawingWords{{
    {3, 5}, {6, 6}, {4, 6}, {5, 7}, {0, 15}, {8, 8}, {}, {7, 8}, {5, 6}, {5, 6}, {5, 5}, {7, 7}, {6, 6}, {0, 15},
}};

// Bit n: n bytes a pixel suits the format.
constexpr std::array<uint16_t, 12> formatSteps{{
    1u << 1, 1u << 2, 1u << 2, 1u << 2, 0x18, 0x18, 0x18, 0x18, 1u << 4, 1u << 4, 1u << 8, 1u << 8,
}};
}

Pxa3xxGcu::Pxa3xxGcu(ArmMem* memory, PxaIc* ic, Reschedule reschedule, const Pxa3xxRegisters& system)
    : memory(memory), ic(ic), reschedule(reschedule), system(system) {
    Reset();
    if (!memRegionAdd(memory, base, size, Transfer, this)) ERR("cannot map the PXA310 graphics controller");
}

Pxa3xxGcu::~Pxa3xxGcu() { memRegionRemove(memory, base, size, this); }

void Pxa3xxGcu::Reset() {
    control = status = interruptId = enable = nopId = 0;
    alphaSet = transparencySet = 0x10000;
    ring = {};
    batch = {};
    inBatch = busy = waiting = stalled = false;
    buffers.fill({});
    scratch.fill(0);
    badAddress.fill(0);
    packet.fill(0);
    have = delay = debt = latches = 0;
    running = false;
}

// Ends the CPU's batch when work starts. With work already under way the batch goes on, so its steps all count.
void Pxa3xxGcu::Update() {
    const bool started = !running;
    running = Runnable();
    if (started && running) reschedule.rescheduleCb(reschedule.ctx, RESCHEDULE_TASK_GRAPHICS);
}

bool Pxa3xxGcu::Runnable() const {
    if ((control & abortAll) || waiting || !system.ClockEnabled(clockLine) || system.Sleeping()) return false;
    return busy || (!(control & stop) && (inBatch || (ring.length && ring.head != ring.tail)));
}

uint32_t Pxa3xxGcu::StepsToDue() const {
    if (!Runnable()) return 0;
    return busy ? delay : 1;
}

void Pxa3xxGcu::Step(uint32_t steps) {
    if (!steps || !Runnable()) return;
    while (steps && Runnable()) {
        if (!busy) {
            --steps;
            Fetch();
        } else {
            const uint32_t taken = std::min(steps, delay);
            steps -= taken;
            delay -= taken;
            if (!delay) Execute();
        }
    }
    Settle();
    running = Runnable();
}

void Pxa3xxGcu::PowerChanged() {
    if (system.DeepSleeping()) {
        // The graphics controller has no power in D3 and S3.
        Reset();
    } else if (system.Sleeping() && busy && !waiting && !stalled && system.ClockEnabled(clockLine)) {
        // D1 and D2 let the instruction under way finish. Its time is still owed, or a guest going in and out of sleep
        // would draw for nothing.
        const uint32_t left = delay;
        Execute();
        debt = std::min(debt + left, maxDelay);
    }
    Settle();
    Update();
}

// The LCD's branch events come with its end of frame here, so a list waiting for either always goes on.
void Pxa3xxGcu::LcdFrame() { Latch(lcdEvents); }

void Pxa3xxGcu::Latch(uint32_t events) {
    if (control & syncClear) return;
    latches |= events;
    if (!waiting) return;
    const uint32_t event = 1u << (packet[0] >> 4 & 0x1f);
    if (!(latches & event)) return;
    latches &= ~event;
    Finish();
    Settle();
    Update();
}

// Raises the conditions that hold now, which come back after software clears them, and the interrupt line.
void Pxa3xxGcu::Settle() {
    if (ring.length) {
        // A list that ends one word short of the ring's end starts again at its base.
        if (ring.head == ring.tail && ring.tail == ring.base + ring.length - 4) {
            if (ring.executing == ring.head) ring.executing = ring.base;
            ring.head = ring.tail = ring.base;
        }
        if (ring.head == ring.tail) status |= endOfBuffer;
        if (ring.executing == ring.tail && (inBatch || !busy)) status |= executedAll;
    }
    if ((control & stop) && !busy) status |= stopped;
    pxaIcInt(ic, irq, status & enable);
}

// Nothing answers at address.
void Pxa3xxGcu::MasterAbort(uint32_t address) {
    nopId = masterAbort;
    badAddress[2] = address;
}

// A word of a list.
bool Pxa3xxGcu::Word(uint32_t address, uint32_t& value, Access kind) {
    if (pxa3xxGcu2d::Access(memory, address, 4, false, &value)) return true;
    MasterAbort(address);
    if (kind == Access::ring) ring.length = 0;
    else inBatch = false;
    return false;
}

void Pxa3xxGcu::Fetch() {
    do {
        if (!inBatch && ring.head == ring.tail) return;  // the rest of it isn't in the ring yet
        uint32_t& at = inBatch ? batch.next : ring.head;
        if (!Word(at, packet[have], inBatch ? Access::batch : Access::ring)) {
            have = 0;
            return;
        }
        ++have;
        at += 4;
        if (!inBatch && at == ring.base + ring.length) at = ring.base;
    } while (have <= (packet[0] & 0xf));
    busy = true;
    delay = std::min(have * stepsPerWord + DrawingSteps() + debt, maxDelay);
    debt = 0;
}

// Clocks of the system bus and the memory in the board's steps, at the clocks running now.
uint32_t Pxa3xxGcu::Steps(uint64_t busClocks, uint64_t memoryClocks) const {
    const auto clocks = system.RunningClocks();
    const uint64_t core = busClocks * clocks.core / clocks.bus + memoryClocks * clocks.core / clocks.memory;
    return std::min<uint64_t>(core / clocksPerStep, maxDelay);
}

uint32_t Pxa3xxGcu::ErrorSteps() const { return std::max(Steps(errorClocks, 0), 1u); }

void Pxa3xxGcu::Finish() {
    if (inBatch) batch.executing = batch.next;
    else ring.executing = ring.head;
    busy = waiting = stalled = false;
    have = delay = 0;
}

void Pxa3xxGcu::Unsupported(uint32_t word, const char* why) {
    const uint32_t opcode = 1u << (word >> 24 & 0x1f);
    auto& seen = reported[word >> 30 & 1];
    if (seen & opcode) return;
    seen |= opcode;
    std::fprintf(stderr, "PXA310 graphics: instruction 0x%08x %s\n", word, why);
}

void Pxa3xxGcu::Execute() {
    if (stalled) {
        // The error counter ran out. It counts again until software lets it skip the instruction.
        nopId = control & errorEnable ? errorSkipped : errorHeld;
        if (control & errorEnable) Finish();
        else delay = ErrorSteps();
        return;
    }
    const uint32_t word = packet[0], count = have - 1;
    const unsigned type = word >> 29, opcode = word >> 24 & 0x1f;
    if (type != 0 && type != 2) {
        // ASSUMPTION: the unit skips a bad instruction by its word count and carries on.
        status |= badType;
        Unsupported(word, "has no such type");
        Finish();
        return;
    }
    const Words words = (type ? drawingWords : controlWords)[opcode];
    if (words.least > words.most) {
        status |= badOpcode;
        Unsupported(word, "has no such opcode");
        Finish();
        return;
    }
    if (count < words.least || count > words.most) {
        Unsupported(word, "has the wrong length");
        Finish();
        return;
    }
    if (type) {
        // Only fills and lines carry a format of their own, with an immediate colour.
        const bool immediate = (opcode == 0 || opcode == 2 || opcode == 3) && (word & 0x10);
        if (immediate && (word >> 8 & 0xf) > rgba16) status |= badFormat;
        if (Draw()) Finish();
        return;
    }
    switch (opcode) {
        case batchStart: {
            const uint32_t start = packet[1] & ~7u;
            Finish();
            batch = {start, start, start};
            inBatch = true;
            return;
        }
        case batchEnd:
            Finish();
            inBatch = false;
            return;
        case waitEvent:
            Wait(word >> 4 & 0x1f);
            return;
        case bufferInfo: {
            const unsigned index = word >> 4 & 0x1f;
            if (index < 2 || (index >= 8 && index < 11)) {
                auto& buffer = buffers[index < 2 ? index + 3 : index - 8];
                buffer = {packet[1] & ~7u, packet[2] & 0xf, packet[2] >> 5 & 0x3fff, packet[2] >> 19 & 0xf};
                CheckBuffer(buffer);
            } else {
                Unsupported(word, "names a reserved buffer");
            }
            break;
        }
        case loadRegister:
        case storeRegister: Memory(opcode); break;
        case nop: nopId = word >> 4 & 0xfffff; break;
        case bufferFlip: {
            const unsigned mode = word >> 5 & 3;
            if (mode) control = (control & ~(destMode | currentDest)) | (mode == 1 ? 8 : mode == 2 ? 1 : 5);
            else if (control & destMode) control ^= 4;
            status |= flip;
            break;
        }
        case interrupt:
            interruptId = word & 0xfffff0;
            status |= instruction;
            break;
    }
    Finish();
}

void Pxa3xxGcu::Wait(unsigned event) {
    if (event == clearEvents) latches = 0;
    if (event > cameraEvent) {
        if (event != clearEvents) Unsupported(packet[0], "waits for a reserved event");
        Finish();
    } else if (latches & (1u << event)) {
        latches &= ~(1u << event);
        Finish();
    } else {
        waiting = true;
    }
}

pxa3xxGcu2d::Surface Pxa3xxGcu::SurfaceOf(unsigned index) const {
    const Buffer& buffer = buffers[index];
    return {buffer.base, buffer.step, buffer.stride, buffer.format};
}

unsigned Pxa3xxGcu::Destination() const { return std::min((control & currentDest) >> 2, 2u); }

uint32_t Pxa3xxGcu::DrawingSteps() const {
    if (packet[0] >> 29 != 2) return 0;
    const auto work = pxa3xxGcu2d::Estimate(SurfaceOf(Destination()), {SurfaceOf(3), SurfaceOf(4)}, packet.data(), have);
    return Steps(work.bus, work.memory);
}

// Draws the instruction. False if it ran out of source pixels and hangs.
bool Pxa3xxGcu::Draw() {
    using pxa3xxGcu2d::Result;
    const auto outcome = pxa3xxGcu2d::Draw(memory, SurfaceOf(Destination()), {SurfaceOf(3), SurfaceOf(4)},
                                          {alphaSet, transparencySet}, packet.data(), have, scratch.data());
    memoryWrites += outcome.wrote;
    switch (outcome.result) {
        case Result::drawn: break;
        case Result::badAddress: MasterAbort(outcome.address); break;
        case Result::sourceShort:
            stalled = true;
            delay = ErrorSteps();
            return false;
        case Result::malformed: Unsupported(packet[0], "has a wrong length or a reserved field"); break;
        case Result::unknown: Unsupported(packet[0], "isn't drawn, the manual doesn't give its layout"); break;
    }
    return true;
}

// Scratch registers to and from memory, or from the list.
void Pxa3xxGcu::Memory(unsigned opcode) {
    const uint32_t word = packet[0];
    uint32_t format = word >> 8 & 0xf;
    CheckFormat(format);
    if (word >> 23 & 1) {
        Unsupported(word, "names a reserved register");
        return;
    }
    const pxa3xxGcu2d::Defaults defaults{alphaSet, transparencySet};
    uint32_t* const pair = &scratch[2 * (word >> 20 & 7)];
    const unsigned bytes = pxa3xxGcu2d::PackedBytes(format);
    const uint32_t address = bytes == 8 ? packet[1] & ~7u : packet[1];
    uint64_t raw = 0;
    if (opcode == storeRegister) {
        raw = pxa3xxGcu2d::Reduce(format, pair[0] | uint64_t(pair[1]) << 32, defaults);
        if (pxa3xxGcu2d::Access(memory, address, bytes, true, &raw)) ++memoryWrites;
        else MasterAbort(address);
        return;
    }
    if (word & 0x10) {
        if (bytes == 8 && have < 3) {
            Unsupported(word, "has the wrong length");
            return;
        }
        raw = packet[1] | (bytes == 8 ? uint64_t(packet[2]) << 32 : 0);
    } else if (!pxa3xxGcu2d::Access(memory, address, bytes, false, &raw)) {
        MasterAbort(address);
        return;
    }
    const uint64_t pixel = pxa3xxGcu2d::Expand(format, raw, defaults);
    pair[0] = uint32_t(pixel);
    pair[1] = uint32_t(pixel >> 32);
}

void Pxa3xxGcu::CheckFormat(uint32_t& format) {
    if (format <= rgba16) return;
    format = rgba16;
    status |= badFormat;
}

void Pxa3xxGcu::CheckBuffer(Buffer& buffer) {
    CheckFormat(buffer.format);
    const uint32_t steps = formatSteps[buffer.format];
    if (steps & (1u << buffer.step)) return;
    buffer.step = 31 - __builtin_clz(steps);
    status |= badFormat;
}

bool Pxa3xxGcu::Transfer(void* self, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& gcu = *static_cast<Pxa3xxGcu*>(self);
    uint32_t value = 0;
    if (write && size == 4) std::memcpy(&value, buffer, 4);
    if (size != 4 || (address & 3) || !gcu.Register(address - base, write, value)) {
        // ASSUMPTION: the unit only notes a bad register access, the bus doesn't abort it.
        std::fprintf(stderr, "PXA310 graphics: bad register %s at 0x%08x\n", write ? "write" : "read", address);
        gcu.badAddress[0] = address;
        value = 0;
    }
    if (!write) {
        std::memset(buffer, 0, size);
        std::memcpy(buffer, &value, std::min<size_t>(size, 4));
    }
    if (gcu.waiting && (gcu.packet[0] >> 4 & 0x1f) == cpuEvent) gcu.Finish();
    gcu.Settle();
    gcu.Update();
    return true;
}

void Pxa3xxGcu::WriteControl(uint32_t value) {
    control = value & controlBits;
    const uint32_t mode = control & destMode;
    if (!mode) control = (control & ~currentDest) | 8;
    else if (mode == 1 && (control & 8)) control &= ~currentDest;
    if (control & syncClear) latches = 0;
    if (control & abortAll) {
        ring = {};
        inBatch = busy = waiting = stalled = false;
        have = delay = 0;
    }
}

bool Pxa3xxGcu::Register(uint32_t offset, bool write, uint32_t& value) {
    const auto plain = [&](uint32_t& reg, uint32_t mask) {
        if (write) reg = value & mask;
        else value = reg;
        return true;
    };
    const auto readOnly = [&](uint32_t reg) {
        if (!write) value = reg;
        return true;
    };
    if (offset >= 0x160 && offset < 0x1a0) return plain(scratch[(offset - 0x160) / 4], UINT32_MAX);
    if ((offset >= 0x60 && offset < 0x90) || (offset >= 0xe0 && offset < 0x100)) {
        auto& buffer = buffers[offset < 0x90 ? offset / 16 - 6 : offset / 16 - 11];
        switch (offset & 0xc) {
            case 0x0: plain(buffer.base, ~7u); break;
            case 0x4: plain(buffer.step, 0xf); break;
            case 0x8: plain(buffer.stride, 0x3fff); break;
            default: plain(buffer.format, 0xf); break;
        }
        if (write && ring.length) CheckBuffer(buffer);
        return true;
    }
    // The ring's registers can't be set during an abort.
    const bool held = write && (control & abortAll);
    switch (offset) {
        case 0x00:
            if (write) WriteControl(value);
            else value = control;
            return true;
        case 0x04:
            if (write) {
                status &= ~(value & interrupts);
                interruptId = value >> 8 & 0xfffff0;
            } else {
                value = status | interruptId << 8;
            }
            return true;
        case 0x08: return plain(enable, interrupts);
        case 0x0c: return plain(nopId, 0xfffff);
        case 0x10: return plain(alphaSet, 0x1ffff);
        case 0x14: return plain(transparencySet, 0x10001);
        case 0x20:
            if (held) return true;
            plain(ring.base, ~0xffu);
            if (write) {
                ring.head = ring.executing = ring.base;
                if (!busy && !inBatch) have = 0;
            }
            return true;
        case 0x24:
            if (held) return true;
            plain(ring.length, 0x3ff00);
            // Formats are only checked with a ring set up.
            if (write && ring.length)
                for (auto& buffer : buffers) CheckBuffer(buffer);
            return true;
        case 0x28: return readOnly(ring.head);
        case 0x2c: return held || plain(ring.tail, ~3u);
        case 0x30: return readOnly(ring.executing);
        case 0x40: return readOnly(batch.base);
        // Batches are read eight words at a time.
        case 0x44: return readOnly(batch.base + ((batch.next - batch.base + 31) & ~31u));
        case 0x48: return readOnly(batch.executing);
        // The manual calls these read-only, but HP's driver clears them.
        case 0x1e0:
        case 0x1e4:
        case 0x1e8: return plain(badAddress[(offset - 0x1e0) / 4], UINT32_MAX);
        default: return false;
    }
}

template <typename T>
void Pxa3xxGcu::DoSaveLoad(T& state, uint32_t version) {
    state.Do32(control).Do32(status).Do32(interruptId).Do32(enable).Do32(nopId).Do32(alphaSet).Do32(transparencySet)
        .Do32(ring.base).Do32(ring.length).Do32(ring.head).Do32(ring.tail).Do32(ring.executing)
        .Do32(batch.base).Do32(batch.next).Do32(batch.executing).DoBool(inBatch);
    for (auto& buffer : buffers) state.Do32(buffer.base).Do32(buffer.step).Do32(buffer.stride).Do32(buffer.format);
    for (auto& value : scratch) state.Do32(value);
    for (auto& value : badAddress) state.Do32(value);
    for (auto& value : packet) state.Do32(value);
    state.Do32(have).DoBool(busy).DoBool(waiting).Do32(delay).Do32(latches);
    if (version >= 2) state.DoBool(stalled).Do32(debt);
}

template <typename T>
void Pxa3xxGcu::Save(T& state) {
    SaveChunkHelper helper(*state.GetChunk(ChunkType::pxa3xxGcu, chunkVersion));
    DoSaveLoad(helper, chunkVersion);
}

void Pxa3xxGcu::Load(SavestateLoader<ChunkType>& loader) {
    Reset();
    // Sessions from before the unit was emulated load with it idle.
    if (!loader.HasChunk(ChunkType::pxa3xxGcu)) return;
    uint32_t version;
    auto* chunk = loader.GetChunkOrFail(ChunkType::pxa3xxGcu, chunkVersion, "PXA310 graphics controller", version);
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper, version);
    bool valid = have <= packet.size() && (!busy || (have && (waiting || delay))) && (!waiting || busy) &&
                 (!stalled || (busy && !waiting && packet[0] >> 24 == stretchWord)) && delay <= maxDelay &&
                 debt <= maxDelay && !(ring.length & ~0x3ff00u);
    if (have && have > (packet[0] & 0xf) + (busy ? 1 : 0)) valid = false;
    for (const auto& buffer : buffers) valid &= buffer.step < 16 && buffer.format < 16 && buffer.stride < 0x4000;
    if (!valid) loader.NotifyError();
    running = Runnable();
}

template void Pxa3xxGcu::Save(Savestate<ChunkType>&);
template void Pxa3xxGcu::Save(SavestateProbe<ChunkType>&);
