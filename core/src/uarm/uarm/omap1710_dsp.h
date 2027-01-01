#ifndef FROND_OMAP1710_DSP_H
#define FROND_OMAP1710_DSP_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <vector>

#include "audio_input.h"
#include "audio_queue.h"

#ifdef FROND_MAEMO_FFMPEG
#include "omap1710_dsp_codecs.h"
#endif
#ifdef FROND_MAEMO_ILBC
#include <ilbc.h>
#endif
#include "../../../../vendor/minimp3/minimp3.h"

class Omap1710Dsp {
   public:
    static constexpr uint32_t ramBase = 0xe0000000;
    static constexpr uint32_t ramSize = 0x28000;
    static constexpr uint32_t mailboxBase = 0xfffcf000;
    static constexpr uint32_t mmuBase = 0xfffed200;
    static constexpr unsigned mailboxIrq = 10;

    enum class Gateway { os2006, diablo };

    Omap1710Dsp(uint8_t* internal, uint8_t* external, uint32_t externalBase, uint32_t externalSize,
                uint32_t clock, Gateway gateway = Gateway::os2006)
        : internal(internal), external(external), externalBase(externalBase), externalSize(externalSize), clock(clock),
          diablo(gateway == Gateway::diablo),
          systemReply(diablo ? 0x540010 : 0xfffd10), systemRequest(diablo ? 0x540050 : 0xfffd50),
          sequence(diablo ? 0x540008 : 0xfffd08), daramSync(diablo ? 0x32c : 0xf8f2),
          saramSync(diablo ? 0x1e81c : 0x1df64), sdramSync(diablo ? 0x540000 : 0xfffd00) {}

    AudioQueue* output = nullptr;
    AudioInputSource input{};
    bool microphoneFenced = false;

    bool irq() const { return !replies.empty(); }

    void sendMessage(uint32_t message, uint64_t now) {
        sendData = message;
        command((message >> 16) & 0x7fff, now);
    }

    size_t messageCount() const { return replies.size(); }

    uint32_t popMessage() {
        if (replies.empty()) return 0;
        const auto front = replies.front();
        replies.pop_front();
        return (uint32_t(front.command) << 16) | front.data;
    }

    bool mmu24xx(unsigned offset, bool write, uint32_t& value) {
        if ((offset & 3) || offset >= mmu24Registers.size() * 4) return false;
        auto& reg = mmu24Registers[offset / 4];
        const auto slot = (mmu24Registers[0x50 / 4] >> 4) & 31;
        if (!write) {
            switch (offset) {
                case 0x00: value = 0x20; break;
                case 0x14: value = 1; break;
                case 0x68: value = mmu24Entries[slot].cam; break;
                case 0x6c: value = mmu24Entries[slot].ram; break;
                default: value = reg; break;
            }
            return true;
        }
        switch (offset) {
            case 0x10:
                if (value & 2) {
                    mmu24Entries = {};
                    mmu24Registers = {};
                }
                reg = value & ~2u;
                break;
            case 0x18: reg &= ~value; break;
            case 0x54:
                if (value & 1) mmu24Entries[slot] = {mmu24Registers[0x58 / 4], mmu24Registers[0x5c / 4]};
                break;
            case 0x60:
                for (auto& entry : mmu24Entries)
                    if (!(entry.cam & 8)) entry.cam &= ~4u;
                break;
            case 0x64: {
                const auto tag = mmu24Registers[0x58 / 4];
                for (auto& entry : mmu24Entries)
                    if ((entry.cam & 0xfffff003) == (tag & 0xfffff003)) entry.cam &= ~4u;
                break;
            }
            default: reg = value; break;
        }
        return true;
    }

    // What a DSP byte address reaches, or null when nothing is mapped there.
    uint8_t* memory(uint32_t offset, uint32_t size) const { return address(offset, size); }

    uint64_t deadline() const { return nextAudio; }

    AudioInputDemand inputDemand() const {
        for (const auto& stream : streams) {
            if (stream.active && stream.record)
                return {true, microphoneFenced, AudioInputRoute::internalMic, stream.rate, 1};
        }
        return {false, microphoneFenced, AudioInputRoute::internalMic, 0, 1};
    }

    void tick(uint64_t now) {
        for (unsigned tid = 0; tid < streams.size(); ++tid) {
            auto& stream = streams[tid];
            if (now < stream.next) continue;
            const auto due = stream.next;
            stream.next = UINT64_MAX;
            if (stream.endPending) {
                if (blockReply(tid, {0x22, uint16_t(stream.endOk)})) stream.endPending = false;
                else stream.next = now + clock / 1000;
            } else if (stream.pcmV4 && stream.record) capturePcmV4(tid, stream, due);
            else if (stream.record) capture(tid, stream, due);
            else credit(tid, stream, due);
        }
        updateAudioPower();
        updateDeadline();
    }

    void reset() {
        replies.clear();
        sendData = 0;
        replySequence = 0;
        taskAddresses.fill(0);
        streams = {};
        mp3Bytes.clear();
        mp3dec_init(&mp3Decoder);
        nextAudio = UINT64_MAX;
        bufferHeld.fill(true);
        icrMask = 0;
        audioPowered = false;
    }

