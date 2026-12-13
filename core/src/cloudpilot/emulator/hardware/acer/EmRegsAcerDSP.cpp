#include "EmRegsAcerDSP.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "Logging.h"
#include "savestate/ChunkHelper.h"
#include "savestate/Savestate.h"
#include "savestate/SavestateLoader.h"
#include "savestate/SavestateProbe.h"

#include "../../../shine/src/lib/types.h"

namespace {
constexpr uint32 saveVersion = 1;
constexpr unsigned control = 1;
constexpr unsigned addressHighPort = 5;
constexpr unsigned addressLowPort = 7;
constexpr unsigned dataHighPort = 9;
constexpr unsigned dataLowPort = 11;

constexpr uint16 mailboxCommand = 0x0f00;
constexpr uint16 mailboxParameter = 0x0f01;
constexpr uint16 mailboxCommandEcho = 0x0f02;
constexpr uint16 mailboxPlayState = 0x0f03;
constexpr uint16 mailboxBufferA = 0x0f04;
constexpr uint16 mailboxBufferB = 0x0f05;
constexpr uint16 mailboxReply = 0x0f40;
constexpr uint16 mailboxReplyParameter = 0x0f41;
constexpr uint16 mailboxPlayingBank = 0x0f47;
constexpr uint16 playbackBankA = 0x7fff;
constexpr uint16 playbackBankB = 0xbfff;
constexpr size_t bankCapacity = 0x8000;
constexpr uint16 recordCommand = 0x3800;
constexpr uint16 recordBitRate = 0x3801;
constexpr uint16 recordStatus = 0x3840;
constexpr uint16 recordWords = 0x3841;
constexpr uint16 recordEvent = 0x3842;
constexpr uint16 recordActiveBank = 0x3847;
constexpr uint16 recordAddressA = 0xe600;
constexpr uint16 recordAddressB = 0xcc00;
constexpr size_t recordBufferBytes = 0x3400;
constexpr size_t maxRecordedBytes = recordBufferBytes * 2 + 2048;

bool LooksLikeMp3(const uint8_t* bytes) {
    return bytes[0] == 0xff && (bytes[1] & 0xe0) == 0xe0 &&
           (bytes[1] & 0x18) != 0x08 && (bytes[1] & 0x06) == 0x02 &&
           (bytes[2] & 0xf0) && (bytes[2] & 0xf0) != 0xf0 && (bytes[2] & 0x0c) != 0x0c;
}

unsigned Mp3FrameSize(const uint8_t* bytes) {
    constexpr unsigned rates[] = {44100, 48000, 32000};
    constexpr unsigned mpeg1[] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    constexpr unsigned mpeg2[] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
    const unsigned version = (bytes[1] >> 3) & 3;
    const unsigned bitRate = (version == 3 ? mpeg1 : mpeg2)[bytes[2] >> 4];
    const unsigned rate = rates[(bytes[2] >> 2) & 3] / (version == 3 ? 1 : version == 2 ? 2 : 4);
    return (version == 3 ? 144000 : 72000) * bitRate / rate + ((bytes[2] >> 1) & 1);
}
}

EmRegsAcerDSP::~EmRegsAcerDSP() {
    if (encoder) shine_close(encoder);
}

void EmRegsAcerDSP::Reset(Bool) {
    addressHigh = dataHigh = space = controlByte = 0;
    address = readWord = reply = parameter = commandWord = runType = 0;
    if (encoder) shine_close(encoder);
    encoder = nullptr;
    recordReady = readingRecord = recordFinished = false;
    recordPcmCount = recordBank = recordOffset = recordTail = recordReply = 0;
    recordBitrate = 64;
    captureRemainder = 0;
    recorded.clear();
    SetInterrupt(false);
    volume = 40;
    ClearPlayback();
}

void EmRegsAcerDSP::ClearPlayback() {
    filling = -1;
    for (auto& buffer : buffers) buffer.clear();
    stream.clear();
    end = {};
    consumed = 0;
    playing = false;
    decoder = {};
    pcmPosition = pcmCount = pcmRate = phase = 0;
}

uint8* EmRegsAcerDSP::GetRealAddress(emuptr) { return nullptr; }
emuptr EmRegsAcerDSP::GetAddressStart() { return Base; }
uint32 EmRegsAcerDSP::GetAddressRange() { return 16; }

