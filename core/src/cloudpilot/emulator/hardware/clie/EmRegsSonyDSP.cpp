#include "EmRegsSonyDSP.h"

#include <iomanip>
#include <sstream>

#include "EmBankRegs.h"
#include "EmCPU68K.h"
#include "EmMemory.h"
#include "EmSession.h"
#include "UAE.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

// #define LOG_ACCESS
// #define LOGGING

#ifdef LOG_ACCESS
    #define LOG_WRITE_ACCESS logWriteAccess
    #define LOG_READ_ACCESS logReadAccess
#else
    #define LOG_WRITE_ACCESS(address, size, value) \
        {                                          \
        }
    #define LOG_READ_ACCESS(address, size, value) \
        {                                         \
        }
#endif

#define READ_REGISTER(r) DoStdRead(baseAddress + r, 2)
#define WRITE_REGISTER(r, v) DoStdWrite(baseAddress + r, 2, v)

#define INSTALL_HANDLER(read, write, offset, size)                                           \
    SetHandler((ReadFunction) & EmRegsSonyDSP::read, (WriteFunction) & EmRegsSonyDSP::write, \
               baseAddress + offset, size)

namespace {
    constexpr uint32 SAVESTATE_VERSION = 2;
    constexpr uint32 kMixRate = 44100;
    constexpr uint32 kMaxPcmSamples = 4 * kMixRate;
    constexpr uint32 kOutputLead = kMixRate / 50;  // 20 ms for the guest to supply the next batch
    constexpr uint32 kMaxFrameTail = 2048;
    constexpr uint32 kMp3RingBase = 0xc000;
    constexpr uint32 kMp3Tag = 0x4d503320;  // "MP3 "
    constexpr uint32 kMp3PacketHeader = 8;
    constexpr uint16 kSzDecodeMp3 = 0xa885;
    constexpr uint16 kVzDecodeMp3 = 0x5885;

    constexpr emuptr REG_IPC_COMMAND = 0x0c04;
    constexpr emuptr REG_IPC_STATUS = 0x0c06;

    constexpr emuptr REG_IPC_ARG_1 = 0x0c08;
    constexpr emuptr REG_IPC_ARG_2 = 0x0c0a;
    constexpr emuptr REG_IPC_ARG_3 = 0x0c0c;
    constexpr emuptr REG_IPC_ARG_4 = 0x0c0e;
    constexpr emuptr REG_IPC_ARG_5 = 0x0c10;
    constexpr emuptr REG_IPC_ARG_6 = 0x0c12;

    constexpr emuptr REG_IPC_RESULT_1 = 0x0c14;
    constexpr emuptr REG_IPC_RESULT_2 = 0x0c16;
    constexpr emuptr REG_IPC_RESULT_3 = 0x0c18;
    constexpr emuptr REG_IPC_RESULT_4 = 0x0c1a;
    constexpr emuptr REG_IPC_RESULT_5 = 0x0c1c;
    constexpr emuptr REG_IPC_RESULT_6 = 0x0c1e;

    constexpr emuptr REG_INT_STATUS = 0x0220;
    constexpr emuptr REG_INT_MASK = 0x0222;

    constexpr emuptr REG_RESET = 0x0204;

    constexpr uint16 INT_IPC_DONE = 0x0001;
    constexpr uint16 INT_MS_INSERT = 0x0004;
    constexpr uint16 INT_MS_EJECT = 0x0008;

    constexpr uint16 IPC_COMMAND_UPLOAD_TYPE_1 = 0x0036;
    constexpr uint16 IPC_COMMAND_UPLOAD_TYPE_2 = 0x0c85;
    constexpr uint16 IPC_COMMAND_DSP_INIT = 0x0037;
    constexpr uint16 IPC_COMMAND_ESCAPE = 0x0800;
    constexpr uint16 IPC_COMMAND_ESCAPE_ALT = 0xc800;

    constexpr uint16 IPC_COMMAND_MS_SENSE = 0x1e01;

    constexpr uint16 IPC_COMMAND_MS_READ_BOOT_BLOCK = 0x2201;
    constexpr uint16 IPC_COMMAND_MS_READ_BOOT_BLOCK_ALT = 0x6a01;
    constexpr uint16 IPC_COMMAND_MS_READ_OOB = 0x3a01;
    constexpr uint16 IPC_COMMAND_MS_READ_OOB_ALT = 0x1a01;
    constexpr uint16 IPC_COMMAND_MS_ERASE_BLOCK = 0x3201;
    constexpr uint16 IPC_COMMAND_MS_ERASE_BLOCK_ALT = 0x1201;
    constexpr uint16 IPC_COMMAND_MS_READ_BLOCK_OOB = 0x3601;
    constexpr uint16 IPC_COMMAND_MS_READ_BLOCK_OOB_ALT = 0x1601;
    constexpr uint16 IPC_COMMAND_MS_READ_BLOCK = 0x2601;
    constexpr uint16 IPC_COMMAND_MS_READ_BLOCK_ALT = 0x0601;
    constexpr uint16 IPC_COMMAND_MS_WRITE_BLOCK = 0x2a01;
    constexpr uint16 IPC_COMMAND_MS_WRITE_BLOCK_ALT = 0x0a01;

    constexpr uint16 IPC_STATUS_MASK = 0xfc00;

    constexpr uint16 SHM_SPACE_START = 0x8000;
    constexpr uint16 SHM_SPACE_SIZE = 0x8000;

