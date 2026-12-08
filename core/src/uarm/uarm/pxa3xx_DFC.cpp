#include "pxa3xx_DFC.h"
#include "savestate/savestateAll.h"

#include "pxa_DMA.h"
#include "pxa_IC.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace {
using namespace ipaq210Nand;
constexpr uint32_t run = 1u << 28, dmaEnable = 1u << 29;
constexpr uint32_t eccEnable = 1u << 30, spareEnable = 1u << 31;
constexpr uint32_t cmdReq = 1u << 0, readReq = 1u << 1, writeReq = 1u << 2;
constexpr uint32_t singleError = 1u << 3, doubleError = 1u << 4, badBlock = 1u << 6;
constexpr uint32_t commandDone = 1u << 8, pageDone = 1u << 10, readyFlag = 1u << 11;
constexpr uint32_t statusMask = 0xfff;
constexpr NandSpecs k9f2g08r0a{pageSize, blocks, 6, NAND_HAS_SECOND_READ_CMD, 5,
                               {0xec, 0xaa, 0x00, 0x15, 0x44}};
}

bool Pxa3xxDfc::Init(ArmMem* memory, PxaIc* interrupt, PxaDma* dmaController, Reschedule reschedule,
                     uint8_t* raw, size_t bytes, const MemoryBuffer* pageBuffer) {
    if (mem || bytes != flashBytes) return false;
    flash = nandInit(raw, pageBuffer, reschedule, bytes, &k9f2g08r0a, nullptr, nullptr);
    if (!flash) return false;
    if (!memRegionAdd(memory, base, 0x1000, Access, this)) {
        nandDestroy(flash);
        flash = nullptr;
        return false;
    }
    mem = memory;
    ic = interrupt;
    dma = dmaController;
    nandSecondReadyCbkSet(flash, Ready, this);
    if (dma) {
        PxaDmaPeripheral line{};
        line.ctx = this;
        line.requested = [](void* context) { return static_cast<Pxa3xxDfc*>(context)->DmaRequest(true); };
        pxaDmaSetPeripheral(dma, commandDma, &line);
        line.requested = [](void* context) { return static_cast<Pxa3xxDfc*>(context)->DmaRequest(false); };
        pxaDmaSetPeripheral(dma, dataDma, &line);
    }
    return true;
}

Pxa3xxDfc::~Pxa3xxDfc() {
    if (dma) {
        for (unsigned line : {commandDma, dataDma}) {
            pxaDmaExternalReq(dma, line, false);
            pxaDmaSetPeripheral(dma, line, nullptr);
        }
    }
    if (ic) pxaIcInt(ic, irq, false);
    if (mem) memRegionRemove(mem, base, 0x1000, this);
    if (flash) nandDestroy(flash);
}

bool Pxa3xxDfc::Access(void* self, uint32_t address, uint_fast8_t size, bool write, void* buffer) {
    auto& dfc = *static_cast<Pxa3xxDfc*>(self);
    uint32_t value = 0;
    const bool fifo = address == base + 0x40;
    const bool validWidth = size == 4 || (fifo && (dfc.control & dmaEnable) && (size == 1 || size == 2));
    if (write && validWidth) std::memcpy(&value, buffer, size);
    if (!validWidth || (address & 3) ||
        !(fifo ? dfc.Transfer(size, write, value) : dfc.Register(address - base, write, value))) {
        std::fprintf(stderr, "PXA310 DFC: unsupported %s at 0x%08x (NDCR %08x, NDCB0 %08x, FIFO %zu/%zu)\n",
                     write ? "write" : "read", address, dfc.control, dfc.command[0], dfc.cursor, dfc.length);
        return false;
    }
    if (!write) std::memcpy(buffer, &value, size);
    return true;
}

void Pxa3xxDfc::Ready(void* self, bool ready) {
    if (ready) static_cast<Pxa3xxDfc*>(self)->OnReady();
}

bool Pxa3xxDfc::DmaRequest(bool commandLine) const {
    return (control & dmaEnable) && (commandLine ? phase == Phase::command
                                                 : (phase == Phase::readData || phase == Phase::writeData));
}

void Pxa3xxDfc::UpdateSignals() {
    const bool useDma = control & dmaEnable;
    // DMA requests follow FIFO availability, even after software acknowledges NDSR.
    if (dma) {
        pxaDmaExternalReq(dma, commandDma, DmaRequest(true));
        pxaDmaExternalReq(dma, dataDma, DmaRequest(false));
    }
    uint32_t pending = status & ~control;
    if (useDma) pending &= ~(cmdReq | readReq | writeReq);
    if (ic) pxaIcInt(ic, irq, pending != 0);
}

