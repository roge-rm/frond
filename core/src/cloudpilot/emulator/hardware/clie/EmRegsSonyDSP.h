#ifndef _EM_REGS_SONY_DSP_
#define _EM_REGS_SONY_DSP_

#include "EmCommon.h"
#include "EmEvent.h"
#include "EmHAL.h"
#include "EmRegs.h"
#include "FrondMp3Decoder.h"

#include <deque>
#include "MemoryStick.h"
#include "MemoryStickBackend.h"

class Chunk;

class EmRegsSonyDSP : public EmRegs, public EmHALHandler {
   public:
    static constexpr uint32 ADDRESS_SPACE_SIZE = 0x00010000;

   public:
    EmRegsSonyDSP(emuptr baseAddress);

    static void EnableAudio(bool enabled) { audioEnabled = enabled; }
    static bool AudioEnabled() { return audioEnabled; }
    static EmRegsSonyDSP* Active();

    void Initialize() override;
    void Dispose() override;
    void ScaleCycles(uint32 factor) override;
    void FlushTimers(double scale) override;
    void Reset(Bool hardwareReset) override;

    void Save(Savestate<ChunkType>&) override;
    void Save(SavestateProbe<ChunkType>&) override;
    void Load(SavestateLoader<ChunkType>&) override;

    uint8* GetRealAddress(emuptr address) override;
    emuptr GetAddressStart(void) override;
    uint32 GetAddressRange(void) override;
    void SetSubBankHandlers(void) override;

    bool SupportsImageInSlot(EmHAL::Slot slot, uint32 blocksTotal) override;
    void Mount(EmHAL::Slot slot, CardImage& cardImage) override;
    void Unmount(EmHAL::Slot slot) override;
    void Remount(EmHAL::Slot, CardImage& cardImage) override;

    bool GetIrqLine();
    bool Playing() const { return !audioPaused && !audioPcm.empty(); }
    void Mix(std::vector<int16_t>& samples);
    void WriteDacPins(uint8 oldPins, uint8 pins);

   public:
    EmEvent<bool> irqChange;

   protected:
    uint32 StdRead(emuptr address, int size);
    void StdWrite(emuptr address, int size, uint32 value);

   private:
    template <typename T>
    void DoSave(T& savestate);

    template <typename T>
    void DoSaveLoad(T& helper);

    inline void MarkPageDirty(emuptr address);
    inline void MarkRangeDirty(emuptr base, uint32 size);

    uint32 DoStdRead(emuptr address, int size);
    void DoStdWrite(emuptr address, int size, uint32 value);

    void IrqMaskWrite(emuptr address, int size, uint32 value);
    void IrqStatusWrite(emuptr address, int size, uint32 value);

    void ResetWrite(emuptr address, int size, uint32 value);

    void RaiseInt(uint16 flags);
    void ClearInt(uint16 flags);

    void IpcStatusWrite(emuptr address, int size, uint32 value);
    void IpcCmdWrite(emuptr address, int size, uint32 value);
    void IpcDispatch(uint16 cmd);

    bool AudioCommand(uint16 cmd, bool& raiseInt);
    bool DecodeMp3(uint16 cmd);
    void ResetMp3();
    static void AudioCycle(void* self, uint64 cycles, bool sleeping);
    void CompleteMp3(uint64 cycles);
    void ScheduleMp3();
    uint32 OutputCount() const;

    template <typename T>
    void SaveAudio(T& chunk);

    bool LoadAudio(Chunk& chunk);

    template <typename T>
    bool AudioRegisters(T& helper);

    void DoCmdReadBootBlock(uint16 cmd);
    void DoCmdReadOob(uint16 cmd);
    void DoCmdReadBlock(uint16 cmd);
    void DoCmdWriteBlock(uint16 cmd);
    void DoCmdReadBlockOob(uint16 cmd);

   private:
    uint8* regs;
    uint8* regsDirtyPages;
    uint16 savedArguments[6];

    emuptr baseAddress;

    uint32 StickBlocks() const;
    uint32 StickPagesPerBlock() const;
    bool ReadStickPage(uint32 block, uint32 page, uint8* data, uint8* extra = nullptr);

    MemoryStick memoryStick;
    std::unique_ptr<MemoryStickBackend> stickBackend;

    bool isMounted{false};

    inline static bool audioEnabled{false};
    frondMp3::Decoder decoder;
    std::vector<uint8> frameTail;
    std::deque<int16> audioPcm;
    uint64 audioDeadline{0};
    uint64 pausedCycles{0};
    uint32 outputFrames{0};
    uint32 pendingFrames{0};
    uint32 samplesPerFrame{0};
    uint32 ratePhase{0};
    uint32 inputRate{0};
    uint16 audioResult{0};
    uint16 dacWord{0};
    uint16 volumeLeft{65535};
    uint16 volumeRight{65535};
    uint8 dacBits{0};
    bool audioPaused{false};

   private:
    EmRegsSonyDSP(const EmRegsSonyDSP&);
    EmRegsSonyDSP(EmRegsSonyDSP&&);
    EmRegsSonyDSP& operator=(const EmRegsSonyDSP&);
    EmRegsSonyDSP& operator=(EmRegsSonyDSP&&);
};

#endif  // _EM_REGS_SONY_DSP_