    bool mailbox(unsigned offset, bool write, uint32_t& value, uint64_t now) {
        switch (offset) {
            case 0x00:
                if (write) sendData = value;
                else value = sendData;
                return true;
            case 0x04:
                if (write) command(value & 0x7fff, now);
                else value = 0;
                return true;
            case 0x08:
                if (!write) value = irq() ? replies.front().data : 0;
                return true;
            case 0x0c:
                if (!write) {
                    value = irq() ? replies.front().command : 0;
                    if (irq()) replies.pop_front();
                }
                return true;
            case 0x1c:
                if (!write) value = irq();
                return true;
            case 0x10:
            case 0x14:
            case 0x18:
            case 0x20:
            case 0x24:
                if (!write) value = 0;
                return true;
            default:
                return false;
        }
    }

    bool mmu(unsigned offset, bool write, uint32_t& value) {
        if ((offset & 3) || offset >= registers.size() * 4) return false;
        auto& reg = registers[offset / 4];
        if (!write) {
            value = reg;
            return true;
        }
        reg = value;
        auto& entry = entries[(registers[0x24 / 4] >> 4) & 31];
        switch (offset) {
            case 0x08:
                if (!(value & 2)) entries.fill({});
                break;
            case 0x28:
                if (value & 2) {
                    for (unsigned i = 0; i < entry.size(); ++i) registers[0x44 / 4 + i] = entry[i];
                }
                if (value & 1) {
                    for (unsigned i = 0; i < entry.size(); ++i) entry[i] = registers[0x2c / 4 + i];
                    entry[1] |= 4;
                }
                break;
            case 0x3c:
                for (auto& slot : entries) {
                    if (!(slot[1] & 8)) slot[1] &= ~4;
                }
                break;
            case 0x40:
                entry[1] &= ~4;
                break;
        }
        return true;
    }

   private:
    friend struct Omap1710SnapshotCodec;
    friend struct Omap2420SnapshotCodec;

    static constexpr uint16_t anonymous = 0xfe, free = 0xff;
    // DSP byte addresses from the stock gateway image. Mailbox pointers use word addresses.
    static constexpr uint32_t globalBuffers = 0x200000;
    static constexpr unsigned bufferCount = 16, bufferWords = 512;

    struct TaskConfig {
        std::string_view name;
        uint32_t map;
        unsigned mapSize;
    };
    static constexpr std::array<TaskConfig, 4> os2006Tasks{{
        {"pcm0", 0x410000, 0x2000}, {"pcm1", 0x430000, 0x2000},
        {"avsync", 0, 0}, {"audiopp", 0, 0},
    }};
    static constexpr std::array<TaskConfig, 5> diabloTasks{{
        {"pcm3", 0x220000, 0x6000}, {"pcm_rec1", 0x450000, 0x2000},
        {"pcm1", 0x430000, 0x2000}, {"audiopp", 0, 0}, {"pcm0", 0x410000, 0x2000},
    }};
    static constexpr uint32_t taskName = 0xf900;

    size_t staticTaskCount() const { return diablo ? diabloTasks.size() : os2006Tasks.size(); }
    const TaskConfig& staticTask(unsigned tid) const { return diablo ? diabloTasks[tid] : os2006Tasks[tid]; }

    enum class SampleFormat { linear, muLaw, aLaw };

#ifdef FROND_MAEMO_ILBC
    using IlbcEncoder = iLBC_encinst_t_;

    struct FreeIlbcEncoder {
        void operator()(IlbcEncoder* encoder) const { WebRtcIlbcfix_EncoderFree(encoder); }
    };
#endif

    struct Stream {
        uint32_t map = 0;
        unsigned words = 0, rate = 44100, channels = 2, frameSamples = 160;
        unsigned phase = 0;
        SampleFormat sampleFormat = SampleFormat::linear;
        uint64_t next = UINT64_MAX;
        bool active = false, record = false, creditPending = false, mp3 = false, endPending = false;
        bool endOk = true, pcmV4 = false, captureStarting = false;
#ifdef FROND_MAEMO_FFMPEG
        Omap1710Codec codec = Omap1710Codec::none;
        std::unique_ptr<Omap1710Decoder> decoder;
#ifdef FROND_MAEMO_FAAD
        unsigned aacRateIndex = 16, aacChannels = 0, aacProfile = 1;
#endif
#endif
#ifdef FROND_MAEMO_ILBC
        bool ilbcRecord = false, ilbcDtx = false;
        unsigned ilbcQuietSamples = 0;
        std::unique_ptr<IlbcEncoder, FreeIlbcEncoder> ilbcEncoder;
#endif
    };

    using TlbEntry = std::array<uint16_t, 4>;
    struct Reply { uint16_t command, data; };

