#include "HelenDecoders.h"

#include <algorithm>

#include "nokia_dsp.h"

#ifdef FROND_MAEMO_FFMPEG
#include "omap1710_dsp_codecs.h"

namespace {
class LibraryDecoder final : public NokiaDspDecoder {
   public:
    LibraryDecoder(Omap1710Codec codec, Settings settings) : decoder(codec), headered(codec != Omap1710Codec::aac) {
#ifdef FROND_MAEMO_FAAD
        if (!headered) decoder.setAacConfig(settings.rateIndex, settings.channels, settings.profile);
#else
        (void)settings;
#endif
    }

    void decode(const uint8_t* data, size_t size, bool last, Output& output) override {
        // The decoder skips two bytes before an AMR frame.
        const size_t header = headered && size ? 2 : 0;
        std::vector<uint8_t> bytes(header + size);
        std::copy_n(data, size, bytes.begin() + ptrdiff_t(header));
        decoder.submit(bytes, last, [&](int rate, const std::vector<uint32_t>& pcm) {
            output.rate = uint32_t(rate);
            for (const uint32_t frame : pcm) {
                output.pcm.push_back(int16_t(frame));
                output.pcm.push_back(int16_t(frame >> 16));
            }
        });
    }

   private:
    Omap1710Decoder decoder;
    const bool headered;
};
}  // namespace

void useHelenDecoders() {
    NokiaDsp::setDecoderFactory([](NokiaDspDecoder::Format format, NokiaDspDecoder::Settings settings) {
        const Omap1710Codec codec = format == NokiaDspDecoder::Format::aac ? Omap1710Codec::aac
                                    : format == NokiaDspDecoder::Format::amr ? Omap1710Codec::amrNb
                                                                             : Omap1710Codec::amrWb;
        return std::unique_ptr<NokiaDspDecoder>(Omap1710Decoder::available(codec) ? new LibraryDecoder(codec, settings) : nullptr);
    });
}
#else
void useHelenDecoders() {}
#endif
