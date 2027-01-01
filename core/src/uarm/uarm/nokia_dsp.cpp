#include "nokia_dsp.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>
#include <utility>

#include "../../../../vendor/minimp3/minimp3.h"
#include "audio_queue.h"
#include "machine_state_archive.h"
#include "nokia_tone.h"
#include "../../common/radio/PhoneLine.h"

namespace {
constexpr uint32_t unityGain = 32768, unityRoute = 65536;
// The first block after a silence has no level to change from.
constexpr uint32_t noLevel = UINT32_MAX;
constexpr size_t maxPacketBytes = 0xff6c, maxTasks = 32, maxPcm = 1 << 18;
constexpr unsigned recorderBlock = NokiaDsp::recorderRate / 100;
// The mixer stops asking for blocks after half a second with nothing to play.
constexpr uint32_t quietLimit = 50;

NokiaDsp::DecoderFactory decoderFactory = nullptr;

uint16_t half(const uint8_t* p) { return uint16_t(p[0] | p[1] << 8); }

// A windowed sinc between 44,100 Hz and a stream's rate: 16 taps at 256 steps between two frames.
constexpr unsigned taps = 16, before = taps / 2 - 1, phases = 256;
using Filter = std::array<std::array<int32_t, taps>, phases + 1>;

Filter makeFilter(double cutoff) {
    constexpr double pi = 3.14159265358979323846, beta = 7;
    const auto bessel = [](double x) {
        double sum = 1, term = 1;
        for (int k = 1; k < 30; ++k) {
            term *= x * x / (4.0 * k * k);
            sum += term;
        }
        return sum;
    };
    Filter filter{};
    for (unsigned p = 0; p <= phases; ++p) {
        std::array<double, taps> row{};
        double sum = 0;
        for (unsigned t = 0; t < taps; ++t) {
            const double x = double(t) - before - double(p) / phases;
            const double edge = x / (taps / 2);
            const double window = std::abs(edge) >= 1 ? 0 : bessel(beta * std::sqrt(1 - edge * edge)) / bessel(beta);
            row[t] = window * (x == 0 ? cutoff : std::sin(pi * cutoff * x) / (pi * x));
            sum += row[t];
        }
        for (unsigned t = 0; t < taps; ++t) filter[p][t] = int32_t(std::lround(row[t] / sum * 32768));
    }
    return filter;
}

// Keeps what is above the output's half rate out.
const Filter& filterFor(uint32_t rate) {
    static const Filter up = makeFilter(0.92), down = makeFilter(0.92 * NokiaDsp::outputRate / 48000);
    return rate > NokiaDsp::outputRate ? down : up;
}

int16_t clip(int64_t value) { return int16_t(std::clamp<int64_t>(value, INT16_MIN, INT16_MAX)); }

class Mp3Decoder final : public NokiaDspDecoder {
   public:
    Mp3Decoder() { mp3dec_init(&decoder); }
    void decode(const uint8_t* data, size_t size, bool last, Output& output) override {
        // The longest frame and the header after it, which minimp3 wants to see.
        constexpr size_t lookAhead = 1800;
        bytes.insert(bytes.end(), data, data + size);
        size_t at = 0;
        std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm;
        while (at < bytes.size() && (last || bytes.size() - at >= lookAhead)) {
            mp3dec_frame_info_t info{};
            const int frames = mp3dec_decode_frame(&decoder, bytes.data() + at, int(bytes.size() - at), pcm.data(), &info);
            if (!info.frame_bytes) break;
            at += size_t(info.frame_bytes);
            if (!frames) continue;
            output.rate = uint32_t(info.hz);
            for (int i = 0; i < frames; ++i) {
                output.pcm.push_back(pcm[size_t(i * info.channels)]);
                output.pcm.push_back(pcm[size_t(i * info.channels + info.channels - 1)]);
            }
        }
        bytes.erase(bytes.begin(), bytes.begin() + std::ptrdiff_t(at));
    }

   private:
    mp3dec_t decoder{};
    std::vector<uint8_t> bytes;
};
}  // namespace

void NokiaDsp::setDecoderFactory(DecoderFactory factory) { decoderFactory = factory; }

void NokiaDsp::reset() {
    tasks.clear();
    outgoing.clear();
    volumes = filled();
    muted = 0;
    voice.Reset();
}