void EmRegsAcerDSP::SetSubBankHandlers() {
    SetHandler((ReadFunction)&EmRegsAcerDSP::Read, (WriteFunction)&EmRegsAcerDSP::Write, Base, GetAddressRange());
}

uint32 EmRegsAcerDSP::Read(emuptr access, int size) {
    if (!selected()) return 0;
    uint32 value = 0;
    for (int n = 0; n < size; ++n) value = (value << 8) | ReadByte(access + n - Base);
    return value;
}

void EmRegsAcerDSP::Write(emuptr access, int size, uint32 value) {
    if (!selected()) return;
    for (int n = 0; n < size; ++n) WriteByte(access + n - Base, value >> (8 * (size - n - 1)));
}

uint8 EmRegsAcerDSP::ReadByte(unsigned offset) {
    if (offset == control || offset == control + 2) return controlByte;
    if (offset == addressHighPort) return controlByte == 0x10 ? space : address >> 8;
    if (offset == addressLowPort) return controlByte == 0x10 ? space : uint8(address);
    if (offset == dataHighPort) {
        readWord = ReadData();
        return readWord >> 8;
    }
    if (offset != dataLowPort) return 0;
    ++address;
    if (readingRecord) {
        recordOffset += 2;
        const auto valid = std::min(recorded.size(), recordBufferBytes);
        if (recordOffset >= valid) ReleaseRecordBank();
    }
    return uint8(readWord);
}

void EmRegsAcerDSP::WriteByte(unsigned offset, uint8 value) {
    switch (offset) {
        case control:
            // HPIC selects whether HPIA accepts a memory space or a word address.
            controlByte = value;
            break;
        case addressHighPort:
            addressHigh = value;
            break;
        case addressLowPort:
            if (controlByte == 0x10) space = value;
            else SelectAddress((uint16(addressHigh) << 8) | value);
            break;
        case dataHighPort:
            dataHigh = value;
            break;
        case dataLowPort:
            // The ROM selects the preceding word for an HPI write.
            ++address;
            WriteData((uint16(dataHigh) << 8) | value);
            break;
        default:
            break;
    }
}

void EmRegsAcerDSP::SelectAddress(uint16 next) {
    address = next;
    filling = -1;
    readingRecord = space == 2 && (address == recordAddressA || address == recordAddressB) && !recorded.empty();
    if (readingRecord) recordOffset = 0;
    if (space == 3 && (address == playbackBankA || address == playbackBankB)) {
        filling = address == playbackBankA ? 0 : 1;
        buffers[filling].clear();
    }
}

uint16 EmRegsAcerDSP::ReadData() const {
    if (readingRecord && recordOffset + 1 < recorded.size())
        return (uint16(recorded[recordOffset]) << 8) | recorded[recordOffset + 1];
    if (space) return 0;
    switch (address) {
        case 0x007f: return 0x2000;
        case 0x2070: return runType;
        case recordStatus: return recordReply;
        case recordWords: return recordTail / 2;
        case recordEvent: return recordReady ? 0xa001 : 0;
        case recordActiveBank: return recordBank;
        case 0x3843: return 0;
        case mailboxParameter: return parameter;
        case mailboxCommandEcho: return commandWord;
        case mailboxBufferA: case mailboxBufferB: return end[address - mailboxBufferA] > consumed;
        case mailboxReply: return reply;
        case mailboxReplyParameter: return 0;
        case mailboxPlayingBank: return end[0] > consumed ? 0 : 0x4000;
        default: return 0;
    }
}

