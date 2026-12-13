#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

#include "EmRegs.h"
extern "C" {
#include "../../../shine/src/lib/layer3.h"
}

#include "../../../../../../vendor/minimp3/minimp3.h"

class EmRegsAcerDSP : public EmRegs {
   public:
    static constexpr emuptr Base = 0x10800000;
    static constexpr unsigned RecordRate = 44100;
    EmRegsAcerDSP(std::function<bool()> selected, std::function<void(bool)> interrupt)
        : selected(std::move(selected)), interrupt(std::move(interrupt)) {}
    ~EmRegsAcerDSP() override;

    void Reset(Bool hardwareReset) override;
    void Save(Savestate<ChunkType>& savestate) override;
    void Save(SavestateProbe<ChunkType>& savestate) override;
    void Load(SavestateLoader<ChunkType>& loader) override;
    uint8* GetRealAddress(emuptr address) override;
    emuptr GetAddressStart() override;
    uint32 GetAddressRange() override;
    void SetSubBankHandlers() override;

    bool Playing() const;
    bool Recording() const { return encoder != nullptr; }
    void Capture(uint32_t cycles, uint32_t clocks, const std::function<int16_t()>& sample);
    void Mix(std::vector<int16_t>& samples, unsigned outputRate);

   private:
    uint32 Read(emuptr address, int size);
    void Write(emuptr address, int size, uint32 value);
    uint8 ReadByte(unsigned offset);
    void WriteByte(unsigned offset, uint8 value);
    void SelectAddress(uint16 next);
    uint16 ReadData() const;
    void WriteData(uint16 value);
    bool Decode();
    void ClearPlayback();
    void Encode();
    void StartRecording();
    static shine_t CreateEncoder(unsigned bitrate);
    void StopRecording();
    void SignalRecord();
    void ReleaseRecordBank();
    void SetInterrupt(bool asserted);
    template <typename State> void DoSave(State& savestate);
    template <typename Helper> void DoRegisters(Helper& helper);
    template <typename Helper> bool DoDecoder(Helper& helper);
    template <typename Helper> void DoEncoder(Helper& helper);

    std::function<bool()> selected;
    std::function<void(bool)> interrupt;
    uint8 addressHigh{}, dataHigh{}, space{}, controlByte{};
    uint16 address{}, readWord{}, reply{}, parameter{}, commandWord{}, volume{40};
    uint16 runType{};
    int32_t filling{-1};
    bool irqAsserted{};
    std::array<std::vector<uint8_t>, 2> buffers;
    std::vector<uint8_t> stream;
    std::array<uint32_t, 2> end{};
    uint32_t consumed{};
    bool playing{};
    mp3dec_t decoder{};
    std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm{};
    unsigned pcmPosition{}, pcmCount{}, pcmRate{}, phase{};

    shine_t encoder{};
    unsigned recordBitrate{64}, recordPcmCount{}, recordBank{}, recordOffset{}, recordTail{};
    uint16 recordReply{};
    uint32_t captureRemainder{};
    bool recordReady{}, readingRecord{}, recordFinished{};
    std::array<int16_t, SHINE_MAX_SAMPLES> recordPcm{};
    std::vector<uint8_t> recorded;
};