NokiaDsp::Task* NokiaDsp::find(uint32_t node) {
    const auto at = std::find_if(tasks.begin(), tasks.end(), [&](const Task& t) { return t.node == node; });
    return at == tasks.end() ? nullptr : &*at;
}

bool NokiaDsp::has(uint32_t node) const {
    return std::any_of(tasks.begin(), tasks.end(), [&](const Task& t) { return t.node == node; });
}

// Tasks load at any address, so their streams tell them apart. Each format has its own buffer size.
NokiaDsp::Kind NokiaDsp::recognise(const std::vector<uint32_t>& inputWords, bool fromMicrophone, bool toMixer) {
    if (fromMicrophone && !toMixer) return Kind::recorder;
    if (!toMixer) return Kind::other;
    for (const uint32_t words : inputWords) switch (words) {
            case 0xc02: return Kind::sound;
            case 0x9c6: return Kind::mp3;
            case 0x5de: return Kind::aac;
            case 0x3c:
            case 0x3d: return Kind::amr;
            case 0x3b: return Kind::amrWide;
        }
    return Kind::other;
}

// After the type and two counts come the arguments, five words of memory settings, then for the
// inputs and the outputs a count and the place of each stream: buffer size, buffers, segment, alignment,
// timeout and name. A place counts halfwords from the first count.
void NokiaDsp::create(uint32_t node, const uint8_t* packet, size_t bytes) {
    constexpr size_t argumentCount = 14, arguments = 16, settings = 10, placeBase = 6, nameAt = 10;
    constexpr size_t maxStreams = 4, maxName = 12;
    const size_t size = bytes / 2;
    const auto word = [&](size_t at) { return at < size ? half(packet + 2 * at) : uint16_t(0); };
    const auto dword = [&](size_t at) { return uint32_t(word(at)) << 16 | word(at + 1); };
    Task task;
    task.node = node;
    size_t at = arguments + (std::min<size_t>(dword(argumentCount), 64) + 1) / 2 * 2 + settings;
    std::vector<uint32_t> inputWords;
    bool fromMicrophone = false, toMixer = false;
    for (const bool input : {true, false}) {
        const size_t count = std::min<size_t>(dword(at), maxStreams);
        at += 2;
        for (size_t i = 0; i < count; ++i, at += 2) {
            const size_t stream = placeBase + dword(at);
            std::string name;
            for (size_t c = 0; c < maxName && word(stream + nameAt + c); ++c) name += char(word(stream + nameAt + c));
            if (name.compare(0, 5, "/host") == 0) {
                const int channel = std::atoi(name.c_str() + 5);
                auto& place = input ? task.input : task.output;
                if (channel > 0 && channel < 16 && place == noChannel) place = uint8_t(channel);
            }
            fromMicrophone |= input && name == "/xabus";
            toMixer |= !input && name == "/mixer";
            if (input) inputWords.push_back(dword(stream));
        }
    }
    task.kind = recognise(inputWords, fromMicrophone, toMixer);
    remove(node);
    if (tasks.size() == maxTasks) tasks.erase(tasks.begin());
    tasks.push_back(std::move(task));
}

void NokiaDsp::remove(uint32_t node) {
    if (auto* task = find(node)) release(*task);
    tasks.erase(std::remove_if(tasks.begin(), tasks.end(), [&](const Task& t) { return t.node == node; }), tasks.end());
}

void NokiaDsp::clear(Task& task) {
    task.packets.clear();
    task.history.clear();
    task.pcm.clear();
    task.at = task.fraction = 0;
    task.last = false;
    task.decoder.reset();
    task.encoder.reset();
}

void NokiaDsp::release(Task& task) {
    for (unsigned side = 0; side < 2; ++side) tail[side] += std::exchange(task.edge[side], 0);
}

void NokiaDsp::start(Task& task, uint64_t now) {
    task.running = true;
    // Going on in the middle of a sound fades in.
    task.gain = task.played ? 0 : UINT32_MAX;
    wake(now);
}

void NokiaDsp::finish(Task& task) {
    constexpr uint32_t soundEnded = 8, fileEnded = 4, voiceEnded = 7;
    const bool voice = task.kind == Kind::amr || task.kind == Kind::amrWide;
    outgoing.push_back({task.kind == Kind::sound ? soundEnded : voice ? voiceEnded : fileEnded, 0, 0, task.node});
    task.running = false;
    release(task);
    clear(task);
}

