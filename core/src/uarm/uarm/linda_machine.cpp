#include "linda_machine.h"
#include "linda_doc_boot.h"
#include "linda_dataflash.h"
#include <optional>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

#include "CPU.h"
#include "i2s_resampler.h"
#include "linda_cable_uart.h"
#include "linda_infrared.h"
#include "linda_cmt.h"
#include "linda_dsp_diag.h"
#include "linda_mmc.h"
#include "RAM.h"
#include "mem.h"
#include "memory_buffer.h"
#include "nand.h"
#include "patch_dispatch.h"
#include "system_state.h"
#include "machine_state_archive.h"
#include "savestate/ChunkTypeUarm.h"
#include "savestate/savestateAll.h"
#include "sdcard.h"
#include "vSD.h"

namespace {
constexpr NandSpecs millenniumNandSpecs{528, 1024, 5, NAND_FLAG_SAMSUNG_ADDRESSED_VIA_AREAS,
                                       2, {0x98, 0x73}};

constexpr uint32_t norStride = 0x01000000;
constexpr uint32_t dramBase = 0x03000000;
constexpr uint32_t memoryController = 0x04000000;
constexpr uint32_t asicBase = 0x05000000;
constexpr uint32_t dspWindow = asicBase + 0x11000;
constexpr uint32_t docBase = 0x02000000;
constexpr uint32_t docAlias = 0x02400000;
constexpr uint32_t coreHz = 52'000'000;
constexpr uint32_t timerHz = 13'000'000;
constexpr uint32_t rtcHz = 32768;
constexpr uint32_t pcmBase = 0x0081124c;
constexpr uint32_t pcmEnd = pcmBase + 320;
constexpr uint32_t spiRxFifo = 0x0080b008;
constexpr uint32_t spiTxFifo = 0x0080b004;
constexpr uint32_t spiRxRequest = 0x100;
constexpr uint32_t spiTxRequest = 0x200;
constexpr uint64_t spiClocksPerByte = 8 * (coreHz / timerHz);
constexpr uint64_t noEvent = std::numeric_limits<uint64_t>::max();

struct LindaTimer {
    uint32_t mode = 0, status = 0, divisor = 1, initial = 0, reload = 0;
    uint64_t started = 0, expires = noEvent;

    uint32_t remaining(uint64_t now, uint32_t frequency) const {
        if (expires == noEvent) return initial;
        const uint64_t denominator = uint64_t(coreHz) * divisor;
        const uint64_t elapsed = (now - started) * frequency / denominator;
        return elapsed < initial ? uint32_t(initial - elapsed) : 0;
    }

    void arm(uint64_t now, uint32_t frequency) {
        started = now;
        if (!mode || !initial) {
            expires = noEvent;
            return;
        }
        const uint64_t counts = uint64_t(initial) * divisor;
        const uint64_t clocks = counts / frequency * coreHz +
                                (counts % frequency * coreHz + frequency - 1) / frequency;
        expires = clocks < noEvent - now ? now + clocks : noEvent;
    }

    void advance(uint64_t now, uint32_t frequency) {
        if (expires > now || expires == noEvent) return;
        const uint64_t boundary = expires;
        status = 1;
        initial = mode == 2 ? reload : 0;
        arm(boundary, frequency);
    }
};

enum class NorMode { array, identify, status, program, erase, configure };
struct NorBank {
    NorMode mode = NorMode::array;
    uint32_t eraseAddress = 0;
    uint16_t readConfiguration = 0;
    uint8_t status = 0x80;
};

uint32_t unpack(const void* buffer, unsigned size) {
    const auto* bytes = static_cast<const uint8_t*>(buffer);
    uint32_t value = 0;
    for (unsigned index = 0; index < size; ++index) value |= uint32_t(bytes[index]) << (8 * index);
    return value;
}

void pack(void* buffer, unsigned size, uint32_t value) {
    auto* bytes = static_cast<uint8_t*>(buffer);
    for (unsigned index = 0; index < size; ++index) bytes[index] = uint8_t(value >> (8 * index));
}
}  // namespace

struct LindaMachine::Hardware {
    Hardware(std::vector<uint8_t> bytes, Model model, Engine requested, DocBoot docBoot)
        : nor(std::move(bytes)),
          is9210i(model == Model::nokia9210i),
          engine(requested),
          mobileDoc(docBoot == DocBoot::mobile),
          inner(coreHz, [this](unsigned source, bool asserted) { setInterrupt(source, asserted); }),
          mmc(coreHz, [this](unsigned source, bool asserted) { setInterrupt(source, asserted); }),
          infrared(std::make_unique<LindaInfrared>(clocks,
              [this](unsigned source, bool asserted) { setInterrupt(source, asserted); })),
          cable(std::make_unique<LindaCableUart>(
              [this](unsigned source, bool asserted) { setInterrupt(source, asserted); })) {
        if (!is9210i)
            dataFlash.emplace(coreHz, [this](bool ready) { setInterrupt(51, ready); });
    }
    ~Hardware();

    bool init();
    template <class A> void archive(A& a, bool cardSwapped = false);
    template <class T> void Save(T& state) {
        cpuSave(processor, state);
        if (docNand) nandSave(docNand, state);
    }
    void Load(SavestateLoader<ChunkType>& loader) {
        cpuLoad(processor, loader);
        if (docNand) nandLoad(docNand, loader);
    }
    uint32_t idleClocks(uint32_t budget) const;
    template <bool tracing>
    uint32_t run(uint32_t limit, uint32_t stopPc, Trace trace, void* context);
    static bool accessNor(void* opaque, uint32_t address, uint_fast8_t size, bool write, void* data);
    static bool accessDoc(void* opaque, uint32_t address, uint_fast8_t size, bool write, void* data);
    static bool accessRegisters(void* opaque, uint32_t address, uint_fast8_t size, bool write, void* data);
    uint32_t registerRead(uint32_t address);
    void registerWrite(uint32_t address, uint32_t value, uint32_t mask);
    uint32_t timerRead(unsigned index, unsigned offset);
    void timerWrite(unsigned index, unsigned offset, uint32_t value);
    void updateTimers();
    void updateDma();
    void updatePcmDma();
    void setInterrupt(unsigned source, bool asserted);