bool Pxa3xxDfc::Register(uint32_t offset, bool write, uint32_t& value) {
    uint32_t* reg = nullptr;
    switch (offset) {
        case 0x00:
            if (!write) {
                value = control;
                return true;
            }
            if (value & (1u << 20)) pageCount = 0;
            if (!(value & run)) {
                if (phase == Phase::writeData) NandCommand(0xff);
                phase = Phase::stopped;
                words = 0;
                status &= ~(cmdReq | readReq | writeReq);
            } else if (!(control & run)) {
                phase = Phase::command;
                status |= cmdReq;
            }
            // The driver can present the command in PIO and then enable DMA for its data.
            if ((value & (run | dmaEnable)) == (run | dmaEnable) && !(control & dmaEnable) &&
                (phase == Phase::writeData || phase == Phase::readData)) {
                const auto kind = Command((command[0] >> 21) & 7);
                if (kind == Command::read || kind == Command::program)
                    length = (dataBytes + 31) & ~size_t(31);
            }
            control = value & ~((1u << 20) | (1u << 19));
            UpdateSignals();
            return true;
        case 0x04: reg = &timing0; break;
        case 0x0c: reg = &timing1; break;
        case 0x14:
            if (write) {
                status &= ~(value & statusMask);
                UpdateSignals();
            } else {
                value = status;
            }
            return true;
        case 0x18:
            if (write) return false;
            value = pageCount;
            return true;
        case 0x1c:
        case 0x20:
            if (write) return false;
            value = offset == 0x1c ? badAddress : 0;
            return true;
        case 0x24: reg = &readDelay; break;
        case 0x48:
        case 0x4c:
        case 0x50:
            // The loaders read back the write-only command port to drain posted writes.
            if (!write) {
                value = 0;
                return true;
            }
            if (phase != Phase::command || (offset != 0x48 && offset != 0x48 + words * 4))
                return false;
            command[words++] = value;
            if (words != command.size()) return true;
            words = 0;
            status &= ~cmdReq;
            if (Execute()) return true;
            Finish(false, true);
            return false;
        default: return false;
    }
    if (write)
        *reg = value;
    else
        value = *reg;
    return true;
}

bool Pxa3xxDfc::NandCommand(uint8_t cmd) {
    return nandWrite(flash, true, false, cmd);
}

bool Pxa3xxDfc::SendAddress(unsigned cycles) {
    for (unsigned i = 0; i < cycles; ++i) {
        const unsigned word = i < 4 ? 1 : 2;
        if (!nandWrite(flash, false, true, command[word] >> (8 * (i & 3)))) return false;
    }
    return true;
}

bool Pxa3xxDfc::Execute() {
    const auto kind = Command((command[0] >> 21) & 7);
    const unsigned cycles = (command[0] >> 16) & 7;
    const uint8_t first = command[0], second = command[0] >> 8;
    const bool doubleByte = command[0] & (1u << 19);
    // The board has one 8-bit chip on CS0. Multi-page transfers use the large-page address format.
    pagesLeft = 1 + ((command[2] >> 8) & 0xff);
    if ((command[0] & (1u << 24)) || pagesLeft > 64 ||
        (pagesLeft > 1 && (!(command[0] & (1u << 25)) || (kind != Command::read && kind != Command::program))) ||
        (!nandIsReady(flash) && kind != Command::status && kind != Command::reset))
        return false;

    switch (kind) {
        case Command::read:
            if (first != 0x00 || second != 0x30 || !doubleByte || cycles != 5) return false;
            if (!BeginPage(kind)) return false;
            break;
        case Command::program:
            if (first != 0x80 || second != 0x10 || !doubleByte || cycles != 5) return false;
            if (!BeginPage(kind)) return false;
            break;
        case Command::erase:
            if (first != 0x60 || second != 0xd0 || !doubleByte || cycles != 3) return false;
            if (!NandCommand(first) || !SendAddress(cycles) || !NandCommand(second)) return false;
            phase = Phase::eraseBusy;
            break;
        case Command::id: {
            // HP's driver leaves ADDR_CYC clear for Read ID at address zero.
            if (first != 0x90 || cycles > 1 || !NandCommand(first) || !SendAddress(1)) return false;
            data.fill(0xff);
            const unsigned count = std::max(2u, (control >> 16) & 7u);
            for (unsigned i = 0; i < count; ++i)
                if (!nandRead(flash, false, false, &data[i])) break;
            StartData(Phase::readData, 8);
            break;
        }
        case Command::status:
            if (first != 0x70 || cycles != 0 || !NandCommand(first)) return false;
            data.fill(0xff);
            if (!nandRead(flash, false, false, data.data())) return false;
            data[0] |= 0x80;  // WP is inactive.
            StartData(Phase::readData, 8);
            break;
        case Command::reset:
            if (first != 0xff || cycles != 0 || !NandCommand(first)) return false;
            if (nandIsReady(flash)) status |= readyFlag;
            Finish(false);
            break;
        default: return false;
    }
    UpdateSignals();
    return true;
}