// Each kind of task has its own numbers for the same few commands.
void NokiaDsp::message(const Message& message, uint64_t now) {
    auto* const task = find(message.node);
    if (!task) return;
    struct Commands { uint8_t stream, rate, settings, start, pause, stop; };
    constexpr uint8_t none = 0xff;
    constexpr Commands sound{6, 7, none, 3, 4, 1}, file{1, 2, 0x0f, 3, 5, 6}, voice{1, 2, none, 3, 4, 5},
        recorder{1, 2, 5, 3, none, 4};
    // The sound task goes both ways, and has a second command to start it.
    constexpr uint32_t startEither = 2;
    const Commands* commands = nullptr;
    switch (task->kind) {
        case Kind::sound: commands = &sound; break;
        case Kind::mp3:
        case Kind::aac: commands = &file; break;
        case Kind::amr:
        case Kind::amrWide: commands = &voice; break;
        case Kind::recorder: commands = &recorder; break;
        case Kind::other:
        case Kind::count: return;
    }
    if (message.command == commands->stream) {
        task->stream = uint8_t(std::min<uint32_t>(message.first, streamCount - 1));
    } else if (message.command == commands->rate) {
        task->rate = std::clamp<uint32_t>(message.first, 4000, 96000);
        // 1 for mono. Two channels are 2 for the sound task and 3 for the rest.
        task->channels = message.second > 1 ? 2 : 1;
    } else if (message.command == commands->settings) {
        task->settings = {message.first, message.second};
        if (task->kind == Kind::recorder) task->mode = uint8_t(std::min<uint32_t>(message.first, AmrEncoder::modes - 1));
    } else if (message.command == commands->start || (task->kind == Kind::sound && message.command == startEither)) {
        start(*task, now);
    } else if (message.command == commands->pause) {
        task->running = false;
        release(*task);
    } else if (message.command == commands->stop) {
        // The computer waits to hear that the recorder is done, and for nothing from the players.
        if (task->kind == Kind::recorder) return finish(*task);
        task->running = false;
        release(*task);
        clear(*task);
    }
}

void NokiaDsp::mixerMessage(const Message& message) {
    constexpr uint32_t volume = 4, mute = 5, unmute = 6;
    if (message.first >= streamCount) return;
    if (message.command == volume) volumes[message.first] = std::min(message.second, unityGain);
    else if (message.command == mute) muted |= 1u << message.first;
    else if (message.command == unmute) muted &= ~(1u << message.first);
}

void NokiaDsp::wake(uint64_t now) {
    quietBlocks = 0;
    if (nextBlock != UINT64_MAX) return;
    nextBlock = now;
    heard.speaker = noLevel;
}

bool NokiaDsp::recording() const {
    return std::any_of(tasks.begin(), tasks.end(), [](const Task& t) { return t.kind == Kind::recorder && t.running; });
}

uint32_t NokiaDsp::position(unsigned stream) const {
    for (auto task = tasks.rbegin(); task != tasks.rend(); ++task)
        if (task->stream == stream && task->kind != Kind::other) return uint32_t(task->played * 1000 / task->rate);
    return 0;
}

uint16_t NokiaDsp::freeChannels() const {
    uint16_t free = 1;
    for (const auto& task : tasks)
        if (task.input != noChannel && task.packets.size() < queuedPackets) free |= uint16_t(1u << task.input);
    return free;
}

uint16_t NokiaDsp::readyChannels() const {
    uint16_t ready = 0;
    for (const auto& task : tasks)
        if (task.kind == Kind::recorder && task.output != noChannel && !task.packets.empty()) ready |= uint16_t(1u << task.output);
    return ready;
}

std::vector<uint8_t> NokiaDsp::take(unsigned channel) {
    for (auto& task : tasks)
        if (task.kind == Kind::recorder && task.output == channel && !task.packets.empty()) {
            auto packet = std::move(task.packets.front());
            task.packets.pop_front();
            return packet;
        }
    return {};
}