void EmRegsAcerDSP::WriteData(uint16 value) {
    if (filling >= 0) {
        auto& buffer = buffers[filling];
        if (buffer.size() + 2 <= bankCapacity) {
            buffer.push_back(uint8(value >> 8));
            buffer.push_back(uint8(value));
        }
        return;
    }
    if (space) return;
    switch (address) {
        case 0x2070:
            runType = value;
            break;
        case recordCommand:
            if (value == 0x0080) {
                StopRecording();
                SignalRecord();
            } else {
                recordReply = 0x8000 | value;
                if (value == 0x0100 && !Recording()) StartRecording();
            }
            break;
        case recordBitRate:
            recordBitrate = value == 2 ? 64 : 128;
            break;
        case recordStatus:
            recordReply = value;
            SignalRecord();
            break;
        case recordEvent:
            if (value == 0xffff) SetInterrupt(false);
            break;
        case mailboxCommand:
            reply = 0x8000 | value;
            if (value == 0x1008) volume = std::min(parameter, uint16(55));
            if (value == 0x0100) playing = true;
            if (value == 0x0051) ClearPlayback();
            break;
        case mailboxParameter:
            parameter = value;
            break;
        case mailboxCommandEcho:
            commandWord = value;
            break;
        case mailboxPlayState:
            if (value == 1) playing = false;
            break;
        case mailboxBufferA:
        case mailboxBufferB: {
            const auto bank = address - mailboxBufferA;
            auto& buffer = buffers[bank];
            if (value != 1 || buffer.empty() || end[bank] > consumed) break;
            if (consumed) {
                stream.erase(stream.begin(), stream.begin() + consumed);
                for (auto& mark : end) mark -= std::min(mark, consumed);
                consumed = 0;
            }
            stream.insert(stream.end(), buffer.begin(), buffer.end());
            end[bank] = stream.size();
            buffer.clear();
            break;
        }
        case mailboxReply:
            reply = value;
            break;
        default:
            break;
    }
}

bool EmRegsAcerDSP::Playing() const {
    return playing && (pcmPosition < pcmCount || stream.size() > consumed + 3);
}

bool EmRegsAcerDSP::Decode() {
    while (stream.size() - consumed >= 4) {
        const auto* bytes = stream.data() + consumed;
        if (!LooksLikeMp3(bytes)) {
            ++consumed;
            continue;
        }
        const unsigned size = Mp3FrameSize(bytes);
        if (size > stream.size() - consumed) break;
        mp3dec_frame_info_t info{};
        const int frames = mp3dec_decode_frame(&decoder, bytes, size, pcm.data(), &info);
        consumed += size;
        if (frames <= 0 || info.hz <= 0) continue;
        if (info.channels == 2) {
            for (int n = 0; n < frames; ++n) pcm[n] = (int(pcm[2 * n]) + pcm[2 * n + 1]) / 2;
        }
        pcmPosition = 0;
        pcmCount = frames;
        pcmRate = info.hz;
        return true;
    }
    return false;
}

void EmRegsAcerDSP::Mix(std::vector<int16_t>& samples, unsigned outputRate) {
    for (auto& sample : samples) {
        if (!playing || (pcmPosition >= pcmCount && !Decode())) break;
        sample = std::clamp(int(sample) + int(pcm[pcmPosition]) * volume / 55, -32768, 32767);
        phase += pcmRate;
        pcmPosition += phase / outputRate;
        phase %= outputRate;
    }
}

void EmRegsAcerDSP::StartRecording() {
    recorded.clear();
    recordPcmCount = recordBank = recordOffset = recordTail = 0;
    recordReady = readingRecord = recordFinished = false;
    captureRemainder = 0;
    encoder = CreateEncoder(recordBitrate);
}

shine_t EmRegsAcerDSP::CreateEncoder(unsigned bitrate) {
    shine_config_t config{};
    config.wave.channels = PCM_MONO;
    config.wave.samplerate = RecordRate;
    shine_set_config_mpeg_defaults(&config.mpeg);
    config.mpeg.mode = MONO;
    config.mpeg.bitr = bitrate;
    auto* created = shine_initialise(&config);
    if (created && !created->bs.data) {
        shine_close(created);
        return nullptr;
    }
    return created;
}

void EmRegsAcerDSP::Encode() {
    int bytes = 0;
    const auto* encoded = shine_encode_buffer_interleaved(encoder, recordPcm.data(), &bytes);
    if (encoded && bytes > 0) recorded.insert(recorded.end(), encoded, encoded + bytes);
    recordPcmCount = 0;
}

void EmRegsAcerDSP::Capture(uint32_t cycles, uint32_t clocks, const std::function<int16_t()>& sample) {
    if (!encoder || !clocks) return;
    const uint64_t elapsed = captureRemainder + uint64_t(cycles) * RecordRate;
    unsigned frames = elapsed / clocks;
    captureRemainder = elapsed % clocks;
    const unsigned block = shine_samples_per_pass(encoder);
    while (frames--) {
        const int16_t value = sample();
        if (recorded.size() >= maxRecordedBytes) continue;
        recordPcm[recordPcmCount++] = value;
        if (recordPcmCount == block) Encode();
    }
    SignalRecord();
}