    uint8_t* const internal;
    uint8_t* const external;
    const uint32_t externalBase, externalSize, clock;
    const bool diablo;
    const uint32_t systemReply, systemRequest, sequence, daramSync, saramSync, sdramSync;
    std::array<TlbEntry, 32> entries{};
    struct Mmu24Entry { uint32_t cam = 0, ram = 0; };
    std::array<Mmu24Entry, 32> mmu24Entries{};
    std::array<uint32_t, 0x74 / 4> mmu24Registers{};
    std::array<uint16_t, 22> registers{};
    std::deque<Reply> replies;
    std::array<uint32_t, 254> taskAddresses{};
    std::array<bool, bufferCount> bufferHeld{};
    std::array<Stream, 254> streams{};
    mp3dec_t mp3Decoder{};
    std::vector<uint8_t> mp3Bytes;
    uint16_t icrMask = 0;
    bool audioPowered = false;
    uint64_t nextAudio = UINT64_MAX;
    uint16_t sendData = 0;
    unsigned replySequence = 0;

    uint8_t* address(uint32_t offset, uint32_t size) const {
        if (offset < ramSize && size <= ramSize - offset) return internal + offset;
        if (diablo) {
            constexpr std::array<uint32_t, 4> sizes{0x100000, 0x10000, 0x1000, 0x1000000};
            for (const auto& entry : mmu24Entries) {
                if (!(entry.cam & 4)) continue;
                const uint32_t pageSize = sizes[entry.cam & 3];
                const uint32_t tag = entry.cam & ~(pageSize - 1);
                if (offset - tag >= pageSize || size > pageSize - (offset - tag)) continue;
                const uint32_t mapped = (entry.ram & ~(pageSize - 1)) + (offset - tag) - externalBase;
                if (mapped < externalSize && size <= externalSize - mapped) return external + mapped;
            }
            return nullptr;
        }
        constexpr std::array<uint32_t, 4> pageSizes{0x100000, 0x10000, 0x1000, 0x400};
        for (const auto& entry : entries) {
            if (!(entry[1] & 4)) continue;
            const uint32_t pageSize = pageSizes[entry[1] & 3];
            const uint32_t tag = (((entry[0] & 3u) << 22) | (entry[1] << 6)) & ~(pageSize - 1);
            if (offset - tag >= pageSize || size > pageSize - (offset - tag)) continue;
            const uint32_t page = (uint32_t(entry[2]) << 16) | (entry[3] & 0xfc00);
            const uint32_t mapped = page + (offset - tag) - externalBase;
            if (mapped < externalSize && size <= externalSize - mapped) return external + mapped;
        }
        return nullptr;
    }

    uint16_t load(uint32_t offset) const {
        const auto* p = address(offset, 2);
        return p ? p[0] | (p[1] << 8) : 0;
    }

    uint32_t loadWordAddress(uint32_t offset) const {
        return ((uint32_t(load(offset)) << 16) | load(offset + 2)) << 1;
    }

    void store(uint32_t offset, uint16_t value) {
        auto* p = address(offset, 2);
        if (!p) return;
        p[0] = value & 0xff;
        p[1] = value >> 8;
    }

    // The DSP waits for the ARM to empty its mailbox before posting again. Replies past this
    // depth stand for a DSP stalled on a full mailbox, so they're dropped (and the snapshot's
    // 4096 limit is never reached).
    static constexpr size_t replyDepth = 64;

    void reply(unsigned command, unsigned argument, uint16_t data = 0) {
        if (replies.size() >= replyDepth) return;
        const auto value = uint16_t((command << 8) | argument | ((replySequence++ & 1) << 15));
        replies.push_back({value, data});
        store(sequence, replySequence);
    }

    static constexpr uint32_t bufferOffset(unsigned bid) {
        return globalBuffers + bid * (12 + 2 * bufferWords);
    }

    void yieldBuffer(unsigned bid) {
        const auto buf = bufferOffset(bid);
        store(buf + 4, anonymous);
        store(buf + 6, free);
        store(buf + 8, free);
        store(buf + 10, free);
        bufferHeld[bid] = false;
        reply(0x23, 0, bid);
    }

    void configure() {
        taskAddresses.fill(0);
        streams = {};
        mp3Bytes.clear();
        mp3dec_init(&mp3Decoder);
        nextAudio = UINT64_MAX;
        bufferHeld.fill(true);
        audioPowered = false;
        for (auto offset : {sequence, daramSync, saramSync, sdramSync}) {
            for (unsigned i = 0; i < 4; ++i) store(offset + i * 2, 0);
        }
        store(systemRequest, free);
        const std::array<uint16_t, 21> information{
            uint16_t(staticTaskCount()), bufferCount, bufferWords, globalBuffers >> 17, uint16_t(globalBuffers >> 1),
            uint16_t(systemReply >> 17), uint16_t(systemReply >> 1), uint16_t(systemRequest >> 17), uint16_t(systemRequest >> 1),
            uint16_t(sequence >> 17), uint16_t(sequence >> 1), 0, 0, 0, 0,
            uint16_t(daramSync >> 17), uint16_t(daramSync >> 1), uint16_t(saramSync >> 17), uint16_t(saramSync >> 1),
            uint16_t(sdramSync >> 17), uint16_t(sdramSync >> 1),
        };
        for (unsigned i = 0; i < information.size(); ++i) store(systemReply + 2 + i * 2, information[i]);
        store(systemReply, anonymous);
        replySequence = 0;
        reply(0x70, 0x70, 0x19);
        reply(0x70, 0x28, systemReply >> 17);
        reply(0x70, 0xa9, (systemReply >> 1) & 0xffff);
    }

