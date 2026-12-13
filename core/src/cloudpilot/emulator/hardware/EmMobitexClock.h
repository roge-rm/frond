#ifndef EmMobitexClock_h
#define EmMobitexClock_h

#include "EmCPU68K.h"
#include "EmSession.h"
#include "radio/MobitexClock.h"

class EmMobitexClock {
   public:
    EmMobitexClock()
        : rateChange(gSession->onClockRateChange.AddHandler(
              [this](uint32 rate) { clock.SetRate(gCPU68K->CycleNow(), rate); })) {}
    ~EmMobitexClock() { gSession->onClockRateChange.RemoveHandler(rateChange); }

    EmMobitexClock(const EmMobitexClock&) = delete;
    EmMobitexClock& operator=(const EmMobitexClock&) = delete;

    uint64 Now() { return clock.Now(gCPU68K->CycleNow()); }

    void Reset() { clock.Reset(gCPU68K->CycleNow(), gSession->GetClocksPerSecond()); }

    template <typename Chunk>
    void Save(Chunk& chunk) {
        clock.Save(chunk, gCPU68K->CycleNow());
    }

    template <typename Chunk>
    bool Load(Chunk& chunk) {
        return clock.Load(chunk, gCPU68K->CycleNow(), gSession->GetClocksPerSecond());
    }

   private:
    frondRadio::MobitexClock clock;
    EmEvent<uint32>::HandleT rateChange;
};

#endif
