#ifndef FROND_LINDA_DSP_DIAG_H
#define FROND_LINDA_DSP_DIAG_H

#include <cstdint>

class LindaDspDiagnostic {
   public:
    // The ARM provides the shared 4 KiB of DSP RAM, still owned by the machine.
    void setRunning(bool enabled, uint8_t* sharedRam, uint64_t clocks);
    void advance(uint64_t clocks);
    bool active() const {
        return receiving() || codecPhase != CodecPhase::idle || loaderStart || mailboxService || ringService;
    }
    bool receiving() const { return remainingWords != 0; }
    uint32_t checksum() const { return sum; }
    bool checksumReady() const { return ready; }
    bool takeMailboxIrq();
    void signalMailbox(uint64_t clocks);
    void signalRing(uint64_t clocks);
    bool takeRingFiq();

   private:
    friend class LindaMachine;
    enum class CodecPhase { idle, reset, initialId, ready, finalId };
    void advanceCodec(uint64_t clocks);
    void startCodecRead(CodecPhase phase, uint64_t clocks);

    uint8_t* ram = nullptr;
    CodecPhase codecPhase = CodecPhase::idle;
    uint64_t codecDeadline = 0;
    uint64_t loaderStart = 0;
    uint64_t mailboxService = 0;
    uint64_t ringService = 0;
    uint16_t programScratch = 0;
    uint32_t sum = 0;
    uint32_t remainingWords = 0;
    uint16_t wordsPerBlock = 0;
    bool secondBuffer = false;
    bool running = false;
    bool ready = false;
    bool mailboxIrq = false;
    bool ringFiq = false;
    bool loaderReady = false;
};

#endif