void EmRegsAcerDSP::StopRecording() {
    if (!encoder) return;
    if (recordPcmCount) {
        std::fill(recordPcm.begin() + recordPcmCount, recordPcm.end(), 0);
        Encode();
    }
    int bytes = 0;
    const auto* tail = shine_flush(encoder, &bytes);
    if (tail && bytes > 0) recorded.insert(recorded.end(), tail, tail + bytes);
    shine_close(encoder);
    encoder = nullptr;
    captureRemainder = 0;
    if (recorded.size() & 1) recorded.push_back(0);
    recordFinished = true;
}

void EmRegsAcerDSP::SignalRecord() {
    if (recordReply == 0x8100 || recordReady) return;
    if (recorded.size() >= recordBufferBytes) {
        recordReady = true;
        recordReply = 0xb002;
    } else if (recordFinished) {
        recordTail = recorded.size();
        recordReply = 0x8080;
        recordFinished = false;
    } else {
        return;
    }
    SetInterrupt(true);
}

void EmRegsAcerDSP::ReleaseRecordBank() {
    recorded.erase(recorded.begin(), recorded.begin() + std::min(recordOffset, unsigned(recorded.size())));
    readingRecord = recordReady = false;
    recordBank ^= 1;
    recordOffset = 0;
    SetInterrupt(false);
    SignalRecord();
}

void EmRegsAcerDSP::SetInterrupt(bool asserted) {
    irqAsserted = asserted;
    interrupt(asserted);
}

namespace {
template <typename ChunkT>
void SaveBytes(ChunkT& chunk, std::vector<uint8_t>& bytes) {
    chunk.Put32(bytes.size());
    if (!bytes.empty()) chunk.PutBuffer(bytes.data(), bytes.size());
}

bool LoadBytes(Chunk& chunk, std::vector<uint8_t>& bytes, size_t limit) {
    const unsigned count = chunk.Get32();
    if (count > limit || chunk.HasError()) return false;
    bytes.resize(count);
    if (count) chunk.GetBuffer(bytes.data(), count);
    return !chunk.HasError();
}
}

void EmRegsAcerDSP::Save(Savestate<ChunkType>& savestate) { DoSave(savestate); }
void EmRegsAcerDSP::Save(SavestateProbe<ChunkType>& savestate) { DoSave(savestate); }

template <typename State>
void EmRegsAcerDSP::DoSave(State& savestate) {
    auto* chunk = savestate.GetChunk(ChunkType::regsAcerDsp);
    if (!chunk) return;
    chunk->Put32(saveVersion);
    SaveChunkHelper helper(*chunk);
    DoRegisters(helper);
    for (auto& bank : buffers) SaveBytes(*chunk, bank);
    SaveBytes(*chunk, stream);
    SaveBytes(*chunk, recorded);
    if (pcmCount) chunk->PutBuffer16(reinterpret_cast<uint16_t*>(pcm.data()), pcmCount);
    if (recordPcmCount) chunk->PutBuffer16(reinterpret_cast<uint16_t*>(recordPcm.data()), recordPcmCount);
    DoDecoder(helper);
    chunk->Put32(encoder ? encoder->mpeg.bitr : 0);
    if (encoder) DoEncoder(helper);
}

