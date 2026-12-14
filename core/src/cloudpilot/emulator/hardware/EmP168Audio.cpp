#include "EmP168Audio.h"

#include <algorithm>
#include <cstring>

#include "CardImage.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"
#include "storage/FatImage.h"

namespace {
    constexpr const char* kMusicDirectory = "/PALM/AUDIOPLY";
    constexpr const char* kVoiceDirectory = "/PALM/VOICEMEM";
    constexpr unsigned kMaxTrackBytes = 64u << 20;
    constexpr unsigned kMaxCaptureSamples = 16u << 20;

    class CardBlocks final : public frondStorage::Blocks {
       public:
        explicit CardBlocks(CardImage& card) : card(card) {}
        int64_t length() const override { return card.BlocksTotal() * CardImage::BLOCK_SIZE; }
        void read(int64_t at, char* data, int64_t size) override {
            if (!card.ReadByteRange(reinterpret_cast<uint8_t*>(data), at, size))
                throw frondStorage::Error("Could not read the audio card.");
        }
        void write(int64_t at, const char* data, int64_t size) override {
            if (!card.WriteByteRange(reinterpret_cast<const uint8_t*>(data), at, size))
                throw frondStorage::Error("Could not write the audio card.");
        }
        void commit(const frondStorage::Sectors& sectors) override {
            for (const auto& [at, bytes] : sectors)
                write(at, reinterpret_cast<const char*>(bytes.data()), bytes.size());
        }
        void sync() override {}

       private:
        CardImage& card;
    };

    using Entry = frondStorage::Entry;

    std::vector<Entry> ListTracks(frondStorage::FatImage& fs, bool voice) {
        const auto dir = voice ? kVoiceDirectory : kMusicDirectory;
        const auto folder = fs.find(dir);
        if (!folder || !folder->directory) return {};
        auto entries = fs.list(dir);
        entries.erase(std::remove_if(entries.begin(), entries.end(), [&](const Entry& entry) {
            const auto name = frondStorage::fat::asciiUpper(entry.name);
            const auto suffix = voice ? ".WAV" : ".MP3";
            return entry.directory || name.size() < 5 ||
                   name.compare(name.size() - 4, 4, suffix) != 0 || entry.size < 4 ||
                   entry.size > kMaxTrackBytes;
        }), entries.end());
        if (entries.size() > 255) entries.resize(255);
        return entries;
    }

    uint32_t Get32(const uint8_t* p) {
        return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24;
    }

    uint16_t Get16(const uint8_t* p) { return uint16_t(p[0]) | uint16_t(p[1]) << 8; }

    void Put16(uint8_t* p, uint16_t v) {
        p[0] = v;
        p[1] = v >> 8;
    }

    void Put32(uint8_t* p, uint32_t v) {
        Put16(p, v);
        Put16(p + 2, v >> 16);
    }

    // Mono Microsoft WAV IMA ADPCM. The stock Voice Memo app identifies this codec by 0x11.
    struct Ima {
        static constexpr int steps[] = {
            7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50,
            55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279,
            307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282,
            1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871,
            5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818,
            18500, 20350, 22385, 24623, 27086, 29794, 32767};
        int predictor, index;

        int16_t Decode(unsigned nibble) {
            constexpr int changes[] = {-1, -1, -1, -1, 2, 4, 6, 8};
            const int step = steps[index];
            const int diff = (step >> 3) + ((nibble & 4) ? step : 0) +
                             ((nibble & 2) ? step >> 1 : 0) + ((nibble & 1) ? step >> 2 : 0);
            predictor = std::clamp(predictor + ((nibble & 8) ? -diff : diff), -32768, 32767);
            index = std::clamp(index + changes[nibble & 7], 0, 88);
            return predictor;
        }