    LindaCmt cmt;
    LindaDspDiagnostic dspDiagnostic;
    std::vector<uint8_t> nor;
    const bool is9210i;
    Engine engine;
    const bool mobileDoc;
    LindaDocBoot docBoot;
    LindaDocMillennium docMillennium;
    MemoryBuffer docPage{};
    std::vector<uint8_t> docRaw;
    NAND* docNand = nullptr;
    LindaInnerIo inner;
    lindaCover::Lid lid;
    bool lidPressed = false;
    LindaMmc mmc;
    uint64_t clocks = 0;
    std::unique_ptr<LindaInfrared> infrared;
    std::unique_ptr<LindaCableUart> cable;
    std::array<NorBank, 3> banks;
    std::array<uint32_t, 0x1000 / 4> memoryRegisters{};
    std::array<uint32_t, 0x40000 / 4> asicRegisters{};
    std::array<uint8_t, 0x2000> docRegisters{};
    std::array<uint8_t, 0x2000> docIpl{};
    std::array<LindaTimer, 6> timers;
    std::array<std::array<uint32_t, 2>, 2> masks{};
    std::array<uint32_t, 2> requests{};
    MemoryBuffer dram{}, sram{};
    ArmMem* mem = nullptr;
    ArmRam* dramMap = nullptr;
    ArmRam* dramMirror = nullptr;
    ArmRam* sramMap = nullptr;
    ArmCpu* processor = nullptr;
    PatchDispatch* patches = nullptr;
    SystemState* state = nullptr;
    uint64_t nextTimer = noEvent;
    Playback playback;
    AudioQueue* audioQueue = nullptr;
    AudioInputSource microphone{};
    bool microphoneFenced = false;
    uint64_t nextCapture = noEvent;
    PcmBlock pcm{};
    std::array<uint32_t, 4> pcmCursor{};
    uint64_t nextPlayback = noEvent;
    uint64_t nextPcmDma = noEvent;
    uint64_t nextSpiDma = noEvent;
    bool halted = false;
    bool irq = false;
    bool fiq = false;
    std::optional<LindaDataFlash> dataFlash;
};

#include "linda_state.inc"

LindaMachine::Hardware::~Hardware() {
    if (microphone.disarm) microphone.disarm(microphone.context);
    if (processor) cpuArm920Destroy(processor);
    if (patches) destroyPatchDispatch(patches);
    std::free(state);
    std::free(sramMap);
    std::free(dramMirror);
    std::free(dramMap);
    std::free(mem);
    if (docNand) nandDestroy(docNand);
    memoryBufferRelease(&docPage);
    memoryBufferRelease(&sram);
    memoryBufferRelease(&dram);
}

bool LindaMachine::Hardware::init() {
    const uint32_t capacity = is9210i ? 8u << 20 : 4u << 20;
    const unsigned bankCount = is9210i ? 2 : 3;
    if (mem || nor.size() != bankCount * capacity ||
        !memoryBufferAllocate(&dram, 8u << 20) || !memoryBufferAllocate(&sram, MEMORY_BUFFER_GRANULARITY))
        return false;
    std::memset(dram.buffer, 0, dram.size);
    std::memset(sram.buffer, 0, sram.size);
    docIpl.fill(0xff);
    if (is9210i && !mobileDoc) {
        if (!memoryBufferAllocate(&docPage, MEMORY_BUFFER_GRANULARITY)) return false;
        if (docRaw.empty()) docRaw.assign(LindaMachine::diskOnChipImageSize(), 0xff);
        // End the CPU batch when NAND becomes busy. idleClocks steps it until ready.
        const Reschedule scheduleNand{[](void* context, uint32_t) {
            auto* cpu = static_cast<Hardware*>(context)->processor;
            if (cpu && cpuCyclesInProgress(cpu)) cpuSetSlowPath(cpu, SLOW_PATH_REASON_RESCHEDULE);
        }, this};
        docNand = nandInit(docRaw.data(), &docPage, scheduleNand,
                           docRaw.size(), &millenniumNandSpecs, nullptr, nullptr);
        if (!docNand) return false;
    }

    mem = memInit();
    dramMap = ramInit(mem, nullptr, dramBase, dram.size, &dram, true);
    dramMirror = ramInit(mem, nullptr, dramBase + dram.size, dram.size, &dram, false);
    sramMap = ramInit(mem, nullptr, dspWindow, 0x1000, &sram, false);
    if (!dramMap || !dramMirror || !sramMap) return false;
    ramSetNoFramebuffer(dramMap);
    ramSetNoFramebuffer(dramMirror);
    ramSetNoFramebuffer(sramMap);
    for (unsigned bank = 0; bank < bankCount; ++bank) {
        if (!memRegionAdd(mem, bank * norStride, norStride, accessNor, this)) return false;
    }
    if (is9210i && (!memRegionAdd(mem, docBase, 0x4000, accessDoc, this) ||
                    !memRegionAdd(mem, docAlias, 0x4000, accessDoc, this))) return false;
    if (!memRegionAdd(mem, memoryController, 0x1000, accessRegisters, this) ||
        !memRegionAdd(mem, asicBase, 0x11000, accessRegisters, this) ||
        !memRegionAdd(mem, dspWindow + 0x1000, 0x2e000, accessRegisters, this)) return false;

    patches = initPatchDispatch();
    state = createSystemState();
    processor = cpuInit(0, mem, ARM_MEMORY_SYSTEM_MMU, false, false, -1,
                        0x54029252, 0x0514a1da, patches, nullptr, state,
                        ArmCpuModel::arm925t, false, CpuDelayProfile::common, false);
    if (!processor) return false;
    cpuSetAbortLogLimit(processor, true);
    patchDispatchSetCpu(patches, processor);
    return engine == Engine::exact || cpuArm925EnableJit(processor);
}