    constexpr uint16 SHM_BOOT_BLOCK_BASE = 18 * 512;
    constexpr uint16 SHM_GET_BOOT_BLOCK_BLOB_SIZE = 0x2a00;

#ifdef LOG_ACCESS
    string identifyFrame(emuptr pc) {
        emuptr rtsAddr;

        for (rtsAddr = pc; rtsAddr < pc + 0x0400; rtsAddr += 2) {
            if (EmMemGet16(rtsAddr) == 0x4e75) break;
        }

        if (rtsAddr >= pc + 0x0400) return "[unknown 1]";

        char name[64];
        memset(name, 0, sizeof(name));

        size_t i;
        for (i = 0; i < sizeof(name) - 1; i++) {
            unsigned char c = EmMemGet8(rtsAddr + 3 + i);

            if (c >= 128) return "[unknown 2]";
            if (c == 0) break;

            name[i] = c;
        }

        return i == sizeof(name) ? "[unknown 3]" : name;
    }

    string trace(emuptr pc) {
        emuptr pcFrame0 = pc;
        emuptr pcFrame1 = EmMemGet32(m68k_areg(regs, 6) + 4);

        ostringstream ss;
        ss << identifyFrame(pcFrame1) << ":0x" << hex << pcFrame1 << " -> "
           << identifyFrame(pcFrame0) << ":0x" << pcFrame0 << dec;

        return ss.str();
    }

    void logWriteAccess(emuptr address, int size, uint32 value) {
        cerr << "DSP register write 0x" << hex << right << setfill('0') << setw(8) << address
             << " <- 0x" << setw(4) << value << dec << " (" << size << " bytes) from "
             << trace(regs.pc) << dec << endl
             << flush;
    }

    void logReadAccess(emuptr address, int size, uint32 value) {
        cerr << "DSP register read  0x" << hex << right << setfill('0') << setw(8) << address
             << " -> 0x" << setw(4) << value << dec << " (" << size << " bytes) from "
             << trace(regs.pc) << dec << endl
             << flush;
    }
#endif
}  // namespace

EmRegsSonyDSP::EmRegsSonyDSP(emuptr baseAddress) : baseAddress(baseAddress) {
    if (MemoryStickBackend::factory) stickBackend = MemoryStickBackend::factory();
}

void EmRegsSonyDSP::Initialize() {
    EmRegs::Initialize();
    memoryStick.Initialize();

    regs = EmMemory::GetForRegion(MemoryRegion::sonyDsp);
    regsDirtyPages = EmMemory::GetDirtyPagesForRegion(MemoryRegion::sonyDsp);
}

void EmRegsSonyDSP::Reset(Bool hardwareReset) {
    ResetMp3();
    volumeLeft = volumeRight = 65535;
    dacWord = dacBits = 0;
    if (!hardwareReset) return;

    memset(regs, 0, ADDRESS_SPACE_SIZE);
    memset(regsDirtyPages, 0xff, ADDRESS_SPACE_SIZE >> 13);
    memset(savedArguments, 0, sizeof(savedArguments));

    WRITE_REGISTER(REG_INT_STATUS, isMounted ? INT_MS_INSERT : INT_MS_EJECT);
    WRITE_REGISTER(REG_IPC_STATUS, IPC_STATUS_MASK);

    if (stickBackend) stickBackend->Reset();
    else memoryStick.Reset();
}

void EmRegsSonyDSP::Dispose() {
    ResetMp3();
    EmRegs::Dispose();
}

void EmRegsSonyDSP::ScaleCycles(uint32 factor) {
    audioDeadline *= factor;
    pausedCycles *= factor;
    if (GetNextHandler()) GetNextHandler()->ScaleCycles(factor);
}

void EmRegsSonyDSP::FlushTimers(double scale) {
    if (scale != 1 && (audioDeadline || pausedCycles)) {
        const auto now = gCPU68K->CycleNow();
        if (audioDeadline > now) {
            audioDeadline = now + std::max<uint64>(1, uint64((audioDeadline - now) * scale));
            ScheduleMp3();
        }
        if (pausedCycles) pausedCycles = std::max<uint64>(1, uint64(pausedCycles * scale));
    }
    EmHALHandler::FlushTimers(scale);
}

EmRegsSonyDSP* EmRegsSonyDSP::Active() {
    if (!AudioEnabled()) return nullptr;
    for (const emuptr address : {0x11000000u, 0x10800000u}) {
        if (auto* dsp = dynamic_cast<EmRegsSonyDSP*>(EmBankRegs::GetSubBank(address, 2))) return dsp;
    }
    return nullptr;
}

void EmRegsSonyDSP::Save(Savestate<ChunkType>& savestate) { DoSave(savestate); }

void EmRegsSonyDSP::Save(SavestateProbe<ChunkType>& savestateProbe) { DoSave(savestateProbe); }

void EmRegsSonyDSP::Load(SavestateLoader<ChunkType>& loader) {
    ResetMp3();
    volumeLeft = volumeRight = 65535;
    dacWord = dacBits = 0;
    memoryStick.Load(loader);

    Chunk* chunk = loader.GetChunk(ChunkType::regsSonyDsp);
    if (!chunk) return;

    const uint32 version = chunk->Get32();
    if (!version || version > SAVESTATE_VERSION) {
        if (version > SAVESTATE_VERSION) EmHAL::loadedNewerState = true;
        logPrintf("unable to restore RegsSonyDSP: unsupported savestate version\n");
        loader.NotifyError();

        return;
    }

    LoadChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    if (version == 1) {
        if (!chunk->IsAtEnd()) loader.NotifyError();
        return;
    }
    const bool savedAudio = chunk->GetBool();
    if ((savedAudio && (!AudioEnabled() || !LoadAudio(*chunk))) || !chunk->IsAtEnd()) {
        ResetMp3();
        loader.NotifyError();
    } else if (audioDeadline || pausedCycles) {
        ScheduleMp3();
    }
}