        unsigned Encode(int sample) {
            const int delta = sample - predictor;
            const int step = steps[index];
            int magnitude = std::abs(delta);
            unsigned nibble = delta < 0 ? 8 : 0;
            if (magnitude >= step) { nibble |= 4; magnitude -= step; }
            if (magnitude >= (step >> 1)) { nibble |= 2; magnitude -= step >> 1; }
            if (magnitude >= (step >> 2)) nibble |= 1;
            Decode(nibble);
            return nibble;
        }
    };

    constexpr unsigned kBlockBytes = 256;
    constexpr unsigned kBlockSamples = 1 + (kBlockBytes - 4) * 2;

    std::vector<uint8_t> EncodeWav(const std::vector<int16_t>& samples, unsigned rate) {
        const unsigned blocks = (samples.size() + kBlockSamples - 1) / kBlockSamples;
        std::vector<uint8_t> wav(60 + kBlockBytes * blocks);
        std::memcpy(wav.data(), "RIFF", 4);
        Put32(wav.data() + 4, wav.size() - 8);
        std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
        Put32(wav.data() + 16, 20);
        Put16(wav.data() + 20, 0x11);
        Put16(wav.data() + 22, 1);
        Put32(wav.data() + 24, rate);
        Put32(wav.data() + 28, rate * kBlockBytes / kBlockSamples);
        Put16(wav.data() + 32, kBlockBytes);
        Put16(wav.data() + 34, 4);
        Put16(wav.data() + 36, 2);
        Put16(wav.data() + 38, kBlockSamples);
        std::memcpy(wav.data() + 40, "fact", 4);
        Put32(wav.data() + 44, 4);
        Put32(wav.data() + 48, samples.size());
        std::memcpy(wav.data() + 52, "data", 4);
        Put32(wav.data() + 56, blocks * kBlockBytes);
        int index = 0;
        for (unsigned block = 0; block < blocks; ++block) {
            const unsigned first = block * kBlockSamples;
            Ima ima{samples[first], index};
            auto* bytes = wav.data() + 60 + block * kBlockBytes;
            Put16(bytes, ima.predictor);
            bytes[2] = index;
            for (unsigned i = 0; i < kBlockSamples - 1; ++i) {
                const size_t sample = std::min<size_t>(first + 1 + i, samples.size() - 1);
                bytes[4 + i / 2] |= ima.Encode(samples[sample]) << ((i & 1) * 4);
            }
            index = ima.index;
        }
        return wav;
    }

    struct WavInfo {
        unsigned offset{}, bytes{}, format{}, rate{}, block{}, samples{};
    };

    WavInfo ReadWav(const std::vector<uint8_t>& data) {
        WavInfo info;
        if (data.size() < 12 || std::memcmp(data.data(), "RIFF", 4) ||
            std::memcmp(data.data() + 8, "WAVE", 4)) return {};
        for (size_t offset = 12; offset + 8 <= data.size();) {
            const auto* header = data.data() + offset;
            const uint32_t size = Get32(header + 4);
            offset += 8;
            if (size > data.size() - offset) return {};
            const auto* chunk = data.data() + offset;
            if (!std::memcmp(header, "fmt ", 4) && size >= 16) {
                info.format = Get16(chunk);
                info.rate = Get32(chunk + 4);
                info.block = Get16(chunk + 12);
                if (Get16(chunk + 2) != 1 || info.rate < 4000 || info.rate > 48000 ||
                    (info.format == 1 && (info.block != 2 || Get16(chunk + 14) != 16)) ||
                    (info.format == 0x11 && (info.block < 4 || info.block > kBlockBytes ||
                                             Get16(chunk + 14) != 4))) return {};
            }
            if (!std::memcmp(header, "fact", 4) && size >= 4) info.samples = Get32(chunk);
            if (!std::memcmp(header, "data", 4)) {
                info.offset = offset;
                info.bytes = size;
            }
            offset += size + (size & 1);
        }
        if (!info.offset || !info.rate || (info.format != 1 && info.format != 0x11)) return {};
        return info;
    }