    void configureTask(unsigned tid, const TaskConfig& task) {
        auto& stream = streams[tid];
        stream = {};
        stream.map = task.map;
        stream.words = task.mapSize / 2;
        stream.pcmV4 = task.name == "pcm3" || task.name == "pcm_rec1";
        stream.record = task.name == "pcm_rec" || task.name == "pcm_rec1" || task.name == "g711_enc";
#ifdef FROND_MAEMO_ILBC
        stream.ilbcRecord = task.name == "ilbc_enc";
        stream.record |= stream.ilbcRecord;
#endif
        stream.mp3 = task.name == "mp3dec";
#ifdef FROND_MAEMO_FFMPEG
        stream.codec = mediaCodec(task.name);
#endif
        if (stream.mp3) {
            mp3Bytes.clear();
            mp3dec_init(&mp3Decoder);
        }
        if (stream.record) stream.channels = 1;
        for (unsigned i = 0; i < task.name.size(); ++i) store(taskName + 2 * i, task.name[i]);
        store(taskName + 2 * task.name.size(), 0);
        const std::array<uint16_t, 11> information{
            0x0e, 0, 0, 0, 0, uint16_t(task.map >> 17), uint16_t(task.map >> 1),
            uint16_t(task.mapSize >> 17), uint16_t(task.mapSize >> 1),
            taskName >> 17, taskName >> 1,
        };
        for (unsigned i = 0; i < information.size(); ++i) store(systemReply + 2 + 2 * i, information[i]);
        store(systemReply, tid);
        reply(0x60, tid);
    }

    void addTask() {
        const auto desc = loadWordAddress(systemRequest + 2);
        const bool valid = load(systemRequest) == anonymous && desc < 0x1000000 && load(desc) == 0xdead;
        store(systemRequest, free);
        std::array<char, 16> name{};
        if (valid && !dynamicTask(desc, name).name.empty()) {
            auto slot = std::find(taskAddresses.begin() + staticTaskCount(), taskAddresses.end(), 0);
            if (slot != taskAddresses.end()) {
                *slot = desc;
                reply(0x62, slot - taskAddresses.begin());
                return;
            }
        }
        reply(0x62, anonymous);
    }

    TaskConfig dynamicTask(uint32_t desc, std::array<char, 16>& text) const {
        // COFF task descriptors contain a native C55x word pointer.
        const auto nameOffset = loadWordAddress(desc + 4);
        for (unsigned i = 0; i + 1 < text.size(); ++i) {
            text[i] = load(nameOffset + 2 * i) & 0xff;
            if (!text[i]) break;
        }
        const std::string_view name{text.data()};
        // The loader maps these external segments before registering the tasks.
        if (name == "pcm2") return {name, 0x208000, 0x6000};
        if (name == "mp3dec") return {name, diablo ? 0x454000u : 0x450000u, 0x4000};
        if (name == "pcm_rec") return {name, 0x400000, 0x2000};
        if (name == "g711_enc") return {name, 0x460000, 0x2000};
        if (name == "g711_dec") return {name, 0x462000, 0x2000};
        if (name == "aep") return {name, 0x464000, 0x2000};
#ifdef FROND_MAEMO_ILBC
        if (name == "ilbc_enc") return {name, 0x470000, 0x2000};
#endif
#ifdef FROND_MAEMO_FFMPEG
        if (Omap1710Decoder::available(mediaCodec(name))) {
            if (name == "aacdec") return {name, 0x468000, 0x2000};
            if (name == "amrnb") return {name, 0x46a000, 0x2000};
            if (name == "amrwb") return {name, 0x46c000, 0x2000};
            if (name == "ilbc_dec") return {name, 0x46e000, 0x2000};
        }
#endif
        return {};
    }

    bool blockReply(unsigned tid, std::initializer_list<uint16_t> words) {
        const auto line = std::find(bufferHeld.begin(), bufferHeld.end(), true);
        if (line == bufferHeld.end()) return false;
        const unsigned bid = line - bufferHeld.begin();
        *line = false;
        const auto buf = bufferOffset(bid);
        store(buf, words.size());
        store(buf + 2, 0xffff);
        store(buf + 4, anonymous);
        store(buf + 8, tid);
        store(buf + 10, tid);
        unsigned i = 0;
        for (auto word : words) store(buf + 12 + 2 * i++, word);
        reply(0x20, tid, bid);
        return true;
    }

    void credit(unsigned tid, Stream& stream, uint64_t now) {
        if (!stream.active || stream.creditPending) return;
        stream.creditPending = blockReply(tid, {3, 1, uint16_t(stream.words)});
        if (!stream.creditPending) stream.next = now + clock / 1000;
    }