template <typename T>
void EmRegsSonyDSP::DoSave(T& savestate) {
    memoryStick.Save(savestate);

    typename T::chunkT* chunk = savestate.GetChunk(ChunkType::regsSonyDsp);
    if (!chunk) return;

    chunk->Put32(SAVESTATE_VERSION);

    SaveChunkHelper helper(*chunk);
    DoSaveLoad(helper);
    chunk->PutBool(AudioEnabled());
    if (AudioEnabled()) SaveAudio(*chunk);
}

template <typename T>
void EmRegsSonyDSP::DoSaveLoad(T& helper) {
    helper.Do(typename T::Pack16() << savedArguments[0] << savedArguments[1])
        .Do(typename T::Pack16() << savedArguments[2] << savedArguments[3])
        .Do(typename T::Pack16() << savedArguments[4] << savedArguments[5])
        .DoBool(isMounted);
}

uint8* EmRegsSonyDSP::GetRealAddress(emuptr address) {
    // We don't support direct access from outside.
    EmAssert(false);

    return 0;
}

emuptr EmRegsSonyDSP::GetAddressStart(void) { return baseAddress; }

uint32 EmRegsSonyDSP::GetAddressRange(void) { return ADDRESS_SPACE_SIZE; }

void EmRegsSonyDSP::SetSubBankHandlers(void) {
    INSTALL_HANDLER(StdRead, StdWrite, 0, ADDRESS_SPACE_SIZE);

    INSTALL_HANDLER(StdRead, IpcCmdWrite, REG_IPC_COMMAND, 2);
    INSTALL_HANDLER(StdRead, IpcStatusWrite, REG_IPC_STATUS, 2);
    INSTALL_HANDLER(StdRead, IrqMaskWrite, REG_INT_MASK, 2);
    INSTALL_HANDLER(StdRead, IrqStatusWrite, REG_INT_STATUS, 2);
    INSTALL_HANDLER(StdRead, ResetWrite, REG_RESET, 2);
}

bool EmRegsSonyDSP::SupportsImageInSlot(EmHAL::Slot slot, uint32 blocksTotal) {
    return slot == EmHAL::Slot::memorystick &&
           (stickBackend ? stickBackend->SupportsImage(blocksTotal) : MemoryStick::IsSizeRepresentable(blocksTotal));
}

void EmRegsSonyDSP::Mount(EmHAL::Slot slot, CardImage& cardImage) {
    if (slot != EmHAL::Slot::memorystick) return;
    if (stickBackend) {
        if (!stickBackend->Mount(cardImage)) return;
    } else {
        memoryStick.Mount(&cardImage);
    }

    isMounted = true;

    WRITE_REGISTER(REG_INT_STATUS, READ_REGISTER(REG_INT_STATUS) & ~INT_MS_EJECT);
    RaiseInt(INT_MS_INSERT);
}

void EmRegsSonyDSP::Unmount(EmHAL::Slot slot) {
    if (this->GetNextHandler()) this->GetNextHandler()->Unmount(slot);
    if (slot != EmHAL::Slot::memorystick) return;

    if (stickBackend) stickBackend->Unmount();
    else memoryStick.Unmount();

    isMounted = false;
    ResetMp3();

    WRITE_REGISTER(REG_INT_STATUS, READ_REGISTER(REG_INT_STATUS) & ~INT_MS_INSERT);
    RaiseInt(INT_MS_EJECT);
}

void EmRegsSonyDSP::Remount(EmHAL::Slot slot, CardImage& cardImage) {
    if (slot != EmHAL::Slot::memorystick) return;

    if (stickBackend) isMounted = stickBackend->Remount(cardImage);
    else memoryStick.Remount(&cardImage);
}

bool EmRegsSonyDSP::GetIrqLine() {
    return (READ_REGISTER(REG_INT_STATUS) & READ_REGISTER(REG_INT_MASK)) != 0;
}

uint32 EmRegsSonyDSP::StdRead(emuptr address, int size) {
    if (address - baseAddress < SHM_SPACE_START && size == 2)
        LOG_READ_ACCESS(address, size, DoStdRead(address, size));

    return DoStdRead(address, size);
}

void EmRegsSonyDSP::StdWrite(emuptr address, int size, uint32 value) {
    if (address - baseAddress < SHM_SPACE_START) LOG_WRITE_ACCESS(address, size, value);

    DoStdWrite(address, size, value);
}

inline void EmRegsSonyDSP::MarkPageDirty(emuptr address) {
    regsDirtyPages[address >> 13] |= (1 << ((address >> 10) & 0x07));
}

inline void EmRegsSonyDSP::MarkRangeDirty(emuptr base, uint32 size) {
    if (!size) return;
    const uint32 firstPage = base >> 10;
    const uint32 lastPage = (base + size - 1) >> 10;

    for (uint32 page = firstPage; page <= lastPage; page++)
        regsDirtyPages[page >> 3] |= (1 << (page & 0x07));
}