bool LindaMachine::Hardware::accessNor(void* opaque, uint32_t address, uint_fast8_t size,
                                      bool write, void* data) {
    auto& hw = *static_cast<Hardware*>(opaque);
    const uint32_t capacity = hw.is9210i ? 8u << 20 : 4u << 20;
    const unsigned index = address / norStride;
    const uint32_t offset = address & (capacity - 1);
    auto& bank = hw.banks[index];
    auto* bytes = hw.nor.data() + index * capacity;
    if (size > capacity - offset) return false;
    if (!write) {
        if (bank.mode == NorMode::array) {
            std::memcpy(data, bytes + offset, size);
            return true;
        }
        auto* output = static_cast<uint8_t*>(data);
        const uint32_t identification = hw.is9210i ? 0x88640089 : 0x88960089;
        for (unsigned byte = 0; byte < size; ++byte) {
            const uint32_t lane = offset + byte;
            output[byte] = bank.mode == NorMode::identify
                               ? (lane < 4 ? uint8_t(identification >> (8 * lane)) : 0)
                               : ((lane & 1) ? 0 : bank.status);
        }
        return true;
    }

    const auto* input = static_cast<const uint8_t*>(data);
    if (bank.mode == NorMode::program) {
        for (unsigned byte = 0; byte < size; ++byte) {
            if (input[byte] & ~bytes[offset + byte]) bank.status |= 0x10;
            bytes[offset + byte] &= input[byte];
        }
        bank.mode = NorMode::status;
        return true;
    }

    const uint8_t command = input[0];
    if (bank.mode == NorMode::configure) {
        if (command == 3) {
            // The synchronous read configuration comes from the word address.
            bank.readConfiguration = uint16_t(offset >> 1);
            bank.mode = NorMode::array;
        } else {
            bank.status |= 0x30;
            bank.mode = NorMode::status;
        }
        return true;
    }
    if (bank.mode == NorMode::erase && command == 0xd0) {
        constexpr uint32_t eraseBytes = 0x20000;
        if ((offset / eraseBytes) == (bank.eraseAddress / eraseBytes))
            std::fill_n(bytes + (offset & ~(eraseBytes - 1)), eraseBytes, uint8_t{0xff});
        else
            bank.status |= 0x30;
        bank.mode = NorMode::status;
        return true;
    }
    switch (command) {
        case 0x90: bank.mode = NorMode::identify; break;
        case 0xff: bank.mode = NorMode::array; break;
        case 0x40: bank.mode = NorMode::program; break;
        case 0x60: bank.mode = NorMode::configure; break;
        case 0x20:
            bank.eraseAddress = offset;
            bank.mode = NorMode::erase;
            break;
        case 0x50:
            bank.status = 0x80;
            bank.mode = NorMode::status;
            break;
        case 0x70: case 0xb0: bank.mode = NorMode::status; break;
        default: return false;
    }
    return true;
}

bool LindaMachine::Hardware::accessDoc(void* opaque, uint32_t address, uint_fast8_t size,
                                      bool write, void* data) {
    if (size != 1 && size != 2 && size != 4) return false;
    auto& hw = *static_cast<Hardware*>(opaque);
    const unsigned offset = address & 0x3fff;
    if (hw.mobileDoc) {
        if (size != 1) return false;
        auto& byte = *static_cast<uint8_t*>(data);
        if (write) return hw.docBoot.WriteByte(offset, byte);
        const auto value = hw.docBoot.ReadByte(offset);
        if (!value) return false;
        byte = *value;
        return true;
    }
    if (size > 0x4000 - offset || (offset < 0x2000 && size > 0x2000 - offset)) return false;
    if (write) {
        if (hw.docMillennium.WriteByte(offset, uint8_t(unpack(data, size)), hw.docNand))
            return true;
    } else if (const auto value = hw.docMillennium.ReadByte(offset, hw.docNand)) {
        if (size == 1) *static_cast<uint8_t*>(data) = *value;
        else pack(data, size, *value);
        return true;
    }
    if (offset < 0x2000) {
        if (!write) std::memcpy(data, hw.docIpl.data() + offset, size);
        else if (hw.docRegisters[0x70] & 4)
            std::memcpy(hw.docIpl.data() + offset, data, size);
        return true;
    }
    const unsigned reg = offset - 0x2000;
    if (write) {
        hw.docRegisters[reg] = uint8_t(unpack(data, size));
    } else {
        // The Millennium controller drives the low byte of the bus.
        pack(data, size, reg == 0 ? 0x30 : hw.docRegisters[reg]);
    }
    return true;
}

