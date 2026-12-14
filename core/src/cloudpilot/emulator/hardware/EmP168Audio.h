#ifndef EM_P168_AUDIO_H
#define EM_P168_AUDIO_H

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "FrondMp3Decoder.h"
#include "savestate/ChunkType.h"

class CardImage;
template <typename> class Savestate;
template <typename> class SavestateLoader;
template <typename> class SavestateProbe;

class EmP168Audio {
   public:
    void Reset();
    void CardRemoved();
    void Command(const uint8_t* request, unsigned length, CardImage* card);
    unsigned ResponseSize() const { return responseSize; }
    uint8_t ResponseNibble(unsigned nibble) const;
    bool MessagePending() const { return message != 0; }
    void Ready() { message = 1; }

    bool Playing() const { return playback == Playback::playing; }
    unsigned RecordingRate() const { return recording ? sampleRate : 0; }
    void Capture(uint32_t cycles, uint32_t clock, const std::function<int16_t(unsigned)>& pull);
    void Mix(std::vector<int16_t>& output, unsigned outputRate, CardImage* card);

    void Save(Savestate<ChunkType>& state);
    void Save(SavestateProbe<ChunkType>& state);
    void Load(SavestateLoader<ChunkType>& state);

   private:
    enum class Playback : uint8_t { stopped, playing, paused };

    void Reply(unsigned bytes);
    void Time(unsigned offset, uint32_t seconds);
    void Value(unsigned offset, uint32_t value, unsigned bytes);
    bool ReadTrack(CardImage* card, unsigned index);
    bool StartTrack(CardImage* card, unsigned index);
    bool MoveTrack(CardImage* card, int direction, bool finished);
    void Stop(CardImage* card);
    void Record(const uint8_t* command, unsigned length, CardImage* card);
    bool WriteRecording(CardImage* card);
    bool NextSamples();
    void ResetStream();

    template <typename State> void SaveState(State& state);
    template <typename Helper> bool StateFields(Helper& helper);

    std::array<uint8_t, 64> response{};
    unsigned responseSize{};
    std::array<uint8_t, 32> playlist{}, played{};
    uint8_t message{}, mode{}, volume{16}, playMode{}, song{}, trackCount{}, recordError{};
    Playback playback{Playback::stopped};
    bool recording{}, wave{}, validPlaylist{};
    unsigned sampleRate{}, pcmCount{}, pcmIndex{}, phase{};
    uint32_t offset{}, elapsedSamples{}, capturePhase{}, cardSerial{}, shuffleState{0x6d2b79f5};
    std::vector<uint8_t> track;
    std::vector<int16_t> capture;
    std::array<char, 13> recordName{};
    std::array<uint8_t, 6> recordDate{};
    frondMp3::Decoder decoder;
    frondMp3::Decoder::Samples pcm{};
};

#endif
