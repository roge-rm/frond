#include "w86l488.h"

#include <algorithm>

#include "cputil.h"
#include "savestate/savestateAll.h"
#include "vSD.h"

namespace {
constexpr uint32_t stateVersion = 0;

enum Register : uint8_t { command, control, fifo, status, power, cardStatus, indexSelect, indexData };
enum Indexed : uint8_t { setup = 0, blockLength = 4, blockCount = 6, fifoStatus = 0x10, chipId = 0x14 };

constexpr uint16_t chipIdValue = 0x488b;
// control
constexpr uint16_t resetBits = 0x0160, responseReady = 1u << 12, fifoReady = 1u << 14;
// status: events in the high byte, written back to clear, and their interrupt enables in the low byte
constexpr uint16_t timedOut = 1u << 8, failed = 1u << 9, sent = 1u << 11, dataEnd = 1u << 14, commandEnd = 1u << 15;
// power
constexpr uint16_t powerDown = 1u << 4, cardPresent = 1u << 8, writeEnabled = 1u << 9;
// fifoStatus: the number of halfwords ready or free in bits 8 to 14
constexpr uint16_t fifoReset = 1u << 7, fifoMoves = 1u << 15;
constexpr unsigned fifoDepth = 64;
constexpr uint16_t startBit = 1u << 14, endlessBlocks = 1u << 15;

bool pending(uint16_t events) { return (events >> 8) & events & 0xff; }

enum class Data { none, read, write };
// The data phase of a command, going by the command before it for the application ones.
Data dataPhase(uint8_t number, bool application) {
    if (application) return number == 13 || number == 22 || number == 51 ? Data::read : Data::none;
    switch (number) {
        case 6: case 17: case 18: case 30: case 56: return Data::read;
        case 24: case 25: case 27: case 42: return Data::write;
        default: return Data::none;
    }
}
}

bool W86l488::Attach(ArmMem* mem, uint32_t address, PxaGpio* gpioPins, Pins wiring) {
    base = address;
    gpio = gpioPins;
    pins = wiring;
    Reset();
    return memRegionAdd(mem, base, 0x04000000, Access, this);
}

void W86l488::Reset() {
    registers = {};
    indexed = {};
    frame = {};
    response = {};
    frameSize = responseSize = responseRead = 0;
    StopTransfer();
    if (card) vsdPowerOff(card);
    RefreshPins();
}

void W86l488::RefreshPins() {
    pxaGpioSetState(gpio, pins.card, !pending(registers[cardStatus]));
    pxaGpioSetState(gpio, pins.irq, !pending(registers[status]));
}

void W86l488::SetCard(VSD* next) {
    if (card == next) return;
    card = next;
    // A transfer from a loaded state goes on when its card comes back.
    if (!card) StopTransfer();
}

bool W86l488::Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data) {
    auto& chip = *static_cast<W86l488*>(context);
    if (size != 2) return false;
    const unsigned offset = (address & 15) >> 1;
    auto& value = *static_cast<uint16_t*>(data);
    if (write) chip.Write(offset, value);
    else value = chip.Read(offset);
    return true;
}

uint16_t W86l488::Read(unsigned offset) {
    switch (offset) {
        case command: {
            // The response comes out high byte first.
            uint16_t value = 0;
            for (int i = 0; i < 2; ++i)
                value = value << 8 | (responseRead < responseSize ? response[responseRead++] : 0);
            return value;
        }
        case control:
            return registers[control] | (responseRead < responseSize ? responseReady : 0) | (blocks ? fifoReady : 0);
        case fifo: return ReadFifo();
        case power:
            return (registers[power] & ~(cardPresent | writeEnabled)) | (card ? cardPresent : 0) |
                   (writeProtected ? 0 : writeEnabled);
        case indexData: return ReadIndexed();
        default: return registers[offset];
    }
}

uint16_t W86l488::ReadIndexed() {
    const unsigned reg = registers[indexSelect] & (indexed.size() - 1);
    switch (reg) {
        case chipId: return chipIdValue;
        case fifoStatus: {
            if (!blocks) return 0;
            const unsigned left = (blockSize - position + 1) / 2;
            return fifoMoves | std::min(left, fifoDepth) << 8;
        }
        default: return indexed[reg];
    }
}

void W86l488::Write(unsigned offset, uint16_t value) {
    switch (offset) {
        case command:
            if (value & startBit && frameSize != 1 && frameSize != 2) frameSize = 0;
            if (frameSize >= frame.size()) return;
            frame[frameSize++] = value;
            if (frameSize == frame.size()) RunCommand();
            return;
        case control: registers[control] = value & ~resetBits; return;
        case fifo: WriteFifo(value); return;
        case status:
        case cardStatus:
            registers[offset] = (registers[offset] & ~value & 0xff00) | (value & 0xff);
            RefreshPins();
            return;
        case power: {
            const bool wasOn = Powered();
            registers[power] = value;
            if (wasOn && !Powered()) {
                StopTransfer();
                if (card) vsdPowerOff(card);
            }
            return;
        }
        case indexData: WriteIndexed(value); return;
        default: registers[offset] = value;
    }
}

