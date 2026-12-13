#include "EmSZMmc.h"

#include <cstdlib>

#include "CardImage.h"
#include "ExternalStorage.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"
#include "../../../uarm/uarm/vSD.h"

namespace {
    constexpr uint64 kNoDeadline = ~uint64(0);
    constexpr uint16 kEndCommand = 0x2000;
    constexpr uint16 kAccessDone = 0x1000;
    constexpr uint16 kTransferDone = 0x0800;
    constexpr uint16 kClockRunning = 0x0100;
    constexpr uint16 kBufferFull = 0x0080;
    constexpr uint16 kBufferEmpty = 0x0040;
    constexpr uint16 kReadError = 0x0008;
    constexpr uint16 kWriteError = 0x0004;
    constexpr uint16 kResponseTimeout = 0x0002;

    bool ReadSector(uint32 block, void* buffer) {
        CardImage* image = gExternalStorage.GetImageInSlot(EmHAL::Slot::sdcard);
        return image && image->Read(static_cast<uint8*>(buffer), block) == 1;
    }

    bool WriteSector(uint32 block, const void* buffer) {
        CardImage* image = gExternalStorage.GetImageInSlot(EmHAL::Slot::sdcard);
        return image && image->Write(static_cast<const uint8*>(buffer), block) == 1;
    }
}

EmSZMmc::EmSZMmc() { Reset(); }
EmSZMmc::~EmSZMmc() = default;

void EmSZMmc::FreeCard::operator()(VSD* pointer) const { std::free(pointer); }

void EmSZMmc::Reset() {
    control = status = format = blockLength = blockCount = command = argHigh = argLow = partialFull = 0;
    rate = 0x36;
    responseTimeout = 0x40;
    readTimeout = 0xffff;
    mask = 0x0f;
    responseSize = responseOffset = 0;
    writeData = false;
    Stop();
}

void EmSZMmc::Attach(CardImage* next, bool restore) {
    if (restore && image == next && savedCard.empty()) return;
    image = next;
    card.reset(next ? vsdInit(ReadSector, WriteSector, next->BlocksTotal(), true) : nullptr);
    if (card) {
        // A powered SDSC card can finish at the first ACMD41 voltage probe.
        vsdSetInitializationPolls(card.get(), 0);
        vsdSetLegacyMmc(card.get(), next->GetProtocol() == CardImage::Protocol::mmc);
        vsdPowerOff(card.get());
        vsdSetWriteProtect(card.get(), next->IsReadOnly());
    }
    if (!restore || !card || !vsdMachineLoad(card.get(), savedCard.data(), savedCard.size())) {
        Stop();
        responseSize = responseOffset = 0;
        status = 0;
    }
    savedCard.clear();
}

void EmSZMmc::SetBusConnected(bool connected) {
    if (busConnected == connected) return;
    busConnected = connected;
    if (!connected) {
        Stop();
        responseOffset = responseSize = 0;
        status = 0;
    }
}

void EmSZMmc::Stop() {
    running = commandPending = false;
    deadline = kNoDeadline;
    transferLength = blocksLeft = dataOffset = 0;
}

void EmSZMmc::Advance(uint64 now) {
    if (!commandPending || now < deadline) return;
    commandPending = false;
    deadline = kNoDeadline;
    FinishCommand();
}

bool EmSZMmc::Interrupt() const {
    return ((status & kEndCommand) && !(mask & 4)) || ((status & kAccessDone) && !(mask & 2)) ||
           ((status & kTransferDone) && !(mask & 1));
}

uint16 EmSZMmc::Read(unsigned offset) {
    switch (offset) {
        case 0x00: return control;
        case 0x04: {
            const uint16 ready = !commandPending && blocksLeft && running ? (writeData ? kBufferEmpty : kBufferFull) : 0;
            const uint16 value = status | (running ? kClockRunning : 0) | ready;
            if (format & 0x1000) status &= ~kEndCommand;
            return value;
        }
        case 0x08: return rate;
        case 0x10: return format;
        case 0x14: return responseTimeout;
        case 0x18: return readTimeout;
        case 0x1c: return blockLength;
        case 0x20: return blockCount;
        case 0x24: return 0x0380;
        case 0x28: return mask;
        case 0x2c: return command;
        case 0x30: return argHigh;
        case 0x32: return argLow;
        case 0x34: return responseOffset < responseSize ? response[responseOffset++] : 0;
        case 0x38: return ReadData();
        case 0x3c: return partialFull;
        default: return 0;
    }
}

void EmSZMmc::Write(unsigned offset, uint16 value, uint64 now, uint32 cpuPerSysClock) {
    switch (offset) {
        case 0x00:
            if (value & 8) Reset();
            control = value & 0x0f;
            if (!(value & 4) || (value & 1)) Stop();
            else if (value & 2) Start(now, cpuPerSysClock);
            break;
        case 0x04: status &= ~(value & (kEndCommand | kAccessDone | kTransferDone)); break;
        case 0x08: if (!running) rate = value & 0x3f; break;
        case 0x10: format = value & 0x1fff; break;
        case 0x14: responseTimeout = value & 0xff; break;
        case 0x18: readTimeout = value; break;
        case 0x1c: blockLength = value & 0x3ff; break;
        case 0x20: blockCount = value; break;
        case 0x28: mask = value & 0x0f; break;
        case 0x2c: command = value & 0x3f; break;
        case 0x30: argHigh = value; break;
        case 0x32: argLow = value; break;
        case 0x38: WriteData(value); break;
        case 0x3c: partialFull = value & 0x0f; break;
    }
}