bool LindaMachine::Hardware::accessRegisters(void* opaque, uint32_t address, uint_fast8_t size,
                                            bool write, void* data) {
    if ((size != 1 && size != 2 && size != 4) || (address & 3) + size > 4) return false;
    auto& hw = *static_cast<Hardware*>(opaque);
    // A register can change an interrupt or deadline. Charge the preceding instructions first.
    const auto progress = hw.processor ? cpuCyclesInProgress(hw.processor) : 0;
    struct RestoreClock {
        uint64_t& clock;
        uint64_t start;
        ~RestoreClock() { clock = start; }
    } restore{hw.clocks, hw.clocks};
    if (progress) {
        hw.clocks += progress - 1;
        cpuSetSlowPath(hw.processor, SLOW_PATH_REASON_RESCHEDULE);
    }
    if (address >= asicBase + 0xa000 && address <= asicBase + 0xa024) {
        hw.mmc.advance(hw.clocks);
        uint32_t value = write ? unpack(data, size) : 0;
        if (!hw.mmc.access(address - asicBase - 0xa000, size, write, value)) return false;
        if (!write) pack(data, size, value);
        return true;
    }
    const unsigned shift = (address & 3) * 8;
    if (write) {
        const uint32_t mask = (size == 4 ? UINT32_MAX : (1u << (size * 8)) - 1) << shift;
        hw.registerWrite(address & ~3u, unpack(data, size) << shift, mask);
    } else {
        pack(data, size, hw.registerRead(address & ~3u) >> shift);
    }
    return true;
}

void LindaMachine::Hardware::setInterrupt(unsigned source, bool asserted) {
    const uint32_t bit = 1u << (source % 32);
    auto& pending = requests[source / 32];
    if (asserted) pending |= bit;
    else pending &= ~bit;
}

uint32_t LindaMachine::Hardware::timerRead(unsigned index, unsigned offset) {
    const auto& timer = timers[index];
    switch (offset) {
        case 4: return timer.mode;
        case 8: return timer.status;
        case 0x0c: return timer.divisor;
        case 0x10: return timer.remaining(clocks, index == 5 ? rtcHz : timerHz);
        case 0x18: return timer.reload;
        default: return 0;
    }
}

void LindaMachine::Hardware::timerWrite(unsigned index, unsigned offset, uint32_t value) {
    auto& timer = timers[index];
    const uint32_t frequency = index == 5 ? rtcHz : timerHz;
    switch (offset) {
        case 4:
            timer.initial = timer.remaining(clocks, frequency);
            timer.mode = value & 3;
            break;
        case 8:
            timer.status = value & 1;
            break;
        case 0x0c:
            timer.initial = timer.remaining(clocks, frequency);
            timer.divisor = std::max(1u, value & 0xffff);
            break;
        case 0x10:
            timer.initial = value;
            break;
        case 0x14:
            timer.initial = timer.remaining(clocks, frequency) + value;
            if (index == 5) setInterrupt(56, true);
            break;
        case 0x18:
            timer.reload = value;
            break;
        default: return;
    }
    if (offset != 8 && offset != 0x18) timer.arm(clocks, frequency);
    updateTimers();
}

void LindaMachine::Hardware::updateTimers() {
    nextTimer = noEvent;
    for (unsigned index = 0; index < timers.size(); ++index) {
        auto& timer = timers[index];
        timer.advance(clocks, index == 5 ? rtcHz : timerHz);
        setInterrupt(index == 5 ? 55 : index, timer.status != 0);
        nextTimer = std::min(nextTimer, timer.expires);
    }
}

void LindaMachine::Hardware::updatePcmDma() {
    nextPcmDma = noEvent;
    for (unsigned channel = 0; channel < 4; ++channel) {
        auto* regs = &asicRegisters[(0x9000 + 0x40 * channel) / 4];
        if (regs[0x08 / 4] != 1) continue;
        auto& source = regs[0x14 / 4];
        auto& target = regs[0x20 / 4];
        auto& remaining = regs[0x2c / 4];
        auto& cursor = pcmCursor[channel];
        if (target != cursor) cursor = 0;
        const bool play = target >= pcmBase && target < pcmEnd;
        const auto dsp = play ? target : source;
        if (dsp < pcmBase || dsp >= pcmEnd) continue;
        const auto ram = play ? source : target;

        // The driver splits at RAM page boundaries and counts words minus one.
        // Use one clock per word until the bus timing is known.
        uint32_t word = 0;
        const auto shared = asicBase + (dsp - 0x00800000);
        const bool moved = !((ram | dsp) & 3) && ram < dram.size &&
                           remaining < (pcmEnd - dsp) / 4 && remaining < (dram.size - ram) / 4 &&
                           memAccess(mem, play ? dramBase + ram : shared, 4, false, &word) &&
                           memAccess(mem, play ? shared : dramBase + ram, 4, true, &word);
        if (moved) {
            if (play && (target == pcmBase || target == cursor)) cursor = target + 4;
            source += 4;
            target += 4;
            if (remaining) {
                --remaining;
                nextPcmDma = clocks + 1;
                continue;
            }
        }
        if (!moved) cursor = 0;
        if (cursor == pcmEnd) {
            cursor = 0;
            // The guest can reuse the shared buffer after the mailbox interrupt.
            const auto* bytes = sram.buffer + (pcmBase & 0xfff);
            for (unsigned i = 0; i < pcm.size(); ++i)
                pcm[i] = int16_t(bytes[2 * i] | (bytes[2 * i + 1] << 8));
            nextPlayback = clocks + coreHz / 50;
        }
        regs[0x08 / 4] = 0;
        regs[0x10 / 4] = moved ? 1 : 2;
        setInterrupt(5 + channel, true);
    }
}