    void updateDeadline() {
        nextAudio = UINT64_MAX;
        for (const auto& stream : streams) nextAudio = std::min(nextAudio, stream.next);
    }

    static uint8_t encodeMuLaw(int sample) {
        const unsigned mask = sample < 0 ? 0x7f : 0xff;
        const unsigned magnitude = std::min(std::abs(sample), 32635) + 132;
        unsigned segment = 0;
        while (segment < 7 && magnitude >= (0x100u << segment)) ++segment;
        return ((segment << 4) | ((magnitude >> (segment + 3)) & 0xf)) ^ mask;
    }

    static uint8_t encodeALaw(int sample) {
        const unsigned mask = sample < 0 ? 0x55 : 0xd5;
        const unsigned magnitude = (sample < 0 ? -sample - 1 : sample) >> 3;
        unsigned segment = 0;
        while (segment < 7 && magnitude >= (0x20u << segment)) ++segment;
        return ((segment << 4) | ((magnitude >> std::max(1u, segment)) & 0xf)) ^ mask;
    }

    int16_t microphoneSample(unsigned rate) const {
        return input.pull && !microphoneFenced
            ? input.pull(input.context, AudioInputRoute::internalMic, rate, 1)
            : 0;
    }

#ifdef FROND_MAEMO_ILBC
    template <typename Result, typename Length, typename Byte>
    static int encodeIlbc(Result (*encode)(IlbcEncoder*, const int16_t*, Length, Byte*),
                          IlbcEncoder* encoder, const int16_t* samples, unsigned frames, void* output) {
        return encode(encoder, samples, frames, static_cast<Byte*>(output));
    }

    // Hold speech mode for 80 ms after activity to keep quiet word endings.
    static constexpr unsigned ilbcHangoverSamples = 640;

    static bool initialiseIlbcCapture(Stream& stream, unsigned frames, bool dtx) {
        if (frames != 160 && frames != 240) return false;
        IlbcEncoder* instance = nullptr;
        if (WebRtcIlbcfix_EncoderCreate(&instance) != 0) return false;
        stream.ilbcEncoder.reset(instance);
        stream.rate = 8000;
        stream.frameSamples = frames;
        stream.ilbcDtx = dtx;
        stream.ilbcQuietSamples = ilbcHangoverSamples;
        if (WebRtcIlbcfix_EncoderInit(instance, frames / 8) == 0) return true;
        stream.ilbcEncoder.reset();
        return false;
    }

    void captureIlbc(unsigned tid, Stream& stream, uint64_t now) {
        if (!stream.ilbcEncoder) return;
        if (std::find(bufferHeld.begin(), bufferHeld.end(), true) == bufferHeld.end()) {
            stream.next = now + clock / 1000;
            return;
        }

        std::array<int16_t, 240> samples;
        uint64_t power = 0;
        for (unsigned i = 0; i < stream.frameSamples; ++i) {
            const int sample = microphoneSample(stream.rate);
            samples[i] = sample;
            power += sample * sample;
        }
        if (stream.ilbcDtx) {
            // Treat input below about -60 dBFS RMS as silence.
            constexpr unsigned silencePower = 32 * 32;
            stream.ilbcQuietSamples = power > silencePower * stream.frameSamples
                ? 0 : std::min(stream.ilbcQuietSamples + stream.frameSamples, ilbcHangoverSamples);
        }

        const unsigned bytes = stream.frameSamples == 160 ? 38 : 50;
        std::array<int16_t, 25> packet{};
        unsigned frameWords = 0;
        if (!stream.ilbcDtx || stream.ilbcQuietSamples < ilbcHangoverSamples) {
            const int encoded = encodeIlbc(WebRtcIlbcfix_Encode, stream.ilbcEncoder.get(),
                                           samples.data(), stream.frameSamples, packet.data());
            if (encoded == int(bytes)) frameWords = bytes / 2;
        }
        // The stock DTX reader skips a type-0 word and returns type-1 payloads.
        store(stream.map, frameWords ? 1 : 0);
        const auto* data = reinterpret_cast<const uint8_t*>(packet.data());
        for (unsigned i = 0; i < frameWords * 2; ++i) {
            if (auto* byte = address(stream.map + 2 + i, 1)) *byte = data[i];
        }
        blockReply(tid, {0x25, 1, uint16_t(1 + frameWords), 0, 0, 0});
    }
#endif

    void capturePcmV4(unsigned tid, Stream& stream, uint64_t now) {
        // The Diablo ALSA client reads raw PCM from mmap before asking for the next frame.
        const bool ready = stream.captureStarting ? blockReply(tid, {4, 1})
            : blockReply(tid, {0x25, 1, uint16_t(stream.frameSamples), 0, 0, 0});
        if (!ready) {
            stream.next = now + clock / 1000;
            return;
        }
        stream.captureStarting = false;
        for (unsigned i = 0; i < stream.frameSamples; ++i)
            store(stream.map + i * 2, microphoneSample(stream.rate));
    }