void EmSZMmc::Start(uint64 now, uint32 cpuPerSysClock) {
    if (running) return;
    static constexpr unsigned prescalers[]{1, 2, 3, 3, 4, 5, 5, 5};
    const uint32 divider = prescalers[rate >> 3] << (rate & 7);
    const unsigned expected = format & 7;
    const unsigned bits = 48 + ((format & 0x80) ? 80 : 0) +
                          (expected ? (card && busConnected ? (expected == 2 ? 136 : 48) : responseTimeout) : 0);
    deadline = now + uint64(bits) * divider * cpuPerSysClock;
    running = commandPending = true;
    responseOffset = responseSize = 0;
    status = 0;
}

void EmSZMmc::FinishCommand() {
    uint8 reply[17]{};
    const unsigned expected = format & 7;
    const auto kind = card && busConnected ? vsdCommand(card.get(), command, (uint32(argHigh) << 16) | argLow, reply) : SdReplyNone;
    const bool longReply = kind == SdReply136bits;
    const bool answered = kind != SdReplyNone && longReply == (expected == 2);

    status = kEndCommand;
    if (expected && !answered) status |= kResponseTimeout;
    if (!(expected && answered)) return;

    if (longReply) reply[0] = 0x3f;
    responseSize = longReply ? 8 : 3;
    for (unsigned i = 0; i < responseSize; ++i)
        response[i] = (uint16(reply[i * 2]) << 8) | reply[i * 2 + 1];
    if (!longReply) response[2] &= 0xff00;

    if (!(format & 8) || vsdWriteRejected(command, reply)) return;
    writeData = format & 0x10;
    transferLength = blockLength;
    blocksLeft = blockCount;
    dataOffset = 0;
    if (!transferLength || transferLength > data.size() || !blocksLeft) FailData();
    else if (!writeData && vsdDataXferBlockFromCard(card.get(), data.data(), transferLength) != SdDataOk)
        FailData();
}

uint16 EmSZMmc::ReadData() {
    if (!running || !blocksLeft || writeData) return 0;
    uint16 word = uint16(data[dataOffset++]) << 8;
    if (dataOffset < transferLength) word |= data[dataOffset++];
    if (dataOffset == transferLength) FinishBlock();
    return word;
}

void EmSZMmc::WriteData(uint16 word) {
    if (!running || !blocksLeft || !writeData) return;
    data[dataOffset++] = word >> 8;
    if (dataOffset < transferLength) data[dataOffset++] = uint8(word);
    if (dataOffset == transferLength) FinishBlock();
}

void EmSZMmc::FinishBlock() {
    if (writeData && vsdDataXferBlockToCard(card.get(), data.data(), transferLength) != SdDataOk) {
        FailData();
        return;
    }
    dataOffset = 0;
    if (!--blocksLeft) status |= kTransferDone | (writeData ? kAccessDone : 0);
    else if (!writeData && vsdDataXferBlockFromCard(card.get(), data.data(), transferLength) != SdDataOk)
        FailData();
}

void EmSZMmc::FailData() {
    blocksLeft = dataOffset = 0;
    status |= kTransferDone | (writeData ? kWriteError : kReadError);
}

template <typename Helper>
void EmSZMmc::StateFields(Helper& helper) {
    helper.Do(typename Helper::Pack16() << control << status << rate << format)
        .Do(typename Helper::Pack16() << responseTimeout << readTimeout << blockLength << blockCount)
        .Do(typename Helper::Pack16() << mask << command << argHigh << argLow)
        .Do(typename Helper::Pack16() << partialFull << transferLength << blocksLeft << dataOffset)
        .Do(typename Helper::BoolPack() << writeData << running << commandPending)
        .Do64(deadline)
        .Do(typename Helper::Pack8() << responseSize << responseOffset)
        .DoBuffer16(response.data(), response.size())
        .DoBuffer(data.data(), data.size());
}

template <typename State>
void EmSZMmc::SaveState(State& state) {
    auto* chunk = state.GetChunk(ChunkType::regsSZMmc);
    chunk->Put32(1);
    SaveChunkHelper helper(*chunk);
    StateFields(helper);
    std::vector<uint8> bytes;
    if (card) vsdMachineSave(card.get(), bytes);
    chunk->Put32(bytes.size());
    if (!bytes.empty()) chunk->PutBuffer(bytes.data(), bytes.size());
}

void EmSZMmc::Save(Savestate<ChunkType>& state) { SaveState(state); }
void EmSZMmc::Save(SavestateProbe<ChunkType>& state) { SaveState(state); }

bool EmSZMmc::SavedCardMatches(uint32 blocks, bool legacyMmc) const {
    if (!blocks) return savedCard.empty();
    std::unique_ptr<VSD, FreeCard> candidate(vsdInit(ReadSector, WriteSector, blocks, true));
    if (candidate) vsdSetLegacyMmc(candidate.get(), legacyMmc);
    return candidate && vsdMachineLoad(candidate.get(), savedCard.data(), savedCard.size());
}

void EmSZMmc::Load(SavestateLoader<ChunkType>& state) {
    auto* chunk = state.GetChunk(ChunkType::regsSZMmc);
    if (!chunk || chunk->Get32() != 1) {
        state.NotifyError();
        return;
    }
    LoadChunkHelper helper(*chunk);
    StateFields(helper);
    const uint32 size = chunk->Get32();
    if (size > 256 || rate > 0x3f || command > 63 || transferLength > data.size() ||
        (blocksLeft && (!transferLength || dataOffset >= transferLength || !size)) ||
        responseSize > response.size() || responseOffset > responseSize ||
        commandPending != (deadline != kNoDeadline) || (commandPending && !running)) {
        state.NotifyError();
        return;
    }
    savedCard.resize(size);
    if (size) chunk->GetBuffer(savedCard.data(), size);
    if (!chunk->IsAtEnd()) state.NotifyError();
}