void EmRegsAcerDSP::Load(SavestateLoader<ChunkType>& loader) {
    Reset(false);
    if (!loader.HasChunk(ChunkType::regsAcerDsp)) return;
    auto* chunk = loader.GetChunk(ChunkType::regsAcerDsp);
    const auto reject = [&]() {
        logPrintf("invalid Acer audio savestate");
        Reset(false);
        loader.NotifyError();
    };
    if (!chunk || chunk->Get32() != saveVersion) return reject();
    LoadChunkHelper helper(*chunk);
    DoRegisters(helper);
    for (auto& bank : buffers)
        if (!LoadBytes(*chunk, bank, bankCapacity)) return reject();
    if (!LoadBytes(*chunk, stream, 2 * bankCapacity) || !LoadBytes(*chunk, recorded, maxRecordedBytes + 1024))
        return reject();

    if (filling < -1 || filling >= int(buffers.size()) || volume > 55 ||
        consumed > stream.size() || end[0] > stream.size() || end[1] > stream.size() ||
        pcmCount > MINIMP3_MAX_SAMPLES_PER_FRAME / 2 || pcmPosition > pcmCount + 2 ||
        pcmRate > 48000 || phase >= RecordRate || (pcmCount && !pcmRate) ||
        (recordBitrate != 64 && recordBitrate != 128) || recordPcmCount >= recordPcm.size() ||
        recordBank > 1 || recordTail > recordBufferBytes ||
        (readingRecord && (recordOffset & 1 || recordOffset >= std::min(recorded.size(), recordBufferBytes))))
        return reject();

    if (pcmCount) chunk->GetBuffer16(reinterpret_cast<uint16_t*>(pcm.data()), pcmCount);
    if (recordPcmCount) chunk->GetBuffer16(reinterpret_cast<uint16_t*>(recordPcm.data()), recordPcmCount);
    if (!DoDecoder(helper) || decoder.reserv < 0 || decoder.reserv > int(sizeof(decoder.reserv_buf)) ||
        decoder.free_format_bytes < 0 || decoder.free_format_bytes > 2304)
        return reject();
    const unsigned bitrate = chunk->Get32();
    if (bitrate) {
        if (bitrate != 64 && bitrate != 128) return reject();
        encoder = CreateEncoder(bitrate);
        if (!encoder) return reject();
        DoEncoder(helper);
        const auto& state = *encoder;
        if (!std::isfinite(state.mpeg.slot_lag) || std::abs(state.mpeg.slot_lag) > 1 ||
            state.bs.cache_bits <= 0 || state.bs.cache_bits > 32 ||
            state.ResvSize < -4096 || state.ResvSize > 4096 ||
            state.subband.off[0] < 0 || state.subband.off[0] > HAN_SIZE - 32 ||
            state.subband.off[0] % 32)
            return reject();
        for (const auto& granule : state.side_info.gr)
            if (std::abs(int64_t(granule.ch[0].tt.quantizerStepSize)) > 255) return reject();
    } else if (recordPcmCount || captureRemainder) return reject();
    if (!chunk->IsAtEnd()) return reject();
    SetInterrupt(irqAsserted);
}

template <typename Helper>
void EmRegsAcerDSP::DoRegisters(Helper& helper) {
    helper.Do8(addressHigh).Do8(dataHigh).Do8(space).Do8(controlByte)
        .Do16(address).Do16(readWord).Do16(reply).Do16(parameter).Do16(commandWord).Do16(volume)
        .Do16(runType).Do32(filling).DoBool(irqAsserted)
        .Do32(end[0]).Do32(end[1]).Do32(consumed).DoBool(playing)
        .Do32(pcmPosition).Do32(pcmCount).Do32(pcmRate).Do32(phase)
        .Do32(recordBitrate).Do32(recordPcmCount).Do32(recordBank).Do32(recordOffset).Do32(recordTail)
        .Do16(recordReply).Do32(captureRemainder)
        .DoBool(recordReady).DoBool(readingRecord).DoBool(recordFinished);
}

template <typename Helper>
bool EmRegsAcerDSP::DoDecoder(Helper& helper) {
    bool finite = true;
    auto sample = [&](float& value) {
        static_assert(sizeof(float) == sizeof(uint32_t));
        uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        helper.Do32(bits);
        std::memcpy(&value, &bits, sizeof(bits));
        finite = finite && std::isfinite(value);
    };
    for (auto& channel : decoder.mdct_overlap)
        for (auto& value : channel) sample(value);
    for (auto& value : decoder.qmf_state) sample(value);
    helper.Do32(decoder.reserv).Do32(decoder.free_format_bytes)
        .DoBuffer(decoder.header, sizeof(decoder.header)).DoBuffer(decoder.reserv_buf, sizeof(decoder.reserv_buf));
    return finite;
}

template <typename Helper>
void EmRegsAcerDSP::DoEncoder(Helper& helper) {
    auto& state = *encoder;
    // Shine regenerates its tables and pointers. Keep the mono filter history and bits carried into the next frame.
    helper.DoDouble(state.mpeg.slot_lag)
        .Do32(state.bs.cache).Do32(state.bs.cache_bits)
        .Do32(state.ResvSize).Do32(state.subband.off[0]);
    for (auto& value : state.subband.x[0]) helper.Do32(value);
    for (auto& band : state.l3_sb_sample[0][0])
        for (auto& value : band) helper.Do32(value);
    for (auto& granule : state.side_info.gr) helper.Do32(granule.ch[0].tt.quantizerStepSize);
}