    void capture(unsigned tid, Stream& stream, uint64_t now) {
#ifdef FROND_MAEMO_ILBC
        if (stream.ilbcRecord) {
            captureIlbc(tid, stream, now);
            return;
        }
#endif
        const bool linear = stream.sampleFormat == SampleFormat::linear;
        const unsigned words = linear ? stream.frameSamples : stream.frameSamples / 2;
        if (!blockReply(tid, {0x25, 1, uint16_t(words + 1), 0, 0, 0})) {
            stream.next = now + clock / 1000;
            return;
        }
        store(stream.map, 1);
        for (unsigned i = 0; i < stream.frameSamples; ++i) {
            const int16_t sample = microphoneSample(stream.rate);
            if (linear) {
                store(stream.map + 2 + i * 2, sample);
            } else if (auto* byte = address(stream.map + 2 + i, 1)) {
                *byte = stream.sampleFormat == SampleFormat::muLaw ? encodeMuLaw(sample) : encodeALaw(sample);
            }
        }
    }

    uint64_t guestNanoseconds(uint64_t cycles) const {
        return cycles / clock * 1000000000 + (cycles % clock) * 1000000000 / clock;
    }

    void outputFrame(Stream& stream, uint16_t left, uint16_t right) {
        stream.phase += 44100;
        while (stream.phase >= stream.rate) {
            audioQueuePush(output, uint32_t(left) | (uint32_t(right) << 16));
            stream.phase -= stream.rate;
        }
    }

    uint64_t decodeMp3(Stream& stream, unsigned words, uint64_t now, bool final) {
        constexpr size_t retainedLimit = 16384;
        const unsigned bytes = 2 * std::min(words, stream.words);
        if (mp3Bytes.size() > retainedLimit) mp3Bytes.clear();
        for (unsigned i = 0; i < bytes; ++i) {
            const auto* byte = address(stream.map + i, 1);
            if (!byte) break;
            mp3Bytes.push_back(*byte);
        }

        uint64_t duration = 0;
        size_t consumed = 0;
        std::array<int16_t, MINIMP3_MAX_SAMPLES_PER_FRAME> pcm;
        while (consumed + 4 <= mp3Bytes.size()) {
            mp3dec_frame_info_t info{};
            auto decoder = mp3Decoder;
            const int frames = mp3dec_decode_frame(&decoder, mp3Bytes.data() + consumed,
                                                   mp3Bytes.size() - consumed, pcm.data(), &info);
            if (!info.hz) {
                // Keep enough of the tail for an incomplete input frame.
                const auto remaining = mp3Bytes.size() - consumed;
                if (final || remaining > retainedLimit) consumed += final ? remaining : remaining - retainedLimit;
                break;
            }
            mp3Decoder = decoder;
            consumed += info.frame_bytes;
            if (frames <= 0) continue;
            if (stream.rate != unsigned(info.hz)) {
                stream.rate = info.hz;
                stream.phase = 0;
            }
            if (output) {
                audioQueueMark(output, guestNanoseconds(now + duration));
                for (int i = 0; i < frames; ++i) {
                    const auto left = pcm[i * info.channels];
                    outputFrame(stream, left, info.channels == 2 ? pcm[i * 2 + 1] : left);
                }
            }
            duration += uint64_t(frames) * clock / stream.rate;
        }
        mp3Bytes.erase(mp3Bytes.begin(), mp3Bytes.begin() + consumed);
        return duration;
    }

#ifdef FROND_MAEMO_FFMPEG
    static Omap1710Codec mediaCodec(std::string_view name) {
        if (name == "aacdec") return Omap1710Codec::aac;
        if (name == "amrnb") return Omap1710Codec::amrNb;
        if (name == "amrwb") return Omap1710Codec::amrWb;
        if (name == "ilbc_dec") return Omap1710Codec::ilbc;
        return Omap1710Codec::none;
    }

    uint64_t decodeMedia(Stream& stream, unsigned words, uint64_t now, bool final) {
        if (!stream.decoder) {
            stream.decoder = std::make_unique<Omap1710Decoder>(stream.codec);
#ifdef FROND_MAEMO_FAAD
            stream.decoder->setAacConfig(stream.aacRateIndex, stream.aacChannels, stream.aacProfile);
#endif
        }
        // iLBC counts only the compressed words, beyond its six-byte prefix.
        const unsigned prefix = stream.codec == Omap1710Codec::ilbc && words ? 6 : 0;
        const unsigned size = std::min(words * 2 + prefix, stream.words * 2);
        std::vector<uint8_t> bytes;
        bytes.reserve(size);
        for (unsigned i = 0; i < size; ++i) {
            const auto* byte = address(stream.map + i, 1);
            if (!byte) return 0;
            bytes.push_back(*byte);
        }

        uint64_t duration = 0;
        stream.decoder->submit(bytes, final, [&](unsigned rate, const std::vector<uint32_t>& frames) {
            if (stream.rate != rate) {
                stream.rate = rate;
                stream.phase = 0;
            }
            if (output) {
                audioQueueMark(output, guestNanoseconds(now + duration));
                for (const auto frame : frames) outputFrame(stream, frame, frame >> 16);
            }
            duration += uint64_t(frames.size()) * clock / rate;
        });
        return duration;
    }
#endif

