#ifndef FROND_OMAP1710_DSP_CODECS_H
#define FROND_OMAP1710_DSP_CODECS_H

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/samplefmt.h>
}
#ifdef FROND_MAEMO_FAAD
#include <neaacdec.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

enum class Omap1710Codec { none, aac, amrNb, amrWb, ilbc };

class Omap1710Decoder {
   public:
    explicit Omap1710Decoder(Omap1710Codec kind) : kind(kind) {}
    Omap1710Decoder(const Omap1710Decoder&) = delete;
    Omap1710Decoder& operator=(const Omap1710Decoder&) = delete;

    ~Omap1710Decoder() {
#ifdef FROND_MAEMO_FAAD
        if (unframed) NeAACDecClose(unframed);
#endif
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&context);
    }

    static bool available(Omap1710Codec codec) { return avcodec_find_decoder(codecId(codec)) != nullptr; }

    bool producedAudio() const {
#ifdef FROND_MAEMO_FAAD
        if (unframedFailed) return false;
#endif
        return decodedAudio;
    }

#ifdef FROND_MAEMO_FAAD
    void setAacConfig(unsigned rateIndex, unsigned channels, unsigned profile) {
        aacRateIndex = rateIndex;
        aacChannels = channels;
        aacProfile = profile;
    }
#endif

    template <typename Output>
    void submit(const std::vector<uint8_t>& bytes, bool final, Output output) {
        if (kind == Omap1710Codec::aac) {
            aacData.insert(aacData.end(), bytes.begin(), bytes.end());
#ifdef FROND_MAEMO_FAAD
            if (decodeUnframedAac(final, output)) return;
#endif
        } else if (bytes.empty() && !context) {
            return;
        }
        const unsigned blockSize = kind == Omap1710Codec::ilbc && bytes.size() >= 6 ? bytes.size() - 6 : 0;
        if (kind == Omap1710Codec::ilbc && !bytes.empty() && blockSize != 38 && blockSize != 50) return;
        if (!open(blockSize)) return;
        switch (kind) {
            case Omap1710Codec::aac: adts(output); break;
            case Omap1710Codec::amrNb:
            case Omap1710Codec::amrWb: amr(bytes, output); break;
            case Omap1710Codec::ilbc:
                if (blockSize && bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0 &&
                    bytes[3] == 0 && bytes[4] == 1 && bytes[5] == 0)
                    decode(bytes.data() + 6, blockSize, output);
                break;
            case Omap1710Codec::none: return;
        }
        if (final && avcodec_send_packet(context, nullptr) >= 0) drain(output);
    }

   private:
    const Omap1710Codec kind;
    AVCodecContext* context = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    std::vector<uint8_t> aacData;
    std::vector<uint32_t> pcm;
    bool decodedAudio = false;

#ifdef FROND_MAEMO_FAAD
    enum class AacFormat { unknown, adts, adif, raw };
    AacFormat aacFormat = AacFormat::unknown;
    NeAACDecHandle unframed = nullptr;
    unsigned aacRateIndex = 16, aacChannels = 0, aacProfile = 1;
    unsigned aacMinBytes = 0;
    bool unframedFailed = false;
