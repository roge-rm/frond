#include "EmRegsPLDAtlantiC.h"

#include "EmRegsVZAtlantiC.h"

#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

namespace {
    constexpr uint32 SAVESTATE_VERSION = 1;
}

EmRegsPLDAtlantiC::EmRegsPLDAtlantiC(emuptr baseAddress, EmRegsVZAtlantiC* board)
    : board(board), baseAddress(baseAddress) {}

uint16 EmRegsPLDAtlantiC::GetLEDState() {
    if (!board) return EmHALHandler::GetLEDState();
    return (StdReadBE(baseAddress + 0x12, 2) & 0x80 ? kLEDGreen : kLEDOff) |
           (StdReadBE(baseAddress + 0x46, 2) & 0x80 ? kLEDRed : kLEDOff);
}

void EmRegsPLDAtlantiC::Reset(Bool hardwareReset) {
    if (hardwareReset) memset(regs, 0, sizeof(regs));
}

void EmRegsPLDAtlantiC::Save(Savestate<ChunkType>& savestate) { DoSave(savestate); }

void EmRegsPLDAtlantiC::Save(SavestateProbe<ChunkType>& savestate) { DoSave(savestate); }

void EmRegsPLDAtlantiC::Load(SavestateLoader<ChunkType>& loader) {
    Chunk* chunk = loader.GetChunk(ChunkType::regsPLLDAtlantiC);
    if (!chunk) {
        logPrintf("unable to restore RegsPLDAtlantiC: missing savestate\n");
        loader.NotifyError();

        return;
    }

    const uint32 version = chunk->Get32();
    if (version > SAVESTATE_VERSION) {
        logPrintf("unable to restore RegsPLDAtlantiC: unsupported savestate version\n");
        loader.NotifyError();

        return;
    }

    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper);
}

template <typename T>
void EmRegsPLDAtlantiC::DoSave(T& savestate) {
    typename T::chunkT* chunk = savestate.GetChunk(ChunkType::regsPLLDAtlantiC);
    if (!chunk) return;

    chunk->Put32(SAVESTATE_VERSION);

    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper);
}

template <typename T>
void EmRegsPLDAtlantiC::DoSaveLoad(T& helper) {
    helper.DoBuffer(regs, sizeof(regs));
}

void EmRegsPLDAtlantiC::SetSubBankHandlers() {
    EmRegs::SetSubBankHandlers();

    for (int i = 0; i < 0x15 * 2; i++) {
        switch (i * 2) {
            case 0x06:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadReg_0x06,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);
                break;

            case 0x2e:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadReg_0x2e,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);

                break;

            case 0x34:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadReg_0x34,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);
                break;

            case 0x3c:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadRing,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);
                break;

            case 0x42:
            case 0x44:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::StdReadBE,
                           (WriteFunction)&EmRegsPLDAtlantiC::WriteRadioPower, baseAddress + 2 * i, 2);
                break;

            case 0x48:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadSimDoor,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);
                break;

            case 0x50:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadReg_0x50,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);

                break;

            case 0x4e:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::ReadReg_0x4e,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);

                break;

            default:
                SetHandler((ReadFunction)&EmRegsPLDAtlantiC::StdReadBE,
                           (WriteFunction)&EmRegsPLDAtlantiC::StdWriteBE, baseAddress + 2 * i, 2);
        }
    }
}

uint8* EmRegsPLDAtlantiC::GetRealAddress(emuptr address) {
    return reinterpret_cast<uint8*>(regs) + (address - baseAddress);
}

emuptr EmRegsPLDAtlantiC::GetAddressStart() { return baseAddress; }

uint32 EmRegsPLDAtlantiC::GetAddressRange() { return sizeof(regs); }

uint32 EmRegsPLDAtlantiC::ReadReg_0x06(emuptr address, int size) { return 0xffffffff; }

uint32 EmRegsPLDAtlantiC::ReadReg_0x2e(emuptr address, int size) {
    uint8 result = EmRegs::StdReadBE(address, size);

    if ((size == 2) || (size == 1 && (address & 0x01))) result |= 0x80;

    return result;
}

uint32 EmRegsPLDAtlantiC::ReadReg_0x34(emuptr address, int size) {
    const uint32 value = StdReadBE(address, size);
    // The keyboard model straps bit 7 low and has a separate MQ1100 presence pin.
    return board && (size == 2 || (address & 1)) ? value & ~0x80 : value;
}

uint32 EmRegsPLDAtlantiC::ReadReg_0x50(emuptr address, int size) { return 0xffffffff; }

uint32 EmRegsPLDAtlantiC::ReadReg_0x4e(emuptr address, int size) { return 0; }

bool EmRegsPLDAtlantiC::RingEnabled() {
    return (StdReadBE(baseAddress + 0x3e, 2) & 0x80) == 0;
}

uint32 EmRegsPLDAtlantiC::ReadRing(emuptr address, int size) {
    const uint32 value = StdReadBE(address, size);
    if (!board || (size == 1 && !(address & 1))) return value;
    return (value & ~0x80) | (board->RingActive() ? 0 : 0x80);
}

uint32 EmRegsPLDAtlantiC::ReadSimDoor(emuptr address, int size) {
    const uint32 value = StdReadBE(address, size);
    if (!board || (size == 1 && !(address & 1))) return value;
    return (value & ~0x80) | (board->SimPresent() ? 0x80 : 0);
}

void EmRegsPLDAtlantiC::WriteRadioPower(emuptr address, int size, uint32 value) {
    const emuptr reg = address & ~1u;
    const bool wasPulsing = (StdReadBE(reg, 2) & 0x80) != 0;
    StdWriteBE(address, size, value);
    if (board && wasPulsing && !(StdReadBE(reg, 2) & 0x80)) board->RadioPulse(reg - baseAddress);
}
