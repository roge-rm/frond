#ifndef _EM_REGS_SZ_LP168_
#define _EM_REGS_SZ_LP168_

#include "EmRegsSZ.h"
#include "EmP168Audio.h"

#include <array>

class EmRegsSZLP168 : public EmRegsSZ {
   public:
    EmRegsSZLP168();
    virtual ~EmRegsSZLP168(void);

   public:
    void Reset(Bool hardwareReset) override;
    void SetSubBankHandlers() override;
    void Save(Savestate<ChunkType>& state) override;
    void Save(SavestateProbe<ChunkType>& state) override;
    void Load(SavestateLoader<ChunkType>& state) override;
    unsigned RecordingRate() const { return audio.RecordingRate(); }
    bool Playing() const { return audio.Playing(); }
    void Capture(uint32 cycles, uint32 clock, const std::function<int16_t(unsigned)>& pull);
    void Mix(std::vector<int16_t>& samples, unsigned outputRate);
    void PortDataChanged(int port, uint8 oldValue, uint8 newValue) override;
    void DispatchButtonEvent(ButtonEvent event) override;
    void SetHold(bool on);
    bool Hold() const;
    Bool GetLineDriverState(EmUARTDeviceType type) override;
    EmUARTDeviceType GetUARTDevice(int uart) override;
    Bool GetLCDScreenOn(void) override;
    Bool GetLCDBacklightOn(void) override;

    uint8 GetPortInputValue(int port) override;
    bool SupportsImageInSlot(EmHAL::Slot slot, uint32 blocks) override;
    void Mount(EmHAL::Slot slot, CardImage& image) override;
    void Remount(EmHAL::Slot slot, CardImage& image) override;
    void Unmount(EmHAL::Slot slot) override;

    void GetKeyInfo(int* numRows, int* numCols, uint16* keyMap, Bool* rows) override;

   protected:
    uint8 GetKeyBits() override;
    uint16 ButtonToBits(ButtonEvent::Button button) override;
    uint16 GetADCValueU() override;
    uint8 BidirectionalEdgePins(char port) const override;

   private:
    void AudioDirectionWrite(emuptr address, int size, uint32 value);
    void AudioMessageMaskWrite(emuptr address, int size, uint32 value);
    void AudioMessageStatusWrite(emuptr address, int size, uint32 value);
    void AudioIrqMaskWrite(emuptr address, int size, uint32 value);
    void AudioIrqStatusWrite(emuptr address, int size, uint32 value);
    void AudioStrobe();
    void AudioCommand();
    void AudioNotify();
    bool AudioOwnsCard();
    CardImage* AudioCard();
    template <typename State> void SaveAudio(State& state);
    EmP168Audio audio;

    std::array<uint8, 64> audioRequest{};
    unsigned audioRequestSize{}, audioResponseNibble{};
    uint8 audioNibble{};
    bool audioHalf{}, audioAck{}, audioNotified{};

    void LatchPortGEdge(uint8 pin, bool high);
};

#endif  // _EM_REGS_SZ_LP168_