bool Pxa3xxDfc::BeginPage(Command kind) {
    const size_t column = command[1] & 0xffff;
    if (column >= pageSize || ((control & eccEnable) && column != 0)) return false;
    if (kind == Command::read) {
        if (!NandCommand(0x00) || !SendAddress(5) || !NandCommand(0x30)) return false;
        phase = Phase::readBusy;
    } else {
        if (!NandCommand(0x80) || !SendAddress(5)) return false;
        data.fill(0xff);
        const size_t spare = !(control & spareEnable) ? 0 : (control & eccEnable) ? eccOffset : pageSpare;
        StartData(Phase::writeData, std::min(pageData + spare, pageSize - column));
    }
    return true;
}

bool Pxa3xxDfc::NextPage(Command kind) {
    ++pageCount;
    status |= pageDone;
    if (!--pagesLeft) {
        Finish(true);
        return true;
    }
    if (command[1] >= 0xffff0000u) ++command[2];
    command[1] += 1u << 16;
    if (!BeginPage(kind)) return false;
    UpdateSignals();
    return true;
}

void Pxa3xxDfc::StartData(Phase direction, size_t size) {
    phase = direction;
    cursor = 0;
    dataBytes = size;
    // Page transfers are rounded up to a DMA burst, while ID and status move 8 bytes.
    const auto kind = Command((command[0] >> 21) & 7);
    const bool page = kind == Command::read || kind == Command::program;
    const size_t alignment = page && (control & dmaEnable) ? 32 : 4;
    length = (size + alignment - 1) & ~(alignment - 1);
    status |= direction == Phase::readData ? readReq : writeReq;
}

size_t Pxa3xxDfc::ReadLimit() const {
    if (phase == Phase::stopped && Command((command[0] >> 21) & 7) == Command::read &&
        (control & (eccEnable | spareEnable)) == (eccEnable | spareEnable))
        return (length + 31) & ~size_t(31);
    return length;
}

bool Pxa3xxDfc::Transfer(uint_fast8_t width, bool write, uint32_t& value) {
    // Eboot drains each programmed word's posted write by reading NDDB back.
    if (!write && cursor && Command((command[0] >> 21) & 7) == Command::program) {
        value = 0;
        return true;
    }
    // NandFlsh also drains the rounded spare transfer after the PIO page has completed.
    if (!write && cursor >= length && cursor + width <= ReadLimit()) {
        cursor += width;
        value = 0;
        return true;
    }
    if (phase != (write ? Phase::writeData : Phase::readData) || cursor + width > length) return false;
    for (unsigned i = 0; i < width; ++i) {
        if (write)
            data[cursor + i] = value >> (8 * i);
        else
            value |= uint32_t(data[cursor + i]) << (8 * i);
    }
    cursor += width;
    if (cursor < length) return true;
    status &= ~(readReq | writeReq);
    if (write) {
        if (!ProgramPage()) {
            Finish(false, true);
            return false;
        }
        phase = Phase::writeBusy;
        UpdateSignals();
    } else {
        if (Command((command[0] >> 21) & 7) != Command::read)
            Finish(false);
        else if (!NextPage(Command::read)) {
            Finish(false, true);
            return false;
        }
    }
    return true;
}

void Pxa3xxDfc::Finish(bool page, bool failed) {
    status |= failed ? badBlock : commandDone;
    if (!failed) {
        if (page) status |= pageDone;
        pageCount = 0;
    }
    if (!failed && (command[0] & (1u << 20))) {
        phase = Phase::command;
        status |= cmdReq;
    } else {
        phase = Phase::stopped;
        control &= ~run;
    }
    UpdateSignals();
}

bool Pxa3xxDfc::FillPage() {
    const size_t column = command[1] & 0xffff;
    if (column >= pageSize || ((control & eccEnable) && column != 0)) return false;
    data.fill(0xff);
    for (size_t i = 0; i < pageSize - column; ++i)
        if (!nandRead(flash, false, false, &data[i])) return false;
    if (control & eccEnable) CheckEcc();
    size_t spare = !(control & spareEnable) ? 0 : (control & eccEnable) ? eccOffset : pageSpare;
    const size_t amount = std::min(pageData + spare, pageSize - column);
    std::fill(data.begin() + amount, data.end(), control & dmaEnable ? 0 : 0xff);
    StartData(Phase::readData, amount);
    return true;
}