void NokiaDsp::receive(unsigned channel, const uint8_t* packet, size_t bytes, uint64_t now) {
    const auto task = std::find_if(tasks.begin(), tasks.end(), [&](const Task& t) { return t.input == channel; });
    if (task == tasks.end() || !task->plays() || !bytes || bytes > maxPacketBytes) return;
    // More than the free channels allow: the computer missed that, so make room for it.
    if (task->packets.size() >= queuedPackets * 2) task->packets.pop_front();
    task->packets.emplace_back(packet, packet + bytes);
    if (task->running) wake(now);
}

// A packet is a header and data. MP3 and AAC data has the high byte of each halfword first.
void NokiaDsp::decode(Task& task) {
    auto packet = std::move(task.packets.front());
    task.packets.pop_front();
    const auto feed = [&](const std::vector<uint8_t>& bytes) {
        NokiaDspDecoder::Output output;
        output.rate = task.rate;
        const bool coded = task.kind != Kind::sound;
        const size_t header = task.kind == Kind::amr || task.kind == Kind::amrWide ? 2 : 4;
        const auto at = [&](size_t i) { return i < bytes.size() ? bytes[i] : uint8_t(0); };
        bool last = false;
        if (task.kind == Kind::aac) last = at(2) != 0;
        else if (header == 2) last = at(0) == 1;
        else last = at(3) & 0x10;
        if (!coded) {
            const unsigned channels = task.channels;
            for (size_t i = header; i + 2 * channels <= bytes.size(); i += 2 * channels) {
                output.pcm.push_back(int16_t(half(&bytes[i])));
                output.pcm.push_back(int16_t(half(&bytes[i + 2 * (channels - 1)])));
            }
        } else {
            std::vector<uint8_t> data;
            data.reserve(bytes.size());
            for (size_t i = header; i < bytes.size(); ++i) data.push_back(at(header == 2 ? i : i ^ 1));
            if (!task.decoder) {
                using Format = NokiaDspDecoder::Format;
                if (task.kind == Kind::mp3) task.decoder = std::make_unique<Mp3Decoder>();
                else if (decoderFactory)
                    task.decoder = decoderFactory(task.kind == Kind::aac ? Format::aac : task.kind == Kind::amr ? Format::amr : Format::amrWide,
                                                  {uint8_t(task.settings[0]), uint8_t(task.settings[1]), 1});
            }
            if (task.decoder) task.decoder->decode(data.data(), data.size(), last, output);
            else if (header == 2) output.pcm.resize(size_t(task.rate) / 50 * 2);
        }
        if (output.rate >= 4000 && output.rate <= 96000) task.rate = output.rate;
        task.last |= last;
        return std::move(output.pcm);
    };
    // A decoder made after a load first gets what the last one had taken.
    if (!task.decoder && task.kind != Kind::sound)
        for (const auto& old : task.history) feed(old);
    const auto pcm = feed(packet);
    task.pcm.insert(task.pcm.end(), pcm.begin(), pcm.end());
    if (task.kind != Kind::sound) {
        task.history.push_back(std::move(packet));
        if (task.history.size() > historyPackets) task.history.pop_front();
    }
}