uint32 EmRegsSonyDSP::DoStdRead(emuptr address, int size) {
    if ((address + size - baseAddress) > ADDRESS_SPACE_SIZE) {
        gCPU68K->BusError(address, size, false);

        return 0;
    }

    uint8* realAddr = this->regs + (address - baseAddress);

    if (size == 1) return *realAddr;

    if (size == 2) return (*realAddr << 8) | *(realAddr + 1);

    return (*realAddr << 24) | (*(realAddr + 1) << 16) | (*(realAddr + 2) << 8) | *(realAddr + 3);
}

void EmRegsSonyDSP::DoStdWrite(emuptr address, int size, uint32 value) {
    if ((address + size - baseAddress) > ADDRESS_SPACE_SIZE) {
        gCPU68K->BusError(address, size, false);

        return;
    }

    uint8* realAddr = this->regs + (address - baseAddress);

    if (size == 1) {
        *realAddr = value;
        MarkPageDirty(address - baseAddress);
    } else if (size == 2) {
        *(realAddr++) = value >> 8;
        *(realAddr++) = value;
        MarkPageDirty(address - baseAddress);
    }

    else {
        *(realAddr++) = value >> 24;
        *(realAddr++) = value >> 16;
        *(realAddr++) = value >> 8;
        *(realAddr++) = value;

        MarkPageDirty(address - baseAddress);
        MarkPageDirty(address - baseAddress + 2);
    }
}

void EmRegsSonyDSP::IrqMaskWrite(emuptr address, int size, uint32 value) {
    if (size != 2) {
        StdWrite(address, size, value);

        cerr << "0x" << hex << address << " : unsupported write size " << dec << size << endl
             << flush;

        return;
    }

    const bool irqLineOld = GetIrqLine();

    StdWrite(address, size, value);

    const bool irqLineNew = GetIrqLine();
    if (irqLineOld != irqLineNew) irqChange.Dispatch(irqLineNew);
}

void EmRegsSonyDSP::IrqStatusWrite(emuptr address, int size, uint32 value) {
    LOG_WRITE_ACCESS(address, size, value);

    cerr << "unsupported write to int status register" << endl << flush;
}

void EmRegsSonyDSP::ResetWrite(emuptr address, int size, uint32 value) {
    ResetMp3();
    WRITE_REGISTER(REG_IPC_STATUS, IPC_STATUS_MASK);
}

void EmRegsSonyDSP::RaiseInt(uint16 flags) {
    const bool irqLineOld = GetIrqLine();

    WRITE_REGISTER(REG_INT_STATUS, READ_REGISTER(REG_INT_STATUS) | flags);

    const bool irqLine = GetIrqLine();
    if (irqLine != irqLineOld) irqChange.Dispatch(irqLine);
}

void EmRegsSonyDSP::ClearInt(uint16 flags) {
    const bool irqLineOld = GetIrqLine();

    WRITE_REGISTER(REG_INT_STATUS, READ_REGISTER(REG_INT_STATUS) & ~flags);

    const bool irqLine = GetIrqLine();
    if (irqLine != irqLineOld) irqChange.Dispatch(irqLine);
}

void EmRegsSonyDSP::IpcStatusWrite(emuptr address, int size, uint32 value) {
    StdWrite(address, size, value);

    if (size != 2) {
        cerr << "0x" << hex << address << " : unsupported write size " << dec << size << endl
             << flush;

        return;
    }

    ClearInt(INT_IPC_DONE);
}

void EmRegsSonyDSP::IpcCmdWrite(emuptr address, int size, uint32 value) {
    LOG_WRITE_ACCESS(address, size, value);

    if (size != 2) {
        cerr << "0x" << hex << address << " : unsupported write size " << dec << size << endl
             << flush;
        return;
    }

    IpcDispatch(value);
}