void Pxa3xxDfc::CheckEcc() {
    const auto calc = calculatePageEcc(data.data());
    const uint8_t* stored = data.data() + pageData + eccOffset;
    for (size_t i = 0; i < calc.size(); i += 3) {
        const unsigned lines = (calc[i] ^ stored[i]) | ((calc[i + 1] ^ stored[i + 1]) << 8);
        const unsigned columns = (calc[i + 2] ^ stored[i + 2]) >> 2;
        if ((lines | columns) == 0) continue;
        if (((lines ^ (lines >> 1)) & 0x5555) == 0x5555 &&
            ((columns ^ (columns >> 1)) & 0x15) == 0x15) {
            unsigned byte = 0, bit = 0;
            for (unsigned j = 0; j < 8; ++j) byte |= ((lines >> (2 * j + 1)) & 1) << j;
            for (unsigned j = 0; j < 3; ++j) bit |= ((columns >> (2 * j + 1)) & 1) << j;
            const size_t step = i / 6;
            const unsigned stream = (i / 3) % 2;
            data[step * 512 + byte * 2 + bit / 4] ^= 1u << ((bit % 4) * 2 + stream);
            status |= singleError;
        } else {
            status |= __builtin_popcount(lines) + __builtin_popcount(columns) == 1 ? singleError : doubleError;
        }
    }
}

bool Pxa3xxDfc::ProgramPage() {
    size_t count = dataBytes;
    if (control & eccEnable) {
        // Discard any DMA padding, and store ECC beyond the 40 spare bytes visible to PIO.
        const auto ecc = calculatePageEcc(data.data());
        if (!(control & spareEnable)) std::fill(data.begin() + pageData, data.end(), 0xff);
        std::copy(ecc.begin(), ecc.end(), data.begin() + pageData + eccOffset);
        count = pageSize;
    }
    for (size_t i = 0; i < count; ++i)
        if (!nandWrite(flash, false, false, data[i])) return false;
    return NandCommand(0x10);
}

void Pxa3xxDfc::OnReady() {
    status |= readyFlag;
    if (phase == Phase::readBusy && !FillPage()) {
        Finish(false, true);
    } else if (phase == Phase::writeBusy || phase == Phase::eraseBusy) {
        const bool page = phase == Phase::writeBusy;
        uint8_t result = 1;
        const bool failed = !NandCommand(0x70) || !nandRead(flash, false, false, &result) || (result & 1);
        if (failed || (page && !NextPage(Command::program))) {
            badAddress = (command[1] >> 8) | (command[2] << 24);
            Finish(false, true);
        } else if (!page) {
            Finish(false);
        }
    }
    UpdateSignals();
}

template <typename T>
void Pxa3xxDfc::DoSaveLoad(T& state) {
    uint8_t savedPhase = uint8_t(phase);
    uint32_t savedCursor = cursor, savedLength = length, savedDataBytes = dataBytes;
    state.Do8(savedPhase).Do32(control).Do32(status).Do32(timing0).Do32(timing1)
        .Do32(readDelay).Do32(badAddress).Do32(pagesLeft).Do8(pageCount);
    for (auto& value : command) state.Do32(value);
    state.Do32(words).Do32(savedCursor).Do32(savedLength).Do32(savedDataBytes)
        .DoBuffer(data.data(), data.size());
    phase = static_cast<Phase>(savedPhase);
    cursor = savedCursor;
    length = savedLength;
    dataBytes = savedDataBytes;
}

template <typename T>
void Pxa3xxDfc::Save(T& state) {
    SaveChunkHelper helper(*state.GetChunk(ChunkType::pxa3xxDfc, 1));
    DoSaveLoad(helper);
}

void Pxa3xxDfc::Load(SavestateLoader<ChunkType>& loader) {
    auto* chunk = loader.GetChunkOrFail(ChunkType::pxa3xxDfc, 1, "PXA310 NAND controller");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    if (phase > Phase::eraseBusy || words > command.size() || length > data.size() ||
        cursor > ReadLimit() || dataBytes > data.size()) loader.NotifyError();
}
template void Pxa3xxDfc::Save(Savestate<ChunkType>&);
template void Pxa3xxDfc::Save(SavestateProbe<ChunkType>&);