// Adds a block of the stream to the mix. False if it had nothing to play.
bool NokiaDsp::render(Task& task, int32_t* mix) {
    // What the filter reaches past the last frame.
    constexpr uint32_t after = taps - before;
    const auto frames = [&] { return uint32_t(task.pcm.size() / 2); };
    const auto reach = [&] { return task.at + uint32_t(uint64_t(task.rate) * blockFrames / outputRate) + 1 + after; };
    while (!task.last && frames() < reach() && !task.packets.empty()) decode(task);
    if (!task.last && frames() < reach()) {
        release(task);
        return false;
    }
    const uint64_t step = (uint64_t(task.rate) << 32) / outputRate;
    const uint32_t target = muted >> task.stream & 1 ? 0 : volumes[task.stream];
    if (task.gain == UINT32_MAX) task.gain = target;
    const int64_t from = task.gain, change = int64_t(target) - from;
    const auto& filter = filterFor(task.rate);
    const int64_t count = frames();
    uint64_t position = uint64_t(task.at) << 32 | task.fraction;
    const auto sample = [&](int64_t frame, unsigned side) -> int32_t {
        return frame >= 0 && frame < count ? task.pcm[size_t(frame * 2 + side)] : 0;
    };
    for (uint32_t i = 0; i < blockFrames; ++i, position += step) {
        const int64_t frame = int64_t(position >> 32);
        const uint32_t fraction = uint32_t(position);
        const int64_t gain = from + change * int64_t(i) / blockFrames;
        for (unsigned side = 0; side < 2; ++side) {
            int64_t value = 0;
            if (task.rate == outputRate) {
                value = sample(frame, side);
            } else {
                const auto &low = filter[fraction >> 24], &high = filter[(fraction >> 24) + 1];
                const int64_t between = fraction >> 16 & 0xff;
                for (unsigned t = 0; t < taps; ++t)
                    value += int64_t(sample(frame + t - before, side)) * (low[t] * (256 - between) + high[t] * between);
                value = clip(value >> 23);
            }
            const int32_t part = int32_t(value * gain >> 15);
            mix[i * 2 + side] += part;
            task.edge[side] = part;
        }
    }
    task.gain = target;
    const uint32_t next = uint32_t(std::min<uint64_t>(position >> 32, uint64_t(count)));
    task.played += next - task.at;
    task.at = next;
    task.fraction = uint32_t(position);
    if (task.at > 4096 && !task.ended()) {
        const uint32_t drop = task.at - before;
        task.pcm.erase(task.pcm.begin(), task.pcm.begin() + std::ptrdiff_t(drop) * 2);
        task.at -= drop;
    }
    return true;
}

// Encodes ten milliseconds of the microphone, two of them to a frame.
void NokiaDsp::record(Task& task, const AudioInputSource* input, bool fenced) {
    for (unsigned i = 0; i < recorderBlock; ++i)
        task.pcm.push_back(input && input->pull && !fenced ?
                               input->pull(input->context, AudioInputRoute::internalMic, recorderRate, 1) : 0);
    task.played += recorderBlock;
    if (task.pcm.size() < AmrEncoder::frameSamples) return;
    if (!task.encoder) task.encoder = std::make_unique<AmrEncoder>();
    std::array<uint8_t, AmrEncoder::maxFrameBytes> frame{};
    const size_t size = task.encoder->encode(task.mode, task.pcm.data(), AmrEncoder::frameSamples, frame);
    task.pcm.erase(task.pcm.begin(), task.pcm.begin() + AmrEncoder::frameSamples);
    // A header halfword, then the frame as an .amr file has it, in the order of its bytes.
    constexpr size_t packetBytes = 0x78, header = 2;
    std::vector<uint8_t> packet(packetBytes);
    packet[0] = packet[1] = 1;
    for (size_t i = 0; i < size; ++i) packet[header + i] = frame[i];
    // A computer that stops listening loses the oldest second.
    if (task.packets.size() >= 50) task.packets.pop_front();
    task.packets.push_back(std::move(packet));
}

bool NokiaDsp::tick(uint64_t now, const AudioInputSource* input, bool fenced, NokiaTone* tone,
                    frondRadio::PhoneLine* line, uint32_t callGain) {
    bool toneEnded = false;
    const bool inCall = line && line->VoiceActive();
    if (!inCall) voice.Reset();
    if (heard.speaker == noLevel) heard = route;
    while (now >= nextBlock) {
        std::array<int32_t, blockFrames * 2> mix{};
        bool heardAny = false;
        for (auto& task : tasks) {
            if (!task.running) continue;
            if (task.kind == Kind::recorder) {
                record(task, input, fenced);
                heardAny = true;
            } else if (task.plays()) {
                heardAny |= render(task, mix.data());
            }
        }
        for (unsigned side = 0; side < 2; ++side)
            for (uint32_t i = 0; i < blockFrames && tail[side]; ++i) {
                mix[i * 2 + side] += tail[side];
                tail[side] = tail[side] * 63 / 64;
            }
        // What is left of a sound that ends here fades from the next block on.
        for (auto& task : tasks)
            if (task.running && task.plays() && task.ended()) finish(task);
        const bool toned = tone && tone->playing();
        heardAny |= toned || inCall;
        std::array<int16_t, blockFrames> telephone{};
        if (inCall)
            voice.Mix(telephone.data(), telephone.size(), [&] {
                return input && input->pull && !fenced
                    ? input->pull(input->context, AudioInputRoute::internalMic, frondRadio::CallVoice::voiceRate, 1) : 0;
            }, [&](int16_t sample) {
                line->SendVoice(sample);
                return line->ReceiveVoice();
            });
        const auto ramp = [](uint32_t from, uint32_t to, uint32_t i) {
            return int64_t(from) + (int64_t(to) - int64_t(from)) * int64_t(i) / blockFrames;
        };
        if (queue) audioQueueMark(queue, uint64_t(__uint128_t(past + nextBlock) * 10000000 / blockClocks));
        for (uint32_t i = 0; i < blockFrames; ++i) {
            // The loudspeaker plays both sides as one.
            const int64_t speaker = (int64_t(mix[i * 2]) + mix[i * 2 + 1]) * ramp(heard.speaker, route.speaker, i) / 2 / unityRoute;
            const int64_t beep = toned ? tone->next() : 0;
            const int64_t call = int64_t(telephone[i]) * callGain / unityRoute;
            if (queue) audioQueuePush(queue, uint16_t(clip(speaker + beep + call)) * 0x10001u);
        }
        toneEnded |= toned && !tone->playing();
        heard = route;
        quietBlocks = heardAny ? 0 : quietBlocks + 1;
        nextBlock = quietBlocks >= quietLimit ? UINT64_MAX : nextBlock + blockClocks;
    }
    return toneEnded;
}