#endif

    static AVCodecID codecId(Omap1710Codec codec) {
        switch (codec) {
            case Omap1710Codec::aac: return AV_CODEC_ID_AAC;
            case Omap1710Codec::amrNb: return AV_CODEC_ID_AMR_NB;
            case Omap1710Codec::amrWb: return AV_CODEC_ID_AMR_WB;
            case Omap1710Codec::ilbc: return AV_CODEC_ID_ILBC;
            case Omap1710Codec::none: return AV_CODEC_ID_NONE;
        }
        return AV_CODEC_ID_NONE;
    }

    bool open(unsigned blockSize) {
        if (context && (!blockSize || unsigned(context->block_align) == blockSize)) return true;
        avcodec_free_context(&context);
        const auto* codec = avcodec_find_decoder(codecId(kind));
        if (!codec) return false;
        if (!packet) packet = av_packet_alloc();
        if (!frame) frame = av_frame_alloc();
        if (!packet || !frame) return false;
        context = avcodec_alloc_context3(codec);
        if (!context) return false;
        if (blockSize) context->block_align = blockSize;
        if (avcodec_open2(context, codec, nullptr) >= 0) return true;
        avcodec_free_context(&context);
        return false;
    }

    static uint16_t sample(const uint8_t* data, unsigned index, AVSampleFormat format) {
        if (format == AV_SAMPLE_FMT_S16) {
            int16_t value;
            std::memcpy(&value, data + index * sizeof(value), sizeof(value));
            return value;
        }
        float value;
        std::memcpy(&value, data + index * sizeof(value), sizeof(value));
        if (!std::isfinite(value)) return 0;
        return int16_t(std::clamp(value * 32768.0f, -32768.0f, 32767.0f));
    }

    template <typename Output>
    void drain(Output output) {
        while (avcodec_receive_frame(context, frame) >= 0) {
            const auto format = AVSampleFormat(frame->format);
            const auto packed = av_get_packed_sample_fmt(format);
            const auto channels = frame->ch_layout.nb_channels;
            if (frame->sample_rate <= 0 || frame->nb_samples <= 0 || channels < 1 ||
                (packed != AV_SAMPLE_FMT_FLT && packed != AV_SAMPLE_FMT_S16))
                continue;
            const bool planar = av_sample_fmt_is_planar(format);
            const unsigned right = channels > 1 ? 1 : 0;
            pcm.clear();
            pcm.reserve(frame->nb_samples);
            for (int i = 0; i < frame->nb_samples; ++i) {
                const auto left = sample(frame->extended_data[0], planar ? i : i * channels, packed);
                const auto other = sample(frame->extended_data[planar ? right : 0],
                                          planar ? i : i * channels + right, packed);
                pcm.push_back(uint32_t(left) | (uint32_t(other) << 16));
            }
            decodedAudio = true;
            output(frame->sample_rate, pcm);
        }
    }

    template <typename Output>
    void decode(const uint8_t* data, unsigned size, Output output) {
        av_packet_unref(packet);
        if (av_new_packet(packet, size) < 0) return;
        std::memcpy(packet->data, data, size);
        if (avcodec_send_packet(context, packet) >= 0) drain(output);
    }