void EmRegsSonyDSP::IpcDispatch(uint16 cmd) {
#ifdef LOGGING
    cerr << "DSP dispatch command 0x" << hex << cmd << dec << endl << flush;
#endif

    WRITE_REGISTER(REG_IPC_RESULT_1, 0);
    WRITE_REGISTER(REG_IPC_RESULT_2, 0);
    WRITE_REGISTER(REG_IPC_RESULT_3, 0);
    WRITE_REGISTER(REG_IPC_RESULT_4, 0);
    WRITE_REGISTER(REG_IPC_RESULT_5, 0);
    WRITE_REGISTER(REG_IPC_RESULT_6, 0);

    bool raiseInt = true;

    if (AudioEnabled() && AudioCommand(cmd, raiseInt)) {
        if (raiseInt) RaiseInt(INT_IPC_DONE);
        return;
    }

    switch (cmd) {
        case IPC_COMMAND_UPLOAD_TYPE_1:
#ifdef LOGGING
            cerr << "DSP upload, type 1" << endl << flush;
#endif
            WRITE_REGISTER(REG_IPC_STATUS, (cmd << 10) & IPC_STATUS_MASK);
            break;

        case IPC_COMMAND_UPLOAD_TYPE_2:
#ifdef LOGGING
            cerr << "DSP upload, type 2" << endl << flush;
#endif
            WRITE_REGISTER(REG_IPC_STATUS, IPC_STATUS_MASK);
            break;

        case IPC_COMMAND_DSP_INIT:
#ifdef LOGGING
            cerr << "DSP init" << endl << flush;
#endif
            WRITE_REGISTER(REG_IPC_STATUS, (cmd << 10) & IPC_STATUS_MASK);
            break;

        case IPC_COMMAND_MS_SENSE:
#ifdef LOGGING
            cerr << "DSP memory stick sense" << endl << flush;
#endif
            WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
            break;

        case IPC_COMMAND_MS_READ_BOOT_BLOCK:
        case IPC_COMMAND_MS_READ_BOOT_BLOCK_ALT:
            DoCmdReadBootBlock(cmd);
            break;

        case IPC_COMMAND_MS_READ_OOB:
        case IPC_COMMAND_MS_READ_OOB_ALT:
            DoCmdReadOob(cmd);
            break;

        case IPC_COMMAND_MS_ERASE_BLOCK:
        case IPC_COMMAND_MS_ERASE_BLOCK_ALT: {
            uint16 block = READ_REGISTER(REG_IPC_ARG_1);
#ifdef LOGGING
            cerr << "erase block 0x" << hex << block << dec << endl << flush;
#endif

            if (!stickBackend) memoryStick.GetRegisters().SetBlock(block);
            if (stickBackend ? stickBackend->EraseBlock(block) : memoryStick.EraseBlock())
                WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
            else
                WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x0001);

            break;
        }

        case IPC_COMMAND_MS_READ_BLOCK_OOB:
        case IPC_COMMAND_MS_READ_BLOCK_OOB_ALT:
            DoCmdReadBlockOob(cmd);
            break;

        case IPC_COMMAND_MS_READ_BLOCK:
        case IPC_COMMAND_MS_READ_BLOCK_ALT:
            DoCmdReadBlock(cmd);
            break;

        case IPC_COMMAND_ESCAPE:
        case IPC_COMMAND_ESCAPE_ALT:
#ifdef LOGGING
            cerr << "IPC escape" << endl << flush;
#endif

            savedArguments[0] = READ_REGISTER(REG_IPC_ARG_1);
            savedArguments[1] = READ_REGISTER(REG_IPC_ARG_2);
            savedArguments[2] = READ_REGISTER(REG_IPC_ARG_3);
            savedArguments[3] = READ_REGISTER(REG_IPC_ARG_4);
            savedArguments[4] = READ_REGISTER(REG_IPC_ARG_5);
            savedArguments[5] = READ_REGISTER(REG_IPC_ARG_6);

            raiseInt = false;

            break;

        case IPC_COMMAND_MS_WRITE_BLOCK:
        case IPC_COMMAND_MS_WRITE_BLOCK_ALT:
            DoCmdWriteBlock(cmd);
            break;

        default:
            cerr << "unknown DSP command" << endl << flush;
            WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x000f);
            break;
    }

    if (raiseInt) RaiseInt(INT_IPC_DONE);
}

bool EmRegsSonyDSP::AudioCommand(uint16 cmd, bool& raiseInt) {
    const uint16 arg1 = READ_REGISTER(REG_IPC_ARG_1);
    const uint16 status = cmd & IPC_STATUS_MASK;
    switch (cmd) {
        case 0x5c85:  // Yosemite program upload
            WRITE_REGISTER(REG_IPC_STATUS, IPC_STATUS_MASK);
            return true;
        case 0xa085: case 0x4885:  // Select/reset the decoder
            ResetMp3();
            break;
        case kSzDecodeMp3: case kVzDecodeMp3:
            if (DecodeMp3(cmd)) {
                raiseInt = false;
                return true;
            }
            WRITE_REGISTER(REG_IPC_STATUS, status | 0x000f);
            return true;
        case 0xac00: case 0xcc00:  // Output transport
            if (arg1 & 0x8000) {
                ResetMp3();
            } else if ((arg1 & 0x4000) && !audioPaused) {
                const uint64 now = gCPU68K->CycleNow();
                if (audioDeadline) pausedCycles = audioDeadline > now ? audioDeadline - now : 1;
                audioDeadline = 0;
                audioPaused = true;
            } else if (!(arg1 & 0x4000) && audioPaused) {
                audioPaused = false;
                if (pausedCycles) audioDeadline = gCPU68K->CycleNow() + pausedCycles;
                pausedCycles = 0;
                if (audioDeadline) ScheduleMp3();
            }
            break;
        case 0xb000: case 0xd000: {  // Played MP3 sound units
            const auto count = OutputCount();
            WRITE_REGISTER(REG_IPC_RESULT_1, count >> 16);
            WRITE_REGISTER(REG_IPC_RESULT_2, count);
            break;
        }
        case 0xe400:  // Yosemite gain is unsigned full-scale Q16.
            volumeLeft = READ_REGISTER(REG_IPC_ARG_2);
            volumeRight = READ_REGISTER(REG_IPC_ARG_3);
            break;
        case 0xa400:  // Decode output format
        case 0xb400:  // SZ output route, with gain on the external DAC
        case 0xb800: case 0xec00:  // AOut filter and spectrum requests
            break;
        default:
            return false;
    }
    WRITE_REGISTER(REG_IPC_STATUS, status);
    return true;
}

