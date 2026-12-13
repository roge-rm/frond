#ifndef FROND_MOBITEX_FRAME_H
#define FROND_MOBITEX_FRAME_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace frondRadio {

constexpr size_t mobitexBlockSize = 18;
constexpr size_t mobitexMaximumBlocks = 32;
constexpr size_t mobitexFrameHeaderSize = 6;

enum class MobitexFrameType : uint8_t {
    data = 1,
    acknowledgement = 2,
    resend = 3,
    selectiveNak = 4,
    resent = 5,
    reservation = 6,
    goAhead = 9,
    free = 14,
    sweep = 15,
    poll = 17,
};

inline uint32_t MobitexAddress(const uint8_t* data) {
    return uint32_t(data[0]) << 16 | uint32_t(data[1]) << 8 | data[2];
}

inline void PutMobitexAddress(uint8_t* data, uint32_t address) {
    data[0] = uint8_t(address >> 16);
    data[1] = uint8_t(address >> 8);
    data[2] = uint8_t(address);
}

struct MobitexFrameView {
    uint32_t address;
    MobitexFrameType type;
    uint8_t sequence;
    bool asksForAck;
    const uint8_t* payload;
    size_t payloadSize;
};

inline std::optional<MobitexFrameView> DecodeMobitexFrame(const uint8_t* data, size_t size) {
    if (!data || size < mobitexBlockSize || size > mobitexBlockSize * mobitexMaximumBlocks ||
        size != size_t(data[5]) * mobitexBlockSize)
        return std::nullopt;

    const auto type = MobitexFrameType(data[3] & 0x1f);
    size_t end = size;
    if (type == MobitexFrameType::data) {
        // A data frame splits the unpadded last-block size across bytes 3 and 4.
        const unsigned lastBlockBytes = ((data[3] & 0x60) >> 1) | (data[4] >> 4);
        if (lastBlockBytes == 0 || lastBlockBytes > mobitexBlockSize) return std::nullopt;
        end = size - mobitexBlockSize + lastBlockBytes;
        if (end < mobitexFrameHeaderSize) return std::nullopt;
    }

    return MobitexFrameView{MobitexAddress(data), type, uint8_t(data[4] & 0x0f),
                            (data[3] & 0x80) != 0, data + mobitexFrameHeaderSize,
                            end - mobitexFrameHeaderSize};
}

inline std::vector<uint8_t> MakeMobitexFrame(uint32_t address, MobitexFrameType type, uint8_t flags,
                                             const std::vector<uint8_t>& payload, bool askForAck) {
    constexpr size_t maxPayload =
        mobitexBlockSize * mobitexMaximumBlocks - mobitexFrameHeaderSize;
    if (address > 0xffffff || payload.size() > maxPayload) return {};

    const size_t length = mobitexFrameHeaderSize + payload.size();
    const size_t blocks = (length + mobitexBlockSize - 1) / mobitexBlockSize;
    std::vector<uint8_t> frame(blocks * mobitexBlockSize);
    PutMobitexAddress(frame.data(), address);
    frame[3] = static_cast<uint8_t>(type) | (askForAck ? 0x80 : 0);
    frame[4] = flags;
    if (type == MobitexFrameType::data) {
        const unsigned lastBlockBytes = length - (blocks - 1) * mobitexBlockSize;
        frame[3] |= (lastBlockBytes << 1) & 0x60;
        frame[4] = (lastBlockBytes << 4) | (flags & 0x0f);
    }
    frame[5] = uint8_t(blocks);
    std::copy(payload.begin(), payload.end(), frame.begin() + mobitexFrameHeaderSize);
    return frame;
}

}  // namespace frondRadio

#endif