void LindaMachine::Hardware::updateDma() {
    mmc.advance(clocks);
    const bool spiReady = dataFlash && clocks >= nextSpiDma;
    if (spiReady) nextSpiDma = noEvent;

    constexpr uint32_t mmcFifo = 0x0080a024;
    for (unsigned channel = 0; channel < 4; ++channel) {
        auto* regs = &asicRegisters[(0x9000 + 0x40 * channel) / 4];
        if (!(regs[0x08 / 4] & 2)) continue;
        const uint32_t selection = asicRegisters[(0x4004 + 8 * channel) / 4];
        const bool mmcTransmit = regs[0x20 / 4] == mmcFifo && selection == 0x400;
        const bool mmcReceive = regs[0x14 / 4] == mmcFifo && selection == 0x400;
        const bool spiTransmit = regs[0x20 / 4] == spiTxFifo && selection == spiTxRequest;
        const bool spiReceive = regs[0x14 / 4] == spiRxFifo && selection == spiRxRequest;
        const bool spi = spiReady && (spiTransmit || spiReceive);
        if (!spi && (!(mmcTransmit || mmcReceive) || !mmc.dmaReady(mmcTransmit))) continue;

        const bool transmit = mmcTransmit || spiTransmit;
        auto& memoryAddress = regs[transmit ? 0x14 / 4 : 0x20 / 4];
        // EpBus splits a sector at page boundaries. DMA counts bytes minus one.
        const uint32_t physical = dramBase + memoryAddress;
        uint8_t byte = 0;
        bool moved = memoryAddress < dram.size;
        if (moved && transmit) moved = memAccess(mem, physical, 1, false, &byte);
        if (moved) {
            if (!spi) moved = mmc.transferDma(transmit, byte);
            else if (transmit) dataFlash->spiWrite(byte, clocks);
            else byte = dataFlash->spiRead(clocks);
        }
        if (moved && !transmit) moved = memAccess(mem, physical, 1, true, &byte);
        if (moved) ++memoryAddress;
        auto& remaining = regs[0x2c / 4];
        if (moved && remaining) {
            --remaining;
            if (spi) nextSpiDma = clocks + spiClocksPerByte;
        } else {
            regs[0x08 / 4] = 0;
            regs[0x10 / 4] = moved ? 1 : 2;
            setInterrupt(5 + channel, true);
        }
    }
}

uint32_t LindaMachine::Hardware::registerRead(uint32_t address) {
    if (address < asicBase) {
        const uint32_t offset = address - memoryController;
        if (offset >= 0x20 && offset <= 0x58) return inner.readLcd(offset);
        return memoryRegisters[offset / 4];
    }

    const uint32_t offset = address - asicBase;
    if (offset >= LindaCmt::firstRegister && offset <= LindaCmt::lastRegister) {
        return cmt.read(offset - LindaCmt::firstRegister, clocks);
    }
    if (offset >= 0x13000 && offset <= 0x13028) return inner.readKeys(offset - 0x13000);
    if (offset >= 0xc044 && offset <= 0xc064) {
        cable->advance(clocks);
        return cable->read(offset);
    }
    if (offset >= 0xc004 && offset <= 0xc020) {
        return infrared->read(offset);
    }
    if (offset >= 0x5000 && offset < 0x6040) {
        const unsigned bank = offset >= 0x6000;
        const unsigned group = (offset & 0x20) != 0;
        const uint32_t pending = requests[group] & masks[bank][group];
        switch (offset & 0xfdf) {
            case 4: return masks[bank][group];
            case 0x10: return pending;
            case 0x14: return pending ? 32 - __builtin_clz(pending) : 0;
            default: break;
        }
    }
    if (offset >= 0x7000 && offset < 0x70a0)
        return timerRead((offset - 0x7000) / 0x20, offset & 0x1f);
    if (offset >= 0x16000 && offset < 0x16020)
        return timerRead(5, offset & 0x1f);
    switch (offset) {
        case 0x3000:
            return (1u << 14) | (asicRegisters[0x2000 / 4] & (1u << 11)) |
                   (mmc.doorOpen() ? 1u << 10 : 0) | lid.input();
        case 0x3004: return (requests[1] >> (55 - 32)) << 19;
        case 0x8004: case 0x8008: return cable->portBInputs(asicRegisters[0x8008 / 4]);
        case 0xb008: return dataFlash ? dataFlash->spiRead(clocks) : 0xff;
        case 0xb010: return 0;
        case 0xb014: return 1;
        default: return asicRegisters[offset / 4];
    }
}