bool EmRegsSonyDSP::DecodeMp3(uint16 cmd) {
    const uint32 start = 2u * READ_REGISTER(REG_IPC_ARG_1) + kMp3PacketHeader;
    const uint32 end = 2u * (uint32(READ_REGISTER(REG_IPC_ARG_2)) + 1);
    if (audioDeadline || pausedCycles || READ_REGISTER(kMp3RingBase) != (kMp3Tag >> 16) ||
        READ_REGISTER(kMp3RingBase + 2) != (kMp3Tag & 0xffff) ||
        start < kMp3RingBase + kMp3PacketHeader || end <= start || end > ADDRESS_SPACE_SIZE)
        return false;

    frameTail.insert(frameTail.end(), regs + start, regs + end);
    frondMp3::Decoder::Samples frame;
    size_t offset = 0;
    while (frameTail.size() - offset >= 4) {
        const uint8* data = frameTail.data() + offset;
        const unsigned bytes = frondMp3::FrameBytes(data);
        if (!bytes) {
            ++offset;
            continue;
        }
        if (bytes > frameTail.size() - offset) break;
        unsigned rate = 0;
        const unsigned count = decoder.Decode(data, bytes, frame, rate);
        offset += bytes;
        if (!count) continue;

        if (rate != inputRate) {
            ratePhase = 0;
            inputRate = rate;
        }
        for (unsigned index = 0; index < count; ++index) {
            ratePhase += kMixRate;
            while (ratePhase >= inputRate) {
                ratePhase -= inputRate;
                audioPcm.push_back(frame[index]);
            }
        }
        if (audioPcm.size() > kMaxPcmSamples) {
            ResetMp3();
            return false;
        }
        samplesPerFrame = count;
        ++pendingFrames;
    }
    frameTail.erase(frameTail.begin(), frameTail.begin() + offset);

    // The command consumes the compressed batch before the DAC finishes its buffered PCM.
    const bool lastBatch = READ_REGISTER(REG_IPC_ARG_3) == 1;
    const auto lead = lastBatch ? 0 : std::min<size_t>(kOutputLead, audioPcm.size());
    const auto ticks = gSession->GetClocksPerSecond();
    const auto delay = std::max<uint64>(1, uint64((audioPcm.size() - lead) * ticks / kMixRate));
    audioResult = cmd & IPC_STATUS_MASK;
    if (audioPaused) {
        pausedCycles = delay;
    } else {
        audioDeadline = gCPU68K->CycleNow() + delay;
        ScheduleMp3();
    }
    return true;
}

void EmRegsSonyDSP::ResetMp3() {
    decoder.Reset();
    frameTail.clear();
    audioPcm.clear();
    audioDeadline = pausedCycles = 0;
    outputFrames = pendingFrames = samplesPerFrame = ratePhase = inputRate = 0;
    audioResult = 0;
    audioPaused = false;
    EmHAL::RemoveCycleConsumer(&EmRegsSonyDSP::AudioCycle, this);
}

void EmRegsSonyDSP::ScheduleMp3() {
    EmHAL::AddCycleConsumer(&EmRegsSonyDSP::AudioCycle, this);
    if (audioDeadline) EmHAL::WakeAt(audioDeadline, gCPU68K->CycleNow());
}

void EmRegsSonyDSP::AudioCycle(void* self, uint64 cycles, bool) {
    static_cast<EmRegsSonyDSP*>(self)->CompleteMp3(cycles);
}

void EmRegsSonyDSP::CompleteMp3(uint64 cycles) {
    if (!audioDeadline || cycles < audioDeadline || (READ_REGISTER(REG_INT_STATUS) & INT_IPC_DONE)) return;

    audioDeadline = 0;
    outputFrames += pendingFrames;
    pendingFrames = 0;
    WRITE_REGISTER(REG_IPC_STATUS, audioResult);
    for (unsigned result = REG_IPC_RESULT_1; result <= REG_IPC_RESULT_6; result += 2)
        WRITE_REGISTER(result, 0);
    RaiseInt(INT_IPC_DONE);
}

uint32 EmRegsSonyDSP::OutputCount() const {
    const uint64 now = gCPU68K->CycleNow();
    const uint64 remaining = audioPaused ? pausedCycles : audioDeadline > now ? audioDeadline - now : 0;
    const auto clocks = gSession->GetClocksPerSecond();
    if (!pendingFrames || !samplesPerFrame || clocks <= 0) return outputFrames;

    // TPlayLib converts this count to samples using the number per MP3 frame.
    const auto waiting = std::ceil(remaining * double(inputRate) / (clocks * double(samplesPerFrame)));
    return outputFrames + pendingFrames - uint32(std::min<double>(pendingFrames, waiting));
}

void EmRegsSonyDSP::Mix(std::vector<int16_t>& samples) {
    if (audioPaused) return;
    const int gain = (int(volumeLeft) + volumeRight) / 2;
    for (auto& sample : samples) {
        if (audioPcm.empty()) break;
        sample = std::clamp(int(sample) + int(audioPcm.front()) * gain / 65535, -32768, 32767);
        audioPcm.pop_front();
    }
}

void EmRegsSonyDSP::WriteDacPins(uint8 oldPins, uint8 pins) {
    constexpr uint8 clock = 0x01, data = 0x02, select = 0x04;
    if ((oldPins & select) && !(pins & select)) {
        dacWord = dacBits = 0;
    } else if (!(oldPins & select) && (pins & select) && dacBits == 16) {
        const uint16 gain = (dacWord >> 8) * 257;
        if (uint8(dacWord) == 0x89) volumeLeft = gain;
        if (uint8(dacWord) == 0x8b) volumeRight = gain;
    }
    if (!(pins & select) && !(oldPins & clock) && (pins & clock) && dacBits < 16) {
        dacWord = (dacWord << 1) | bool(pins & data);
        ++dacBits;
    }
}