#ifdef FROND_MAEMO_FAAD
    bool openUnframedAac() {
        auto decoder = NeAACDecOpen();
        if (!decoder) return false;
        auto config = NeAACDecGetCurrentConfiguration(decoder);
        config->outputFormat = FAAD_FMT_16BIT;
        config->dontUpSampleImplicitSBR = 1;
        config->downMatrix = 1;
        NeAACDecSetConfiguration(decoder, config);

        unsigned long rate = 0;
        unsigned char channels = 0;
        long headerBytes = 0;
        if (aacFormat == AacFormat::adif) {
            headerBytes = NeAACDecInit(decoder, aacData.data(), aacData.size(), &rate, &channels);
        } else {
            // Convert the DSP profile index into the MPEG-4 AudioSpecificConfig object type.
            const unsigned asc = ((aacProfile + 1) << 11) | (aacRateIndex << 7) | (aacChannels << 3);
            unsigned char configBytes[] = {static_cast<uint8_t>(asc >> 8), static_cast<uint8_t>(asc)};
            if (NeAACDecInit2(decoder, configBytes, sizeof(configBytes), &rate, &channels) != 0)
                headerBytes = -1;
        }
        if (headerBytes < 0 || size_t(headerBytes) > aacData.size() || !rate || !channels ||
            (aacFormat == AacFormat::adif && headerBytes < 4)) {
            NeAACDecClose(decoder);
            return false;
        }
        unframed = decoder;
        aacMinBytes = channels * FAAD_MIN_STREAMSIZE;
        aacData.erase(aacData.begin(), aacData.begin() + headerBytes);
        return true;
    }

    template <typename Output>
    bool decodeUnframedAac(bool final, Output output) {
        if (aacFormat == AacFormat::unknown) {
            if (aacData.size() < 4) return true;
            const auto* data = aacData.data();
            if (std::memcmp(data, "ADIF", 4) == 0) {
                aacFormat = AacFormat::adif;
            } else if ((data[0] == 0xff && (data[1] & 0xf6) == 0xf0) ||
                       std::memcmp(data, "ID3", 3) == 0 ||
                       aacRateIndex >= 13 || aacChannels < 1 || aacChannels > 2 || aacProfile > 3) {
                aacFormat = AacFormat::adts;
            } else {
                aacFormat = AacFormat::raw;
            }
        }
        if (aacFormat == AacFormat::adts) return false;
        if (unframedFailed) {
            aacData.clear();
            return true;
        }
        if (!unframed && !openUnframedAac()) {
            // An ADIF header can span writes, including its program config comments.
            unframedFailed = final || aacData.size() >= 8192 || aacFormat == AacFormat::raw;
            if (unframedFailed) aacData.clear();
            return true;
        }

        size_t offset = 0;
        while (offset < aacData.size()) {
            const auto remaining = aacData.size() - offset;
            if (!final && remaining < aacMinBytes) break;
            // The guest sends DSP words and pads an odd final byte with zero.
            if (final && remaining == 1 && aacData[offset] == 0) {
                ++offset;
                break;
            }
            NeAACDecFrameInfo info{};
            const auto* samples = static_cast<const int16_t*>(
                NeAACDecDecode(unframed, &info, aacData.data() + offset, remaining));
            if (info.error || !info.bytesconsumed || info.bytesconsumed > remaining) {
                unframedFailed = true;
                offset = aacData.size();
                break;
            }
            offset += info.bytesconsumed;
            if (!samples || !info.samples || !info.channels || !info.samplerate) continue;
            pcm.clear();
            pcm.reserve(info.samples / info.channels);
            for (size_t i = 0; i + info.channels <= info.samples; i += info.channels) {
                const uint16_t left = samples[i];
                const uint16_t right = samples[i + (info.channels > 1 ? 1 : 0)];
                pcm.push_back(uint32_t(left) | (uint32_t(right) << 16));
            }
            decodedAudio = true;
            output(info.samplerate, pcm);
        }
        aacData.erase(aacData.begin(), aacData.begin() + offset);
        return true;
    }
#endif

    template <typename Output>
    void adts(Output output) {
        // The ARM sink submits 500-byte chunks, which can split an ADTS frame anywhere.
        size_t offset = 0;
        while (offset + 7 <= aacData.size()) {
            const auto* p = aacData.data() + offset;
            if (p[0] != 0xff || (p[1] & 0xf6) != 0xf0) {
                ++offset;
                continue;
            }
            const unsigned size = (unsigned(p[3] & 3) << 11) | (unsigned(p[4]) << 3) | (p[5] >> 5);
            if (size < (p[1] & 1 ? 7u : 9u)) {
                ++offset;
                continue;
            }
            if (size > aacData.size() - offset) break;
            decode(p, size, output);
            offset += size;
        }
        aacData.erase(aacData.begin(), aacData.begin() + offset);
    }

    template <typename Output>
    void amr(const std::vector<uint8_t>& bytes, Output output) {
        constexpr std::array<unsigned, 16> nb{13, 14, 16, 18, 20, 21, 27, 32, 6, 1, 1, 1, 1, 1, 1, 1};
        constexpr std::array<unsigned, 16> wb{18, 24, 33, 37, 41, 47, 51, 59, 61, 6, 6, 1, 1, 1, 1, 1};
        const bool wide = kind == Omap1710Codec::amrWb;
        const unsigned stride = wide ? 118 : 120;
        for (unsigned offset = 0; offset + 3 <= bytes.size(); offset += stride) {
            const auto* toc = bytes.data() + offset + 2;
            const unsigned size = (wide ? wb : nb)[(*toc >> 3) & 15];
            if (size > bytes.size() - offset - 2) break;
            decode(toc, size, output);
        }
    }
};

#endif