void NokiaDsp::restored() {
    for (auto& task : tasks) {
        task.decoder.reset();
        task.encoder.reset();
    }
}

template <class A> void NokiaDsp::archive(A& a) {
    const auto packets = [&](std::deque<std::vector<uint8_t>>& list, uint32_t most) {
        uint32_t count = uint32_t(list.size());
        a.Do32(count).Require(count <= most, "sound packets");
        if (!a.ok()) return;
        list.resize(count);
        for (auto& packet : list) a.DoVector(packet, maxPacketBytes);
    };
    const auto level = [&](std::array<int32_t, 2>& frame) {
        for (auto& side : frame) {
            uint32_t value = uint32_t(side);
            a.Do32(value);
            side = int32_t(value);
            a.Require(side >= -(1 << 24) && side <= 1 << 24, "sound level");
        }
    };
    uint32_t count = uint32_t(tasks.size());
    a.Do32(count).Require(count <= maxTasks, "sound tasks");
    if (!a.ok()) return;
    tasks.resize(count);
    for (auto& t : tasks) {
        a.Do32(t.node).DoEnum(t.kind, uint32_t(Kind::count)).Do8(t.input).Do8(t.output).Do8(t.stream).Do8(t.channels).Do32(t.rate);
        a.DoBool(t.running).DoBool(t.last).Do32(t.settings[0]).Do32(t.settings[1]);
        packets(t.packets, 50);
        packets(t.history, historyPackets);
        a.DoVector(t.pcm, maxPcm).Do32(t.at).Do32(t.fraction).Do64(t.played).Do32(t.gain).Do8(t.mode);
        level(t.edge);
        a.Require(t.stream < streamCount && (t.input < 16 || t.input == noChannel) && (t.output < 16 || t.output == noChannel) &&
                      (t.channels == 1 || t.channels == 2) && t.rate >= 4000 && t.rate <= 96000 && (t.gain <= unityGain || t.gain == UINT32_MAX) &&
                      t.mode < AmrEncoder::modes && t.at <= t.pcm.size() / 2,
                  "sound task");
        if (!a.ok()) return;
    }
    uint32_t sent = uint32_t(outgoing.size());
    a.Do32(sent).Require(sent <= 4096, "sound messages");
    if (!a.ok()) return;
    outgoing.resize(sent);
    for (auto& m : outgoing) a.Do32(m.command).Do32(m.first).Do32(m.second).Do32(m.node);
    for (auto& volume : volumes) a.Do32(volume).Require(volume <= UINT16_MAX, "sound volume");
    level(tail);
    a.Do32(muted).Do32(heard.speaker).Do64(nextBlock).Do32(quietBlocks);
    a.Require(heard.speaker <= unityRoute * 16 || heard.speaker == noLevel, "sound route");
}

template void NokiaDsp::archive(StateWriter&);
template void NokiaDsp::archive(StateReader&);