    constexpr unsigned PayloadLength(uint8_t command) {
        switch (command) {
            case 0x20: case 0x21: return 7;
            case 0x22: return 10;
            case 0x23: case 0x30: return 2;
            case 0x34: return 6;
            case 0x37: return 16;
            case 0x33: case 0x35: case 0x36: return 3;
            default: return 1;
        }
    }
}

void EmP168Audio::Reset() {
    *this = EmP168Audio{};
}

void EmP168Audio::CardRemoved() {
    playback = Playback::stopped;
    recording = false;
    capture.clear();
    cardSerial = 0;
    trackCount = 0;
    validPlaylist = false;
    ResetStream();
}

void EmP168Audio::ResetStream() {
    track.clear();
    decoder.Reset();
    offset = elapsedSamples = phase = pcmCount = pcmIndex = 0;
}

void EmP168Audio::Reply(unsigned bytes) {
    response.fill(0);
    responseSize = bytes + 2;
    response[0] = responseSize;
    response[1] = uint8_t(~responseSize);
}

uint8_t EmP168Audio::ResponseNibble(unsigned nibble) const {
    if (nibble >= responseSize * 2) return 0;
    return (response[nibble / 2] >> ((nibble & 1) * 4)) & 0xf;
}

void EmP168Audio::Time(unsigned position, uint32_t seconds) {
    response[position] = std::min(seconds / 3600, 255u);
    response[position + 1] = (seconds / 60) % 60;
    response[position + 2] = seconds % 60;
}

void EmP168Audio::Value(unsigned position, uint32_t value, unsigned bytes) {
    while (bytes--) {
        response[position + bytes] = value;
        value >>= 8;
    }
}

bool EmP168Audio::ReadTrack(CardImage* card, unsigned index) {
    if (!card || card->Serial() != cardSerial) return false;
    try {
        CardBlocks blocks(*card);
        frondStorage::FatImage fs(blocks);
        const auto tracks = ListTracks(fs, wave);
        trackCount = tracks.size();
        if (!index || index > tracks.size()) return false;
        track.clear();
        track.reserve(tracks[index - 1].size);
        fs.read(tracks[index - 1], [&](const char* data, int64_t size) {
            track.insert(track.end(), data, data + size);
        });
        return true;
    } catch (const frondStorage::Error&) {
        track.clear();
        return false;
    }
}

bool EmP168Audio::StartTrack(CardImage* card, unsigned index) {
    if (!card) return false;
    Stop(card);
    song = std::max(index, 1u);
    wave = mode == 1;
    cardSerial = card->Serial();
    if (!ReadTrack(card, song)) return false;
    played[song / 8] |= uint8_t(1u << (song & 7));
    playback = Playback::playing;
    message = 0x81;
    return true;
}

bool EmP168Audio::MoveTrack(CardImage* card, int direction, bool finished) {
    if (!trackCount) return false;
    const unsigned repeat = playMode & 3;
    if (finished && repeat == 1) return StartTrack(card, song);

    auto selected = [this](unsigned index) {
        return !validPlaylist || (playlist[index / 8] & (1u << (index & 7)));
    };
    if (finished && (playMode & 0x30) == 0x10) {
        std::array<uint8_t, 255> candidates;
        auto collect = [&] {
            unsigned count = 0;
            for (unsigned i = 1; i <= trackCount; ++i)
                if (i != song && selected(i) && !(played[i / 8] & (1u << (i & 7))))
                    candidates[count++] = i;
            return count;
        };
        unsigned count = collect();
        if (!count && repeat == 2) {
            played.fill(0);
            count = collect();
        }
        if (count) {
            shuffleState = shuffleState * 1664525u + 1013904223u;
            return StartTrack(card, candidates[(shuffleState >> 8) % count]);
        }
        return repeat == 2 && StartTrack(card, song);
    }
    if (finished && (playMode & 0x30) == 0x20) direction = -direction;
    int index = song;
    for (unsigned i = 0; i < trackCount; ++i) {
        index += direction;
        if (index < 1 || index > trackCount) {
            if (finished && repeat != 2) return false;
            index = index < 1 ? trackCount : 1;
        }
        if (selected(index)) return StartTrack(card, index);
    }
    return false;
}