    uint64_t decode(Stream& stream, unsigned words, uint64_t now, bool final) {
#ifdef FROND_MAEMO_FFMPEG
        if (stream.codec != Omap1710Codec::none) return decodeMedia(stream, words, now, final);
#endif
        return decodeMp3(stream, words, now, final);
    }

    static bool compressed(const Stream& stream) {
#ifdef FROND_MAEMO_FFMPEG
        return stream.mp3 || stream.codec != Omap1710Codec::none;
#else
        return stream.mp3;
#endif
    }

    static int16_t decodeCompanded(uint8_t data, SampleFormat format) {
        if (format == SampleFormat::muLaw) {
            const unsigned code = data ^ 0xff;
            const int magnitude = (((code & 0xf) << 3) + 132) << ((code >> 4) & 7);
            return code & 0x80 ? 132 - magnitude : magnitude - 132;
        }
        const unsigned code = data ^ 0x55;
        const unsigned segment = (code >> 4) & 7;
        const unsigned fraction = (code & 0xf) << 4;
        const int magnitude = segment ? (fraction + 0x108) << (segment - 1) : fraction + 8;
        return code & 0x80 ? magnitude : -magnitude;
    }

    void play(Stream& stream, unsigned words, uint64_t now) {
        const bool linear = stream.sampleFormat == SampleFormat::linear;
        const unsigned available = std::min(words, stream.words);
        const unsigned frames = linear ? available / stream.channels : available * 2;
        if (output && frames) {
            audioQueueMark(output, guestNanoseconds(now));
            for (unsigned i = 0; i < frames; ++i) {
                if (linear) {
                    const uint32_t address = stream.map + 2 * stream.channels * i;
                    const uint16_t left = load(address);
                    const uint16_t right = stream.channels == 2 ? load(address + 2) : left;
                    outputFrame(stream, left, right);
                } else if (const auto* byte = address(stream.map + i, 1)) {
                    const auto sample = decodeCompanded(*byte, stream.sampleFormat);
                    outputFrame(stream, sample, sample);
                }
            }
        }
        stream.creditPending = false;
        stream.next = now + std::max<uint64_t>(1, uint64_t(frames) * clock / stream.rate);
    }

    void receiveBlock(unsigned tid, unsigned bid, uint64_t now) {
        if (bid >= bufferCount) return;
        const auto buffer = bufferOffset(bid);
        const unsigned count = std::min<unsigned>(load(buffer), bufferWords);
        const uint32_t data = buffer + 12;
        if (count && tid < streams.size()) {
            auto& stream = streams[tid];
            if (stream.map) pcmCommand(tid, stream, data, count, now);
        }
        yieldBuffer(bid);
        updateAudioPower();
        updateDeadline();
    }

    void updateAudioPower() {
        if (!diablo) return;
        const auto active = [](const Stream& stream) { return stream.active || stream.endPending; };
        const bool needed = std::any_of(streams.begin(), streams.end(), active);
        if (needed == audioPowered) return;
        audioPowered = needed;
        reply(0x54, 1, needed ? 0 : 1);
    }