template <typename T>
bool EmRegsSonyDSP::AudioRegisters(T& helper) {
    helper.Do64(audioDeadline).Do64(pausedCycles).Do32(outputFrames).Do32(pendingFrames)
        .Do32(samplesPerFrame).Do32(ratePhase).Do32(inputRate).Do16(audioResult).Do16(dacWord)
        .Do16(volumeLeft).Do16(volumeRight).Do8(dacBits).DoBool(audioPaused);
    return decoder.SaveLoad(helper);
}

template <typename T>
void EmRegsSonyDSP::SaveAudio(T& chunk) {
    SaveChunkHelper helper(chunk);
    AudioRegisters(helper);
    chunk.Put32(frameTail.size());
    if (!frameTail.empty()) chunk.PutBuffer(frameTail.data(), frameTail.size());
    chunk.Put32(audioPcm.size());
    for (const auto sample : audioPcm) helper.Do16(sample);
}

bool EmRegsSonyDSP::LoadAudio(Chunk& chunk) {
    LoadChunkHelper helper(chunk);
    constexpr uint64 maxDelay = 4 * 70000000ull;
    const auto now = gCPU68K->CycleNow();
    if (!AudioRegisters(helper) || inputRate > 48000 || ratePhase >= std::max(inputRate, 1u) ||
        dacBits > 16 || pausedCycles > maxDelay || (audioDeadline > now && audioDeadline - now > maxDelay) ||
        (audioPaused && audioDeadline) ||
        (!audioPaused && pausedCycles) || pendingFrames > kMaxPcmSamples / 576 + 1 ||
        (samplesPerFrame && samplesPerFrame != 576 && samplesPerFrame != 1152) ||
        (pendingFrames && !samplesPerFrame) ||
        (audioResult && audioResult != (kSzDecodeMp3 & IPC_STATUS_MASK) &&
         audioResult != (kVzDecodeMp3 & IPC_STATUS_MASK)))
        return false;

    const auto compressed = chunk.Get32();
    if (compressed > kMaxFrameTail || chunk.HasError()) return false;
    frameTail.resize(compressed);
    if (compressed) chunk.GetBuffer(frameTail.data(), compressed);

    const auto pcmCount = chunk.Get32();
    if (pcmCount > kMaxPcmSamples || chunk.HasError()) return false;
    for (uint32 index = 0; index < pcmCount; ++index) {
        int16 sample;
        helper.Do16(sample);
        audioPcm.push_back(sample);
        if (chunk.HasError()) return false;
    }
    return true;
}

uint32 EmRegsSonyDSP::StickBlocks() const {
    return stickBackend ? stickBackend->Blocks() : memoryStick.BlocksTotal();
}

uint32 EmRegsSonyDSP::StickPagesPerBlock() const {
    return stickBackend ? stickBackend->PagesPerBlock() : memoryStick.PagesPerBlock();
}

bool EmRegsSonyDSP::ReadStickPage(uint32 block, uint32 page, uint8* data, uint8* extra) {
    if (stickBackend) return stickBackend->ReadPage(block, page, data, extra);
    auto& reg = memoryStick.GetRegisters();
    reg.SetBlock(block).SetPage(page);
    if (!memoryStick.PreparePage(data, !data)) return false;
    if (extra) memcpy(extra, reg.oob, sizeof(reg.oob));
    return true;
}

void EmRegsSonyDSP::DoCmdReadBootBlock(uint16 cmd) {
    WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x0001);

#ifdef LOGGING
    cerr << "read boot block" << endl << flush;
#endif

    uint16 shmBase = READ_REGISTER(REG_IPC_ARG_1) * 2;
    if (shmBase < SHM_SPACE_START) return;

    shmBase -= SHM_SPACE_START;
    if (shmBase + SHM_GET_BOOT_BLOCK_BLOB_SIZE > SHM_SPACE_SIZE) return;

    uint8* base = regs + SHM_SPACE_START + shmBase;
    memset(base, 0, SHM_GET_BOOT_BLOCK_BLOB_SIZE);
    MarkRangeDirty(SHM_SPACE_START + shmBase, SHM_GET_BOOT_BLOCK_BLOB_SIZE);

    if (!ReadStickPage(MemoryStick::BOOT_BLOCK, 0, base + SHM_BOOT_BLOCK_BASE) ||
        !ReadStickPage(MemoryStick::BOOT_BLOCK, 1, base + SHM_BOOT_BLOCK_BASE + 512)) return;

    const bool writeProtected = stickBackend && stickBackend->WriteProtected();
    if (cmd == IPC_COMMAND_MS_READ_BOOT_BLOCK_ALT) {
        // bit 14 encodes the RW switch --- high means R/W
        WRITE_REGISTER(REG_IPC_RESULT_2, writeProtected ? 0 : 0x4000);
    } else {
        // The stock slot driver reads bit 6 as write protected.
        WRITE_REGISTER(REG_IPC_RESULT_1, writeProtected ? 0x0040 : 0);
        WRITE_REGISTER(REG_IPC_RESULT_2, MemoryStick::BOOT_BLOCK_BACKUP);
    }

    WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
}

void EmRegsSonyDSP::DoCmdReadOob(uint16 cmd) {
    WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x0001);

#ifdef LOGGING
    cerr << "read OOB" << endl << flush;