void LindaMachine::Hardware::registerWrite(uint32_t address, uint32_t value, uint32_t mask) {
    if (address < asicBase) {
        const uint32_t offset = address - memoryController;
        if (offset >= 0x20 && offset <= 0x58) {
            inner.advance(clocks);
            inner.writeLcd(offset, value, mask);
            return;
        }
        auto& entry = memoryRegisters[offset / 4];
        entry = (entry & ~mask) | value;
        return;
    }

    const uint32_t offset = address - asicBase;
    if (offset == 0x10000 && (value & 4)) {
        dspDiagnostic.signalMailbox(clocks);
        // Recorder selects 0x34 in the DSP mode word and clears it on Pause.
        if (cmt.dspRunning() && sram.buffer[0xe0] == 1 && !sram.buffer[0xe1]) {
            if (sram.buffer[0xba] != 0x34) nextCapture = noEvent;
            else if (nextCapture == noEvent) nextCapture = clocks + coreHz / 50;
        }
    }
    if (offset >= LindaCmt::firstRegister && offset <= LindaCmt::lastRegister) {
        cmt.write(offset - LindaCmt::firstRegister, value, mask, clocks);
        if (offset == LindaCmt::firstRegister + 8) {
            dspDiagnostic.setRunning(cmt.dspRunning(), sram.buffer, clocks);
            if (!cmt.dspRunning()) {
                nextCapture = nextPlayback = noEvent;
                pcmCursor.fill(0);
            }
        }
        if (offset == LindaCmt::firstRegister + 0x20 && (value & 2))
            dspDiagnostic.signalRing(clocks);
        return;
    }
    if (offset >= 0x13000 && offset <= 0x13028) {
        inner.writeKeys(offset - 0x13000, value, mask);
        return;
    }
    if (offset >= 0x5000 && offset < 0x6040) {
        const unsigned bank = offset >= 0x6000;
        const unsigned group = (offset & 0x20) != 0;
        auto& enabled = masks[bank][group];
        switch (offset & 0xfdf) {
            case 4: enabled = ((enabled & ~mask) | value) & (group ? 0x1ffffff : UINT32_MAX); return;
            case 8: enabled |= value & (group ? 0x1ffffff : UINT32_MAX); return;
            case 0x0c: enabled &= ~value; return;
            default: break;
        }
    }
    if (offset >= 0x7000 && offset < 0x70a0) {
        timerWrite((offset - 0x7000) / 0x20, offset & 0x1f, value);
        return;
    }
    if (offset >= 0x16000 && offset < 0x16020) {
        timerWrite(5, offset & 0x1f, value);
        return;
    }

    if (offset >= 0xc044 && offset <= 0xc064) {
        cable->advance(clocks);
        cable->write(offset, value, mask);
        return;
    }
    if (offset >= 0xc004 && offset <= 0xc020) {
        infrared->write(offset, value, mask);
        return;
    }
    if (offset >= 0x9000 && offset < 0x9100) {
        const unsigned channel = (offset - 0x9000) / 0x40;
        if ((offset & 0x3f) == 0x10) setInterrupt(5 + channel, false);
        if ((offset & 0x3f) == 8 && (mask & 1)) {
            // A page split reprograms an idle channel. Cancelling a live transfer drops the prefix.
            if (asicRegisters[offset / 4] & 1) pcmCursor[channel] = 0;
            if (value & 1) nextPcmDma = clocks + 1;
        }
        if ((offset & 0x3f) == 8 && (mask & value & 2)) {
            const uint32_t selection = asicRegisters[(0x4004 + 8 * channel) / 4];
            if (dataFlash && (selection == spiRxRequest || selection == spiTxRequest))
                nextSpiDma = std::min(nextSpiDma, clocks + spiClocksPerByte);
        }
    }
    if (offset >= 0x2000 && offset <= 0x2028) {
        const unsigned field = offset & 0xf;
        auto& latch = asicRegisters[(offset & ~0xfu) / 4];
        // The power handler pulses Port B bit 0 to wait for an enabled interrupt.
        if (offset == 0x2018 && (latch & value & 1)) halted = true;
        if (field == 0) latch = (latch & ~mask) | value;
        else if (field == 4) latch |= value;
        else if (field == 8) latch &= ~value;
        if ((offset & ~0xfu) == 0x2010 && (value & 0x40 || field == 0)) {
            mmc.advance(clocks);
            mmc.power(latch & 0x40);
        }
        if ((offset & ~0xfu) == 0x2020) infrared->pins(asicRegisters[0x8008 / 4], latch);
        return;
    }
    if (offset == 0x800c || offset == 0x8010) {
        auto& latch = asicRegisters[0x8008 / 4];
        if (offset == 0x800c) latch |= value;
        else latch &= ~value;
        infrared->pins(latch, asicRegisters[0x2020 / 4]);
        return;
    }
    if (dataFlash) {
        if (offset == 0xb00c) dataFlash->select(value == 0, clocks);
        if (offset == 0xb004) dataFlash->spiWrite(uint8_t(value), clocks);
    }
    auto& entry = asicRegisters[offset / 4];
    entry = (entry & ~mask) | value;
}

uint32_t LindaMachine::Hardware::idleClocks(uint32_t budget) const {
    if (dspDiagnostic.active() || (docNand && !nandIsReady(docNand))) return 1;

    const auto next = std::min({cmt.nextEvent(), nextTimer, inner.nextFrameClock(), mmc.nextEvent(),
                                nextCapture, nextPlayback, nextPcmDma, nextSpiDma,
                                infrared->nextEvent(), cable->nextEvent(),
                                dataFlash ? dataFlash->nextEvent() : noEvent});
    return next <= clocks ? 1 : uint32_t(std::min<uint64_t>(budget, next - clocks));
}

