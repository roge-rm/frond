#ifndef EM_SZ_MMC_H
#define EM_SZ_MMC_H

#include <array>
#include <memory>
#include <vector>

#include "EmCommon.h"
#include "savestate/ChunkType.h"

class CardImage;
struct VSD;
template <typename> class Savestate;
template <typename> class SavestateLoader;
template <typename> class SavestateProbe;

class EmSZMmc {
   public:
    EmSZMmc();
    ~EmSZMmc();

    void Reset();
    void Attach(CardImage* image, bool restore);
    void SetBusConnected(bool connected);
    void Advance(uint64 now);
    uint64 Deadline() const { return deadline; }
    bool Interrupt() const;
    uint16 Read(unsigned offset);
    void Write(unsigned offset, uint16 value, uint64 now, uint32 cpuPerSysClock);

    void Save(Savestate<ChunkType>& state);
    void Save(SavestateProbe<ChunkType>& state);
    void Load(SavestateLoader<ChunkType>& state);
    bool SavedCardMatches(uint32 blocks, bool legacyMmc = false) const;

   private:
    template <typename State> void SaveState(State& state);
    template <typename Helper> void StateFields(Helper& helper);

    void Start(uint64 now, uint32 cpuPerSysClock);
    void FinishCommand();
    uint16 ReadData();
    void WriteData(uint16 word);
    void FinishBlock();
    void FailData();
    void Stop();

    struct FreeCard {
        void operator()(VSD*) const;
    };
    std::unique_ptr<VSD, FreeCard> card;
    std::vector<uint8> savedCard;
    CardImage* image{};

    uint16 control{}, status{}, rate{}, format{}, responseTimeout{}, readTimeout{},
           blockLength{}, blockCount{}, mask{}, command{}, argHigh{}, argLow{}, partialFull{};
    uint16 transferLength{}, blocksLeft{}, dataOffset{};
    bool busConnected{true};
    bool writeData{}, running{}, commandPending{};
    uint64 deadline{~uint64(0)};
    uint8 responseSize{}, responseOffset{};
    std::array<uint16, 8> response{};
    std::array<uint8, 512> data{};
};

#endif