void EmP168Audio::Stop(CardImage* card) {
    if (recording) {
        recordError = WriteRecording(card) ? 0 : 1;
        recording = false;
        capture.clear();
        message = recordError ? 0x83 : 2;
    }
    playback = Playback::stopped;
    ResetStream();
}

void EmP168Audio::Record(const uint8_t* command, unsigned length, CardImage* card) {
    const unsigned nameLength = length >= 12 ? length - 12 : 0;
    if (!card || card->IsReadOnly() || nameLength < 5 || nameLength > recordName.size() ||
        command[3 + nameLength - 1] != 0 || command[length - 3] != 2) {
        response[2] = 1;
        return;
    }
    std::string name(reinterpret_cast<const char*>(command + 3), nameLength - 1);
    if (name.size() != 12 || name.compare(0, 3, "VOC") || name.compare(8, 4, ".WAV") ||
        name.find_first_not_of("0123456789", 3) != 8) {
        response[2] = 1;
        return;
    }

    Stop(card);
    std::copy_n(command + 3, nameLength, recordName.begin());
    std::copy_n(command + 3 + nameLength, recordDate.size(), recordDate.begin());
    // The guest gives the PCM rate as a big-endian word at the end of the command.
    const unsigned rate = unsigned(command[length - 2]) << 8 | command[length - 1];
    if (rate < 4000 || rate > 48000) {
        response[2] = 1;
        return;
    }
    sampleRate = rate;
    capturePhase = 0;
    recordError = 0;
    cardSerial = card->Serial();
    recording = true;
}

bool EmP168Audio::WriteRecording(CardImage* card) {
    if (!card || card->IsReadOnly() || card->Serial() != cardSerial || capture.empty()) return false;
    const auto wav = EncodeWav(capture, sampleRate);
    try {
        CardBlocks blocks(*card);
        frondStorage::FatImage fs(blocks);
        card->BeginBatch();
        size_t offset = 0;
        // The recording timestamp is supplied by the Palm OS driver.
        const unsigned year = std::clamp<unsigned>(recordDate[0] + 1980, 1980, 2107);
        const unsigned month = std::clamp<unsigned>(recordDate[1], 1, 12);
        const unsigned day = std::clamp<unsigned>(recordDate[2], 1, 31);
        const frondStorage::fat::Stamp stamp{
            uint16_t(((year - 1980) << 9) | (month << 5) | day),
            uint16_t((std::min<unsigned>(recordDate[3], 23) << 11) |
                     (std::min<unsigned>(recordDate[4], 59) << 5) | (std::min<unsigned>(recordDate[5], 59) / 2))};
        fs.batch([&] {
            if (!fs.find("/PALM")) fs.makeFolder("/", "PALM", stamp);
            if (!fs.find(kVoiceDirectory)) fs.makeFolder("/PALM", "VOICEMEM", stamp);
            fs.add(kVoiceDirectory, recordName.data(), [&](char* data, int64_t size) {
                std::memcpy(data, wav.data() + offset, size);
                offset += size;
                return size;
            }, wav.size(), stamp);
        });
        return card->EndBatch();
    } catch (const frondStorage::Error&) {
        card->EndBatch(false);
        return false;
    }
}

void EmP168Audio::Capture(uint32_t cycles, uint32_t clock, const std::function<int16_t(unsigned)>& pull) {
    if (!recording || !clock) return;
    const auto seconds = capture.size() / sampleRate;
    const uint64_t phase = uint64_t(cycles) * sampleRate + capturePhase;
    const unsigned frames = phase / clock;
    capturePhase = phase % clock;
    for (unsigned i = 0; i < frames && capture.size() < kMaxCaptureSamples; ++i)
        capture.push_back(pull(sampleRate));
    if (!message && capture.size() / sampleRate != seconds) message = 0x80;
}