template <bool tracing>
uint32_t LindaMachine::Hardware::run(uint32_t limit, uint32_t stopPc, Trace trace, void* context) {
    if (!processor) return 0;
    uint32_t steps = 0;
    while (steps < limit && cpuGetRegisters(processor)[15] != stopPc) {
        if (clocks >= nextTimer) updateTimers();
        if (docNand && !nandIsReady(docNand)) nandPeriodic(docNand);
        if (clocks >= inner.nextFrameClock()) inner.advance(clocks);
        if (clocks >= mmc.nextEvent()) mmc.advance(clocks);
        if (dataFlash && clocks >= dataFlash->nextEvent()) dataFlash->advance(clocks);
        if (clocks >= nextCapture) {
            nextCapture = clocks + coreHz / 50;
            // Capture and playback share one block and mailbox. Drop a missed capture period.
            if (nextPlayback == noEvent && nextPcmDma == noEvent &&
                !sram.buffer[0xde] && !sram.buffer[0xdf] &&
                std::all_of(pcmCursor.begin(), pcmCursor.end(), [](uint32_t pos) { return !pos; })) {
                auto* bytes = sram.buffer + (pcmBase & 0xfff);
                for (unsigned i = 0; i < pcm.size(); ++i) {
                    const uint16_t sample = microphone.pull && !microphoneFenced
                        ? microphone.pull(microphone.context, AudioInputRoute::internalMic, 8000, 1) : 0;
                    bytes[2 * i] = uint8_t(sample);
                    bytes[2 * i + 1] = uint8_t(sample >> 8);
                }
                sram.buffer[0xde] = 1;
                cmt.dspMailboxReady();
            }
        }
        if (clocks >= nextPlayback) {
            nextPlayback = noEvent;
            if (audioQueue) {
                // Each complete block spans exactly 882 host frames.
                I2sResampler resampler;
                resampler.SetRate(576000, 72);
                audioQueueMark(audioQueue, uint64_t(__uint128_t(clocks - coreHz / 50) * 1000000000 / coreHz));
                for (auto sample : pcm) resampler.Push(audioQueue, sample, sample);
            }
            if (playback) playback(pcm);
            // Enos consumes one block on DSP mailbox event 2.
            sram.buffer[0xde] = 2;
            sram.buffer[0xdf] = 0;
            cmt.dspMailboxReady();
        }
        if (clocks >= nextPcmDma) updatePcmDma();
        if (clocks >= nextSpiDma || mmc.dmaReady(true) || mmc.dmaReady(false)) updateDma();
        if (clocks >= infrared->nextEvent()) infrared->advance();
        if (clocks >= cable->nextEvent() || cable->ReceiverEnabled()) cable->advance(clocks);
        cmt.advance(clocks);
        if (dspDiagnostic.active()) {
            dspDiagnostic.advance(clocks);
            if (dspDiagnostic.takeMailboxIrq()) cmt.dspMailboxReady();
            if (dspDiagnostic.takeRingFiq()) cmt.dspRingReady();
        }
        setInterrupt(33, cmt.irq());
        setInterrupt(34, cmt.fiq());
        const bool newIrq = (masks[0][0] & requests[0]) || (masks[0][1] & requests[1]);
        const bool newFiq = (masks[1][0] & requests[0]) || (masks[1][1] & requests[1]);
        if (newIrq != irq) cpuIrq(processor, false, irq = newIrq);
        if (newFiq != fiq) cpuIrq(processor, true, fiq = newFiq);
        if (halted && !irq && !fiq) {
            const auto idle = idleClocks(limit - steps);
            clocks += idle;
            steps += idle;
            continue;
        }
        halted = false;
        if constexpr (tracing) trace(processor, clocks, context);
        // A trace or a requested PC needs an instruction boundary on every pass.
        const bool batch = !tracing && stopPc == UINT32_MAX && !mmc.dmaReady(true) && !mmc.dmaReady(false);
        const uint32_t budget = batch ? idleClocks(std::min<uint32_t>(limit - steps, 4096)) : 1;
        const uint32_t ran = cpuCycleAnyKind(processor, budget);
        clocks += ran;
        steps += batch && ran ? std::min(ran, limit - steps) : 1;
    }
    return steps;
}

LindaMachine::LindaMachine(std::vector<uint8_t> nor, Model model, Engine engine, DocBoot docBoot)
    : hardware(std::make_unique<Hardware>(std::move(nor), model, engine, docBoot)) {}
LindaMachine::~LindaMachine() = default;

bool LindaMachine::init() {
    if (!hardware->init()) return false;
    // With the door closed, EpBus tries to mount even an empty slot.
    setMmcDoorOpen(!mmcInserted());
    return true;
}

void LindaMachine::replaceHardware(std::unique_ptr<Hardware> next) {
    auto& old = *hardware;
    next->playback = std::move(old.playback);
    next->audioQueue = old.audioQueue;
    next->microphone = std::exchange(old.microphone, AudioInputSource{});
    next->microphoneFenced = old.microphoneFenced;

    // Clients keep references to the ports. Move the new registers and clock into those objects.
    auto& cable = *old.cable;
    if (cable.readPeer) {
        next->cable->Attach(cable.readPeer, cable.writePeer, cable.peerPending, cable.detachedPeer, cable.peer);
        next->cable->SetInputs(cable.inputs);
    }
    next->cable->disabled = cable.disabled + 1;
    next->infrared->peer = old.infrared->peer;
    *old.cable = std::move(*next->cable);
    *old.infrared = std::move(*next->infrared);
    next->cable.swap(old.cable);
    next->infrared.swap(old.infrared);
    hardware.swap(next);
    auto& peer = hardware->infrared->peer;
    if (peer.modeChanged) peer.modeChanged(peer.context);
}

bool LindaMachine::restart() {
    auto& old = *hardware;
    if (!old.processor || (old.dataFlash && !old.dataFlash->ready()) ||
        (old.docNand && !nandIsReady(old.docNand))) return false;
    auto next = std::make_unique<Hardware>(old.nor, old.is9210i ? Model::nokia9210i : Model::nokia9210,
        old.engine, old.mobileDoc ? DocBoot::mobile : DocBoot::millennium);
    if (old.dataFlash && !next->dataFlash->loadRaw(old.dataFlash->rawImage())) return false;
    next->docRaw = old.docRaw;
    if (!next->init()) return false;
    if (old.mmc.card && (!mmcInserted() || !next->mmc.mount(old.mmc.writeProtected))) return false;
    next->mmc.setDoorOpen(old.mmc.doorOpen());
    next->cmt.setPowerInputs(old.cmt.power);
    const bool closed = lidClosed();
    replaceHardware(std::move(next));
    setLidClosed(closed);
    return true;
}

