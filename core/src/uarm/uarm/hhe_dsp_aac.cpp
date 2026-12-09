#include "hhe_dsp_aac.h"

#include <array>
#include <cstring>
#include <new>
#include <utility>

#include "../vo-aacenc/common/include/cmnMemory.h"
#include "../vo-aacenc/common/include/voAAC.h"

namespace hheDspCapture {

struct AacEncoder::State {
    explicit State(unsigned channels) : channels(channels) {}
    ~State() {
        if (handle) api.Uninit(handle);
    }

    bool init() {
        memory.Alloc = cmnMemAlloc;
        memory.Copy = cmnMemCopy;
        memory.Free = cmnMemFree;
        memory.Set = cmnMemSet;
        memory.Check = cmnMemCheck;
        VO_CODEC_INIT_USERDATA userData{};
        userData.memflag = VO_IMF_USERMEMOPERATOR;
        userData.memData = &memory;
        if (voGetAACEncAPI(&api) != VO_ERR_NONE ||
            api.Init(&handle, VO_AUDIO_CodingAAC, &userData) != VO_ERR_NONE) {
            return false;
        }

        AACENC_PARAM format{sampleRate, 32000, static_cast<short>(channels), 0};
        return api.SetParam(handle, VO_PID_AAC_ENCPARAM, &format) == VO_ERR_NONE;
    }

    const unsigned channels;
    VO_AUDIO_CODECAPI api{};
    VO_MEM_OPERATOR memory{};
    VO_HANDLE handle = nullptr;
};

AacEncoder::AacEncoder() = default;
AacEncoder::~AacEncoder() = default;

void AacEncoder::reset() {
    state.reset();
}

size_t AacEncoder::encodeBlock(const int16_t* pcm, unsigned channels, uint8_t* output, size_t capacity) {
    if (!pcm || !output || channels < 1 || channels > 2 || capacity < (maxBlockBytes / 2) * channels) {
        return 0;
    }
    if (!state || state->channels != channels) {
        std::unique_ptr<State> candidate(new (std::nothrow) State(channels));
        if (!candidate || !candidate->init()) return 0;
        state = std::move(candidate);
    }

    VO_CODECBUFFER input{};
    input.Buffer = reinterpret_cast<uint8_t*>(const_cast<int16_t*>(pcm));
    input.Length = framesPerBlock * channels * sizeof(int16_t);

    alignas(uint32_t) std::array<uint8_t, maxBlockBytes> encoded;
    VO_CODECBUFFER result{};
    result.Buffer = encoded.data();
    result.Length = encoded.size();
    if (state->api.SetInputData(state->handle, &input) != VO_ERR_NONE ||
        state->api.GetOutputData(state->handle, &result, nullptr) != VO_ERR_NONE ||
        result.Length > encoded.size() || result.Length > capacity) {
        return 0;
    }

    std::memcpy(output, encoded.data(), result.Length);
    return result.Length;
}

}  // namespace hheDspCapture