    void pcmCommand(unsigned tid, Stream& stream, uint32_t data, unsigned count, uint64_t now) {
        const auto code = load(data);
        switch (code) {
            case 1:
                if (stream.pcmV4) {
                    const auto words = uint16_t(stream.words);
                    blockReply(tid, {1, 1, uint16_t(words * 2), words, words});
                } else blockReply(tid, {code, 0});
                return;
            case 8:
                if (stream.pcmV4) {
                    const auto words = uint16_t(stream.words);
                    blockReply(tid, {8, words, 0, words, words, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
                    return;
                }
                blockReply(tid, {8, uint16_t(stream.words), 0, uint16_t(stream.words), uint16_t(stream.words),
                                 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0});
                return;
            case 2:
                stream.sampleFormat = SampleFormat::linear;
                if (count >= 4) {
                    constexpr std::array<unsigned, 12> rates{0, 0, 0, 48000, 44100, 32000,
                                                            24000, 22050, 16000, 12000, 11025, 8000};
                    const unsigned index = load(data + 4);
                    if (index < rates.size() && rates[index]) stream.rate = rates[index];
                    stream.channels = load(data + 6) == 1 ? 1 : 2;
#if defined(FROND_MAEMO_FFMPEG) && defined(FROND_MAEMO_FAAD)
                    if (stream.codec == Omap1710Codec::aac) stream.aacChannels = load(data + 6);
#endif
                    stream.phase = 0;
                }
                break;
            case 3:
                if (stream.active && (stream.creditPending || stream.pcmV4) && count >= 2) {
                    if (compressed(stream)) {
                        stream.creditPending = false;
                        stream.next = now + std::max<uint64_t>(1, decode(stream, load(data + 2), now, false));
                    } else play(stream, load(data + 2), now);
                }
                return;
            case 4:
                stream.active = true;
                if (stream.record) {
                    stream.captureStarting = stream.pcmV4;
                    stream.next = now + uint64_t(stream.frameSamples) * clock / stream.rate;
                } else if (stream.pcmV4) blockReply(tid, {4, 1});
                else credit(tid, stream, now);
                return;
            case 5:
            case 6:
            case 0x14:
                stream.active = stream.creditPending = stream.endPending = stream.captureStarting = false;
                stream.next = UINT64_MAX;
#ifdef FROND_MAEMO_FFMPEG
                if (code != 5) stream.decoder.reset();
#endif
                if (stream.mp3 && code != 5) {
                    mp3Bytes.clear();
                    mp3dec_init(&mp3Decoder);
                }
                break;
            case 0x22:
                if (compressed(stream) && count >= 2) {
                    stream.next = now + decode(stream, load(data + 2), now, true);
#ifdef FROND_MAEMO_FFMPEG
                    if (stream.codec != Omap1710Codec::none)
                        stream.endOk = stream.decoder && stream.decoder->producedAudio();
#endif
                    stream.active = stream.creditPending = false;
                    stream.endPending = true;
                    return;
                }
                blockReply(tid, {code, 0});
                return;
            case 0x25:
                if (stream.active && stream.record)
                    stream.next = now + uint64_t(stream.frameSamples) * clock / stream.rate;
                return;
            case 0x26:
#ifdef FROND_MAEMO_ILBC
                if (stream.ilbcRecord) {
                    const auto format = count >= 6 ? load(data + 2) : 0;
                    const bool ready = (format == 0xd || format == 0x12) &&
                                       initialiseIlbcCapture(stream, load(data + 10), format == 0x12);
                    blockReply(tid, {code, uint16_t(ready)});
                    return;
                }
#endif
                if (count >= 6) {
                    stream.rate = 8000;
                    const unsigned samples = load(data + 10);
                    stream.frameSamples = stream.pcmV4 ? std::clamp(samples, 160u, stream.words)
                                                      : std::clamp(samples / 80, 1u, 10u) * 80;
                    const auto format = load(data + 2);
                    if (format == 7 || format == 0x10) stream.sampleFormat = SampleFormat::muLaw;
                    else if (format == 8 || format == 0x11) stream.sampleFormat = SampleFormat::aLaw;
                    else stream.sampleFormat = SampleFormat::linear;
                }
                break;
#ifdef FROND_MAEMO_FFMPEG
            case 0x21:
                blockReply(tid, {code, uint16_t(stream.codec == Omap1710Codec::amrNb ||
                                                 stream.codec == Omap1710Codec::amrWb)});
                return;
            case 0x106:
#ifdef FROND_MAEMO_FAAD
                if (stream.codec == Omap1710Codec::aac && count >= 3) {
                    stream.aacRateIndex = load(data + 2);
                    stream.aacProfile = load(data + 4);
                }
#endif
                blockReply(tid, {code, uint16_t(stream.codec == Omap1710Codec::aac)});
                return;
#endif
            case 7:
            case 0xd:
            case 0xf:
            case 0x10:
                break;
            default:
                blockReply(tid, {code, 0});
                return;
        }
        blockReply(tid, {code, 1});
    }

    void command(unsigned value, uint64_t now) {
        const unsigned code = value >> 8, argument = value & 0xff;
        switch (code) {
            case 0x20: receiveBlock(argument, sendData, now); break;
            case 0x23:
                if (sendData < bufferCount) bufferHeld[sendData] = true;
                break;
            case 0x30:
                if (argument < staticTaskCount() && staticTask(argument).name == "audiopp" && !sendData) {
                    for (unsigned bid = 0; bid < bufferCount / 2; ++bid) yieldBuffer(bid);
                }
                if (sendData >= 0x9000 && sendData < 0x9200) reply(code, argument);
                if (load(systemRequest) == argument) store(systemRequest, free);
                break;
            case 0x32: reply(code, argument); break;
            case 0x54:
                if (diablo && argument == 1 && sendData == 6) reply(code, argument, sendData);
                break;
            case 0x60:
                if (argument < staticTaskCount()) configureTask(argument, staticTask(argument));
                else if (argument < taskAddresses.size() && taskAddresses[argument]) {
                    std::array<char, 16> name{};
                    configureTask(argument, dynamicTask(taskAddresses[argument], name));
                }
                break;
            case 0x62: addTask(); break;
            case 0x63:
                if (argument >= staticTaskCount() && argument < taskAddresses.size()) {
                    taskAddresses[argument] = 0;
                    streams[argument] = {};
                    updateAudioPower();
                    updateDeadline();
                    reply(code, argument);
                }
                break;
            case 0x70:
                if (argument == 0) configure();
                break;
            case 0x72:
                if (argument == 0 || argument == 2) reply(code, 4, argument ? 0 : load(sendData * 2));
                break;
            case 0x74:
                if (argument == 1) {
                    for (unsigned i = 0; i < 5; ++i) store(systemReply + 2 + i * 2, 0);
                    store(systemReply, anonymous);
                }
                if (argument <= 1) reply(code, argument, argument == 0 ? icrMask : 0);
                break;
            case 0x75:
                if (argument == 0) icrMask = sendData;
                break;
        }
    }
};

#endif