const std::vector<uint8_t>& LindaMachine::norImage() const { return hardware->nor; }
bool LindaMachine::storageReady() const {
    if (hardware->dataFlash) return hardware->dataFlash->ready();
    return hardware->docNand && nandIsReady(hardware->docNand);
}
bool LindaMachine::loadDataFlash(const std::vector<uint8_t>& raw) {
    return !hardware->processor && hardware->dataFlash && hardware->dataFlash->loadRaw(raw);
}
const std::vector<uint8_t>* LindaMachine::dataFlashImage() const {
    const auto& flash = hardware->dataFlash;
    if (!flash || !flash->ready()) return nullptr;
    return &flash->rawImage();
}
std::size_t LindaMachine::diskOnChipImageSize() {
    const auto& specs = millenniumNandSpecs;
    return (std::size_t(specs.bytesPerPage) * specs.blocksPerDevice) << specs.pagesPerBlockLg2;
}
bool LindaMachine::loadDiskOnChip(std::vector<uint8_t> raw) {
    if (hardware->docNand || !hardware->is9210i || hardware->mobileDoc ||
        raw.size() != diskOnChipImageSize())
        return false;

    hardware->docRaw = std::move(raw);
    return true;
}
const std::vector<uint8_t>& LindaMachine::diskOnChipImage() const { return hardware->docRaw; }
uint32_t LindaMachine::run(uint32_t limit, uint32_t stopPc) {
    return hardware->run<false>(limit, stopPc, nullptr, nullptr);
}
uint32_t LindaMachine::runWithTrace(uint32_t limit, uint32_t stopPc, Trace trace, void* context) {
    return trace ? hardware->run<true>(limit, stopPc, trace, context) : run(limit, stopPc);
}
ArmCpu* LindaMachine::cpu() const { return hardware->processor; }
uint64_t LindaMachine::elapsed() const { return hardware->clocks; }

bool LindaMachine::dspDiagnosticChecksum(uint32_t& value) const {
    if (!hardware->dspDiagnostic.checksumReady()) return false;
    value = hardware->dspDiagnostic.checksum();
    return true;
}
void LindaMachine::setMicrophoneSource(const AudioInputSource* source) {
    auto& input = hardware->microphone;
    if (input.disarm) input.disarm(input.context);
    input = source ? *source : AudioInputSource{};
}

void LindaMachine::setMicrophoneFenced(bool fenced) { hardware->microphoneFenced = fenced; }

AudioInputDemand LindaMachine::microphoneDemand() const {
    return {hardware->nextCapture != noEvent, hardware->microphoneFenced,
            AudioInputRoute::internalMic, 8000, 1};
}

void LindaMachine::setAudioQueue(AudioQueue* queue) { hardware->audioQueue = queue; }

void LindaMachine::setPlayback(Playback output) { hardware->playback = std::move(output); }

bool LindaMachine::setKey(KeyId key, bool pressed) {
    if (key == keyIdLid) {
        const bool toggle = pressed && !hardware->lidPressed;
        hardware->lidPressed = pressed;
        if (toggle) setLidClosed(!lidClosed());
        return true;
    }
    // In communicatorKey order. Ekdata maps Shift+Period to apostrophe and Shift+Plus to minus.
    static constexpr uint8_t codes[] = {
        0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xbb,
        0x04, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', 0x01,
        0x02, 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', 0x03,
        0x1a, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', 0x3a,
        0x12, 'Z', 'X', 'C', 'V', 'B', 'N', 'M', 0x79, 0x7a,
        0x16, 0x18, 0x9f, 0x7b, 0x2b, 0x05, 0x94, 0x10, 0x0e, 0x0f, 0x11,
        0xa4, 0xa5, 0xa6, 0xa7,
    };
    const unsigned index = unsigned(key) - unsigned(keyIdGeofoxKeyboard);
    if (index < std::size(codes))
        return (!pressed || !lidClosed()) && setInnerScanCode(codes[index], pressed);
    return (!pressed || lidClosed()) && setCoverKey(key, pressed);
}

bool LindaMachine::setInnerScanCode(uint8_t code, bool pressed) {
    return hardware->inner.setScanCode(code, pressed);
}
bool LindaMachine::copyInnerFrame(LindaInnerIo::Frame& output) const {
    return hardware->dram.buffer && hardware->inner.copyFrame(hardware->dram.buffer, hardware->dram.size, output);
}

void LindaMachine::setPowerInputs(LindaCmt::PowerInputs inputs) { hardware->cmt.setPowerInputs(inputs); }

bool LindaMachine::setCoverKey(KeyId key, bool pressed) {
    lindaCover::Cell cell{};
    return lindaCover::matrixCell(key, cell) && hardware->inner.setKey(cell.column, cell.row, pressed);
}
void LindaMachine::setLidClosed(bool closed) {
    if (closed == lidClosed()) return;
    // The host may discard the old controls before sending their key-up events.
    for (unsigned column = 0; column < 10; ++column)
        for (unsigned row = 0; row < 10; ++row)
            hardware->inner.setKey(column, row, false);
    hardware->lid.setClosed(closed, [this](unsigned source, bool active) {
        hardware->setInterrupt(source, active);
    });
}
bool LindaMachine::lidClosed() const { return hardware->lid.isClosed(); }
const lindaCover::Ram& LindaMachine::coverRam() const { return hardware->cmt.coverRam(); }
bool LindaMachine::coverDisplayEnabled() const { return hardware->cmt.coverEnabled(); }
bool LindaMachine::copyCoverFrame(LindaCmt::CoverFrame& output) const {
    return hardware->cmt.copyCoverFrame(output);
}

bool LindaMachine::mountMmc(bool locked) {
    if (!hardware->mmc.mount(locked)) return false;
    setMmcDoorOpen(false);
    return true;
}
bool LindaMachine::mmcInserted() const {
    return hardware->mmc.card && hardware->mmc.epoch == sdCardEpoch();
}
void LindaMachine::protectMmc(bool locked) {
    if (!mmcInserted()) return;
    hardware->mmc.writeProtected = locked;
    vsdSetWriteProtect(hardware->mmc.card, locked);
}
void LindaMachine::unmountMmc() {
    setMmcDoorOpen(true);
    hardware->mmc.unmount();
}
void LindaMachine::setMmcDoorOpen(bool open) { hardware->mmc.setDoorOpen(open); }
HostUartPort& LindaMachine::cablePort() { return *hardware->cable; }
HostInfraredPort& LindaMachine::infraredPort() { return *hardware->infrared; }