void EmP168Audio::Command(const uint8_t* request, unsigned length, CardImage* card) {
    const auto cmd = request[0];
    const unsigned value = length >= 4 ? request[3] : 0;
    Reply(PayloadLength(cmd));
    switch (cmd) {
        case 0x10: Stop(card); break;
        case 0x20:
            response[2] = (mode << 4) | (card ? 2 : 1);
            response[3] = recording ? 6 : Playing() ? 2 : playback == Playback::paused ? 3 : 1;
            break;
        case 0x21:
            response[2] = message;
            response[3] = song;
            response[4] = (mode << 4) | (card ? 2 : 1);
            response[5] = recording ? 6 : Playing() ? 2 : playback == Playback::paused ? 3 : 1;
            Time(6, sampleRate ? (recording ? capture.size() : elapsedSamples) / sampleRate : 0);
            message = 0;
            break;
        case 0x23: response[2] = 1; break;
        case 0x24: response[2] = volume; break;
        case 0x31: response[2] = song; break;
        case 0x36: Time(2, sampleRate ? (recording ? capture.size() : elapsedSamples) / sampleRate : 0); break;
        case 0x40: Record(request, length, card); break;
        case 0x80: volume = std::min(value, 31u); break;
        case 0x82: playMode = value; break;
        case 0x83:
            if (length == playlist.size() + 3) {
                std::copy_n(request + 3, playlist.size(), playlist.begin());
                validPlaylist = true;
            }
            break;
        case 0x90: played.fill(0); StartTrack(card, value); break;
        case 0x91: Stop(card); break;
        case 0x92: if (Playing()) playback = Playback::paused; break;
        case 0x93: if (playback == Playback::paused) playback = Playback::playing; break;
        case 0x97: MoveTrack(card, -1, false); break;
        case 0x98: MoveTrack(card, 1, false); break;
        case 0xf1:
        case 0xf4:
            if (length >= 4) {
                Stop(card);
                mode = value;
                song = trackCount = 0;
                validPlaylist = false;
                played.fill(0);
                message = 2;
            }
            break;
        case 0x22:
        case 0x30:
        case 0x32:
        case 0x33:
        case 0x34:
        case 0x35:
        case 0x37:
        case 0x41: {
            if (!card) break;
            try {
                CardBlocks blocks(*card);
                frondStorage::FatImage fs(blocks);
                const bool voice = mode == 1;
                if (cmd == 0x22) {
                    Value(2, fs.totalBytes(), 3);
                    Value(5, fs.freeBytes(), 3);
                    Value(8, fs.clusterBytes(), 2);
                    Value(10, fs.freeBytes() / fs.clusterBytes(), 2);
                    break;
                }
                const auto songs = ListTracks(fs, voice);
                if (cmd == 0x30) {
                    trackCount = songs.size();
                    if (!song && trackCount) song = 1;
                    response[voice ? 3 : 2] = trackCount;
                    break;
                }
                if (!value || value > songs.size()) {
                    if (cmd == 0x41) response[2] = 1;
                    if (cmd == 0x37) Reply(16);
                    break;
                }
                const auto& entry = songs[value - 1];
                const auto date = entry.modified.date, time = entry.modified.time;
                auto setDate = [&](unsigned offset) {
                    response[offset] = date >> 9;
                    response[offset + 1] = (date >> 5) & 15;
                    response[offset + 2] = date & 31;
                    response[offset + 3] = time >> 11;
                    response[offset + 4] = (time >> 5) & 63;
                    response[offset + 5] = (time & 31) * 2;
                };
                const auto nameLen = std::min<size_t>(entry.name.size(), 32);
                if (cmd == 0x32) {
                    Reply(nameLen + 1);
                    std::copy_n(entry.name.begin(), nameLen, response.begin() + 2);
                } else if (cmd == 0x34) {
                    setDate(2);
                } else if (cmd == 0x35) {
                    Value(2, entry.size, 3);
                } else if (cmd == 0x41) {
                    card->BeginBatch();
                    try {
                        fs.remove(std::string(voice ? kVoiceDirectory : kMusicDirectory) + "/" + entry.name);
                        response[2] = card->EndBatch() ? 0 : 1;
                    } catch (const frondStorage::Error&) {
                        card->EndBatch(false);
                        response[2] = 1;
                    }
                } else {
                    std::vector<uint8_t> header;
                    fs.read(entry, [&](const char* data, int64_t size) {
                        header.insert(header.end(), data, data + size);
                    }, 4096);
                    unsigned duration = 0;
                    unsigned rate = 0;
                    if (voice && header.size() >= 60 && Get16(header.data() + 20) == 0x11) {
                        rate = Get32(header.data() + 24);
                        if (rate) duration = Get32(header.data() + 48) / rate;
                    } else {
                        for (size_t i = 0; i + 4 <= header.size(); ++i) {
                            auto* frame = header.data() + i;
                            if (!frondMp3::FrameBytes(frame)) continue;
                            const unsigned version = (frame[1] >> 3) & 3;
                            constexpr unsigned rates[] = {44100, 48000, 32000};
                            rate = rates[(frame[2] >> 2) & 3] / (version == 3 ? 1 : version == 2 ? 2 : 4);
                            duration = uint64_t(entry.size) * (version == 3 ? 1152 : 576) /
                                       (frondMp3::FrameBytes(frame) * rate);
                            break;
                        }
                    }
                    if (cmd == 0x33) {
                        Time(2, duration);
                    } else {
                        Reply(nameLen + 18);
                        std::copy_n(entry.name.begin(), nameLen, response.begin() + 2);
                        unsigned pos = nameLen + 5;
                        Time(pos, duration);
                        setDate(pos + 3);
                        Value(pos + 9, entry.size, 3);
                        Value(pos + 12, rate, 2);
                        Value(pos + 14, voice ? 0x11 : 0x55, 2);
                    }
                }
            } catch (const frondStorage::Error&) {
                if (cmd == 0x41) response[2] = 1;
                if (cmd == 0x37) Reply(16);
            }
            break;
        }
    }
}

