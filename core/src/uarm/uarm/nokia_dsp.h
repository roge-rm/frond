#ifndef FROND_NOKIA_DSP_H
#define FROND_NOKIA_DSP_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <vector>

#include "amr_encoder.h"
#include "../../common/radio/CallVoice.h"
#include "audio_input.h"

struct AudioQueue;
class NokiaTone;

// A compressed format's decoder on the host. One is made for each stream.
class NokiaDspDecoder {
   public:
    enum class Format : uint8_t { mp3, aac, amr, amrWide };
    // Raw AAC comes without headers, so its settings come apart.
    struct Settings { uint8_t rateIndex = 16, channels = 0, profile = 1; };
    struct Output {
        uint32_t rate = 0;
        std::vector<int16_t> pcm;  // Left and right in turn.
    };
    virtual ~NokiaDspDecoder() = default;
    // Takes the next bytes of the file and adds what they hold.
    virtual void decode(const uint8_t* data, size_t size, bool last, Output& output) = 0;
};

// The sound tasks of the DSP in Nokia's Series 80 phones, answered at a high level: players for sound
// and compressed files, the voice recorder, and the mixer they share.
namespace frondRadio { class PhoneLine; }

class NokiaDsp {
   public:
    static constexpr uint32_t outputRate = 44100;
    static constexpr uint32_t blockFrames = outputRate / 100;
    static constexpr unsigned streamCount = 16;
    static constexpr uint32_t recorderRate = 8000;

    using DecoderFactory = std::unique_ptr<NokiaDspDecoder> (*)(NokiaDspDecoder::Format, NokiaDspDecoder::Settings);
    // AAC and AMR need the host's codec library. Without a factory AMR plays silence for its length and AAC ends at once.
    static void setDecoderFactory(DecoderFactory factory);

    struct Message {
        uint32_t command = 0, first = 0, second = 0, node = 0;
    };
    // Gains after the DSP, 65536 for no change.
    struct Route {
        uint32_t speaker = 0;
        bool operator==(const Route& other) const {
            return speaker == other.speaker;
        }
    };

    explicit NokiaDsp(uint64_t clockHz) : blockClocks(clockHz / 100) {}

    void reset();
    // packet is the Bridge's request to make a task: its type, arguments and streams, in halfwords.
    void create(uint32_t node, const uint8_t* packet, size_t bytes);
    void remove(uint32_t node);
    bool has(uint32_t node) const;
    // A message to a task. The answers wait in messages().
    void message(const Message& message, uint64_t now);
    // A message to the mixer, which the board answers itself.
    void mixerMessage(const Message& message);
    // How many milliseconds a stream has played or recorded.
    uint32_t position(unsigned stream) const;
    std::deque<Message>& messages() { return outgoing; }

    // Buffers from the computer, by Bridge channel, and the channels that can take one.
    void receive(unsigned channel, const uint8_t* packet, size_t bytes, uint64_t now);
    uint16_t freeChannels() const;
    // Buffers to the computer.
    uint16_t readyChannels() const;
    std::vector<uint8_t> take(unsigned channel);

    // earlier is the clocks the machine ran before this DSP, for the marks in the queue.
    void setQueue(AudioQueue* to, uint64_t earlier) {
        queue = to;
        past = earlier;
    }
    void setRoute(const Route& next) { route = next; }
    // The phone's own tones play on the loudspeaker whatever the DSP does.
    void startTone(uint64_t now) { wake(now); }

    bool recording() const;
    uint64_t deadline() const { return nextBlock; }
    // Renders the block that is due. True if a tone came to its end.
    bool tick(uint64_t now, const AudioInputSource* input, bool fenced, NokiaTone* tone,
              frondRadio::PhoneLine* line = nullptr, uint32_t callGain = 0);

    template <class A> void archive(A& a);
    // Decoders are made again and fed what their last frames came from.
    void restored();

   private:
    enum class Kind : uint8_t { other, sound, mp3, aac, amr, amrWide, recorder, count };
    static constexpr uint8_t noChannel = 0xff;
    static constexpr size_t queuedPackets = 2, historyPackets = 12;

    struct Task {
        uint32_t node = 0;
        Kind kind = Kind::other;
        uint8_t input = noChannel, output = noChannel;
        uint8_t stream = 0, channels = 1;
        uint32_t rate = 8000;
        bool running = false, last = false;
        std::array<uint32_t, 2> settings{};
        std::deque<std::vector<uint8_t>> packets;
        // The packets decoded last, for a decoder made after a load.
        std::deque<std::vector<uint8_t>> history;
        // Decoded frames, left and right in turn. at is the next one due, and the ones before it feed the filter.
        std::vector<int16_t> pcm;
        uint32_t at = 0, fraction = 0;
        uint64_t played = 0;
        uint32_t gain = 0;
        uint8_t mode = 0;
        // Its last frame in the mix.
        std::array<int32_t, 2> edge{};
        std::unique_ptr<NokiaDspDecoder> decoder;
        std::unique_ptr<AmrEncoder> encoder;

        bool plays() const { return kind != Kind::other && kind != Kind::recorder; }
        bool ended() const { return last && at >= pcm.size() / 2; }
    };

    static Kind recognise(const std::vector<uint32_t>& inputWords, bool fromMicrophone, bool toMixer);
    Task* find(uint32_t node);
    void wake(uint64_t now);
    void decode(Task& task);
    void clear(Task& task);
    void release(Task& task);
    void start(Task& task, uint64_t now);
    bool render(Task& task, int32_t* mix);
    void record(Task& task, const AudioInputSource* input, bool fenced);
    void finish(Task& task);

    const uint64_t blockClocks;
    AudioQueue* queue = nullptr;
    uint64_t past = 0;
    std::vector<Task> tasks;
    std::deque<Message> outgoing;
    // Each stream's volume from the mixer, 32768 for no change.
    std::array<uint32_t, streamCount> volumes = filled();
    uint32_t muted = 0;
    // Where sound that was cut off left the output. It falls to 0 from there, so it doesn't click.
    std::array<int32_t, 2> tail{};
    Route route, heard;
    uint64_t nextBlock = UINT64_MAX;
    uint32_t quietBlocks = 0;
    frondRadio::CallVoice voice{outputRate};

    static constexpr std::array<uint32_t, streamCount> filled() {
        std::array<uint32_t, streamCount> v{};
        for (unsigned i = 0; i < streamCount; ++i) v[i] = 32768;
        return v;
    }
};

#endif