void W86l488::WriteIndexed(uint16_t value) {
    const unsigned reg = registers[indexSelect] & (indexed.size() - 1);
    if (reg == fifoStatus && (value & fifoReset)) StopTransfer();
    // Busy bits are left out: the card is done at once.
    indexed[reg] = reg == setup ? value & 0x0fff : reg == 0x0e ? 0 : value;
}

bool W86l488::Powered() const { return !(registers[power] & powerDown); }

void W86l488::RunCommand() {
    frameSize = 0;
    const uint8_t number = frame[0] >> 8 & 0x3f;
    const uint32_t argument = uint32_t(frame[0] & 0xff) << 24 | uint32_t(frame[1]) << 8 | frame[2] >> 8;
    const bool application = lastCommand == 55;
    lastCommand = number;

    // A stop ends the transfer, and a new command drops what's left of the last one.
    StopTransfer();
    registers[status] &= 0xff;
    response = {};
    responseSize = responseRead = 0;
    const auto type = card && Powered() ? vsdCommand(card, number, argument, response.data()) : SdReplyNone;
    if (type == SdReplyNone) {
        registers[status] |= commandEnd | (number ? timedOut : 0);
        RefreshPins();
        return;
    }
    responseSize = type == SdReply136bits ? 17 : 6;
    registers[status] |= commandEnd;
    const Data data = dataPhase(number, application);
    if (data != Data::none && !vsdWriteRejected(number, response.data())) {
        blockSize = indexed[blockLength] & 0x0fff;
        blocks = indexed[blockCount] & 0x1ff;
        endless = !blocks || (indexed[blockCount] & endlessBlocks);
        if (!blocks) blocks = 1;
        reading = data == Data::read;
        if (!blockSize || blockSize > buffer.size() || !StartBlock()) FailTransfer();
    }
    RefreshPins();
}

void W86l488::StopTransfer() {
    blocks = blockSize = position = 0;
    reading = endless = false;
}

bool W86l488::StartBlock() {
    position = 0;
    return !reading || vsdDataXferBlockFromCard(card, buffer.data(), blockSize) == SdDataOk;
}

void W86l488::FinishBlock() {
    registers[status] |= dataEnd | (reading ? 0 : sent);
    if (!endless) --blocks;
    if (!blocks) StopTransfer();
    // An endless read runs off the end of the card before the driver stops it.
    else if (!StartBlock()) endless ? StopTransfer() : FailTransfer();
    RefreshPins();
}

void W86l488::FailTransfer() {
    StopTransfer();
    registers[status] |= dataEnd | failed;
    RefreshPins();
}

uint16_t W86l488::ReadFifo() {
    if (!blocks || !reading || !card) return 0;
    uint16_t value = uint16_t(buffer[position++]) << 8;
    if (position < blockSize) value |= buffer[position++];
    if (position >= blockSize) FinishBlock();
    return value;
}

void W86l488::WriteFifo(uint16_t value) {
    if (!blocks || reading || !card) return;
    buffer[position++] = value >> 8;
    if (position < blockSize) buffer[position++] = value;
    if (position < blockSize) return;
    if (vsdDataXferBlockToCard(card, buffer.data(), blockSize) != SdDataOk) FailTransfer();
    else FinishBlock();
}

bool W86l488::StateValid() const {
    return frameSize < frame.size() && responseSize < response.size() && responseRead <= responseSize &&
           (blocks ? blockSize && blockSize <= buffer.size() && position < blockSize : !blockSize && !position);
}

template <typename T>
void W86l488::Save(T& savestate) {
    auto chunk = savestate.GetChunk(ChunkType::w86l488, stateVersion);
    if (!chunk) ERR("cannot allocate W86L488 state");
    SaveChunkHelper helper(*chunk);
    Serialize(helper);
}

template <typename T>
void W86l488::Load(T& loader) {
    auto chunk = loader.GetChunkOrFail(ChunkType::w86l488, stateVersion, "W86L488");
    if (!chunk) return;
    LoadChunkHelper helper(*chunk);
    Serialize(helper);
    if (chunk->HasError() || !StateValid()) {
        Reset();
        loader.NotifyError();
        return;
    }
    RefreshPins();
}

template void W86l488::Save<Savestate<ChunkType>>(Savestate<ChunkType>&);
template void W86l488::Save<SavestateProbe<ChunkType>>(SavestateProbe<ChunkType>&);
template void W86l488::Load<SavestateLoader<ChunkType>>(SavestateLoader<ChunkType>&);