bool EmP168Audio::NextSamples() {
    pcmIndex = pcmCount = 0;
    if (wave) {
        const auto info = ReadWav(track);
        if (!info.offset) return false;
        sampleRate = info.rate;
        if (!offset) offset = info.offset;
        if (offset < info.offset || offset >= info.offset + info.bytes) return false;
        const unsigned remaining = info.offset + info.bytes - offset;
        const auto* data = track.data() + offset;
        const unsigned count = std::min(remaining, info.format == 1 ? unsigned(pcm.size() * 2) : info.block);
        if (info.format == 1) {
            for (unsigned i = 0; i + 1 < count; i += 2) pcm[pcmCount++] = int16_t(Get16(data + i));
        } else if (count >= 4) {
            Ima ima{int16_t(Get16(data)), std::min<int>(data[2], 88)};
            pcm[pcmCount++] = ima.predictor;
            for (unsigned i = 4; i < count; ++i) {
                pcm[pcmCount++] = ima.Decode(data[i] & 0xf);
                pcm[pcmCount++] = ima.Decode(data[i] >> 4);
            }
        }
        offset += count;
        if (info.samples) pcmCount = std::min(pcmCount, elapsedSamples < info.samples ? info.samples - elapsedSamples : 0);
        return pcmCount > 0;
    }
    while (offset <= track.size() && track.size() - offset >= 4) {
        const auto* frame = track.data() + offset;
        const unsigned bytes = frondMp3::FrameBytes(frame);
        if (!bytes || bytes > track.size() - offset) {
            ++offset;
            continue;
        }
        pcmCount = decoder.Decode(frame, bytes, pcm, sampleRate);
        offset += bytes;
        if (pcmCount) return true;
    }
    return false;
}