#endif

    uint16 shmBase = READ_REGISTER(REG_IPC_ARG_3) * 2;
    if (shmBase < SHM_SPACE_START) return;

    shmBase -= SHM_SPACE_START;

    const uint32 blocksTotal = StickBlocks();
    if (shmBase + 4 * blocksTotal > SHM_SPACE_SIZE) return;

    uint8* base = regs + SHM_SPACE_START + shmBase;
    for (uint32 block = 0; block < blocksTotal; block++) {
        uint8 extra[9];
        if (!ReadStickPage(block, 0, nullptr, extra)) return;
        if (extra[2] == 0xff && extra[3] == 0xff && cmd == IPC_COMMAND_MS_READ_OOB) extra[3] = 0xfe;
        memcpy(base + 4 * block, extra, 4);
    }

    MarkRangeDirty(SHM_SPACE_START + shmBase, 4 * blocksTotal);

    WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
}

void EmRegsSonyDSP::DoCmdReadBlock(uint16 cmd) {
    WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x0001);

    uint16 block = READ_REGISTER(REG_IPC_ARG_1);
    uint16 shmBase = READ_REGISTER(REG_IPC_ARG_2) * 2;
    uint16 firstPage = READ_REGISTER(REG_IPC_ARG_3);
    uint16 lastPage = READ_REGISTER(REG_IPC_ARG_4);

#ifdef LOGGING
    cerr << hex << "block read block 0x" << block << " , first page 0x" << firstPage
         << " , last page 0x" << lastPage << " , pages per block 0x"
         << (int)memoryStick.PagesPerBlock() << dec << endl
         << flush;
#endif

    if (lastPage < firstPage || lastPage >= StickPagesPerBlock()) return;

    if (shmBase < SHM_SPACE_START) return;

    shmBase -= SHM_SPACE_START;
    if (shmBase + 512 * (lastPage - firstPage + 1) > SHM_SPACE_SIZE) return;

    uint8* base = regs + SHM_SPACE_START + shmBase;
    for (uint32 page = firstPage; page <= lastPage; page++) {
        if (!ReadStickPage(block, page, base)) return;
        base += 512;
    }

    MarkRangeDirty(SHM_SPACE_START + shmBase, (lastPage - firstPage + 1) * 512);

    WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
}

void EmRegsSonyDSP::DoCmdWriteBlock(uint16 cmd) {
    WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x0001);

    uint16 block;
    uint16 shmBase;
    uint16 firstPage;
    uint16 lastPage;
    uint16 oldBlock;
    uint16 logicalBlock;

    if (cmd == IPC_COMMAND_MS_WRITE_BLOCK) {
        block = READ_REGISTER(REG_IPC_ARG_1);
        shmBase = READ_REGISTER(REG_IPC_ARG_2) * 2;
        firstPage = READ_REGISTER(REG_IPC_ARG_3);
        lastPage = READ_REGISTER(REG_IPC_ARG_4);
        oldBlock = savedArguments[0];
        logicalBlock = savedArguments[2];
    } else {
        block = READ_REGISTER(REG_IPC_ARG_1);
        shmBase = READ_REGISTER(REG_IPC_ARG_4) * 2;
        firstPage = READ_REGISTER(REG_IPC_ARG_5);
        lastPage = READ_REGISTER(REG_IPC_ARG_6);
        oldBlock = READ_REGISTER(REG_IPC_ARG_2);
        logicalBlock = READ_REGISTER(REG_IPC_ARG_3);
    }

#ifdef LOGGING
    cerr << hex << "block write old block 0x" << oldBlock << " , new block 0x" << block
         << " , first page 0x" << firstPage << " , last page 0x" << lastPage
         << " , logical block 0x" << logicalBlock << " , shm base 0x" << shmBase << dec << endl
         << flush;
#endif

    if (oldBlock >= StickBlocks() && oldBlock != 0xffff) {
        cerr << "old block out of bounds" << endl << flush;
        return;
    }

    if (block >= StickBlocks()) {
        cerr << "new block out of bounds" << endl << flush;
        return;
    }

    if (firstPage > lastPage) {
        cerr << "fist page out of bounds" << endl << flush;
        return;
    }

    if (lastPage >= StickPagesPerBlock()) {
        cerr << "last page out of bounds" << endl << flush;
        return;
    }

    if (shmBase < SHM_SPACE_START) return;
    shmBase -= SHM_SPACE_START;

    if (shmBase + 512 * StickPagesPerBlock() > SHM_SPACE_SIZE) return;

    uint8* base = regs + SHM_SPACE_START + shmBase + firstPage * 512;
    if (stickBackend) {
        if (stickBackend->MoveBlock(block, oldBlock, logicalBlock, firstPage, lastPage, base))
            WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
        return;
    }

    MemoryStick::Registers& registers(memoryStick.GetRegisters());
    registers.SetBlock(block).SetLogicalBlock(logicalBlock);

    for (uint8 page = firstPage; page <= lastPage; page++) {
        registers.SetPage(page);
        if (!memoryStick.ProgramPage(base)) return;

        base += 512;
    }

    WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
}

void EmRegsSonyDSP::DoCmdReadBlockOob(uint16 cmd) {
    WRITE_REGISTER(REG_IPC_STATUS, (cmd & IPC_STATUS_MASK) | 0x0001);

    uint16 block = READ_REGISTER(REG_IPC_ARG_1);
#ifdef LOGGING
    cerr << "read block oob block 0x" << hex << block << endl << flush;
#endif

    uint8 extra[9];
    const uint16 page = stickBackend ? READ_REGISTER(REG_IPC_ARG_2) : 0;
    if (!ReadStickPage(block, page, nullptr, extra)) return;

    WRITE_REGISTER(REG_IPC_RESULT_1, (extra[0] << 8) | extra[1]);
    WRITE_REGISTER(REG_IPC_STATUS, cmd & IPC_STATUS_MASK);
}