void EmP168Audio::Mix(std::vector<int16_t>& output, unsigned outputRate, CardImage* card) {
    if (!Playing() || !outputRate) return;
    if (track.empty() && !card) return;
    if (track.empty() && !ReadTrack(card, song)) {
        Stop(card);
        return;
    }
    const uint32_t seconds = sampleRate ? elapsedSamples / sampleRate : 0;
    for (auto& sample : output) {
        if (pcmIndex >= pcmCount && !NextSamples() &&
            (!MoveTrack(card, 1, true) || !NextSamples())) {
            Stop(card);
            message = 0x81;
            break;
        }
        sample = std::clamp(int(sample) + int(pcm[pcmIndex]) * volume / 31, -32768, 32767);
        phase += sampleRate;
        while (phase >= outputRate) {
            phase -= outputRate;
            ++elapsedSamples;
            if (++pcmIndex == pcmCount && phase >= outputRate && !NextSamples()) break;
        }
    }
    if (Playing() && !message && sampleRate && elapsedSamples / sampleRate != seconds) message = 0x80;
}

template <typename Helper>
bool EmP168Audio::StateFields(Helper& helper) {
    uint8_t playbackValue = uint8_t(playback);
    helper.DoBuffer(response.data(), response.size())
        .Do32(responseSize)
        .Do8(message).Do8(mode).Do8(volume).Do8(playMode).Do8(song).Do8(trackCount).Do8(recordError).Do8(playbackValue)
        .DoBool(recording).DoBool(wave).DoBool(validPlaylist)
        .Do32(sampleRate).Do32(pcmCount).Do32(pcmIndex).Do32(phase)
        .Do32(offset).Do32(elapsedSamples).Do32(capturePhase).Do32(cardSerial).Do32(shuffleState)
        .DoBuffer(playlist.data(), playlist.size()).DoBuffer(played.data(), played.size())
        .DoBuffer(recordName.data(), recordName.size()).DoBuffer(recordDate.data(), recordDate.size())
        .DoBuffer16(reinterpret_cast<uint16_t*>(pcm.data()), pcm.size());
    playback = Playback(playbackValue);
    return decoder.SaveLoad(helper) && playbackValue <= uint8_t(Playback::paused) &&
           volume <= 31 && responseSize <= response.size() && sampleRate <= 48000 &&
           pcmCount <= pcm.size() && pcmIndex <= pcmCount && phase < 48000 &&
           offset <= kMaxTrackBytes && (!recording || (sampleRate >= 4000 && recordName.back() == 0));
}

template <typename State>
void EmP168Audio::SaveState(State& state) {
    auto* chunk = state.GetChunk(ChunkType::p168Audio);
    if (!chunk) return;
    chunk->Put32(1);
    auto helper = SaveChunkHelper(*chunk);
    StateFields(helper);
    chunk->Put32(capture.size());
    if (!capture.empty()) chunk->PutBuffer16(reinterpret_cast<uint16_t*>(capture.data()), capture.size());
}

void EmP168Audio::Save(Savestate<ChunkType>& state) { SaveState(state); }
void EmP168Audio::Save(SavestateProbe<ChunkType>& state) { SaveState(state); }

void EmP168Audio::Load(SavestateLoader<ChunkType>& state) {
    Reset();
    if (!state.HasChunk(ChunkType::p168Audio)) return;
    auto* chunk = state.GetChunk(ChunkType::p168Audio, 1, "P168 audio");
    if (!chunk) return;
    auto helper = LoadChunkHelper(*chunk);
    if (!StateFields(helper)) {
        state.NotifyError();
        return;
    }
    const unsigned samples = chunk->Get32();
    if (samples > kMaxCaptureSamples || (!recording && samples)) {
        state.NotifyError();
        return;
    }
    capture.resize(samples);
    if (samples) chunk->GetBuffer16(reinterpret_cast<uint16_t*>(capture.data()), samples);
    if (!chunk->IsAtEnd()) state.NotifyError();
}
