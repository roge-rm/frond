#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace frondRadio {

// Device Emulator CAIF frames carry STX, a little-endian length, a channel,
// the payload and a reflected CCITT CRC over the channel and payload.
class CaifFrame {
public:
    static constexpr size_t maxLength = 4000;
    using Bytes = std::vector<uint8_t>;

    std::optional<Bytes> Receive(uint8_t byte) {
        if (input.empty() && byte != 2) return {};
        input.push_back(byte);
        if (input.size() < 3) return {};
        const auto length = Length(input);
        if (length < 4 || length > maxLength) {
            input.clear();
            return {};
        }
        if (input.size() != length + 3) return {};
        const uint16_t check = input[length + 1] | (uint16_t(input[length + 2]) << 8);
        const bool valid = Crc(input.data() + 3, length - 2) == check;
        Bytes frame;
        if (valid) frame.assign(input.begin() + 3, input.end() - 2);
        input.clear();
        if (!valid) return {};
        return frame;
    }

    void Reset() { input.clear(); }

    template <typename Helper>
    bool State(Helper& helper) {
        uint32_t size = input.size();
        helper.Do32(size);
        if (size > maxLength + 2) return false;
        input.resize(size);
        if (size) helper.DoBuffer(input.data(), size);
        if (size && input[0] != 2) return false;
        if (size >= 3) {
            const auto length = Length(input);
            if (length < 4 || length > maxLength || size >= length + 3) return false;
        }
        return true;
    }

    static Bytes Encode(uint8_t channel, const uint8_t* payload, size_t size) {
        const auto length = size + 3;
        if (!size || length > maxLength) return {};
        Bytes frame{2, uint8_t(length), uint8_t(length >> 8), channel};
        frame.insert(frame.end(), payload, payload + size);
        const auto crc = Crc(frame.data() + 3, size + 1);
        frame.push_back(uint8_t(crc));
        frame.push_back(uint8_t(crc >> 8));
        return frame;
    }

private:
    static size_t Length(const Bytes& bytes) { return bytes[1] | (size_t(bytes[2]) << 8); }

    static uint16_t Crc(const uint8_t* data, size_t size) {
        uint16_t crc = 0xffff;
        for (size_t i = 0; i < size; ++i) {
            crc ^= data[i];
            for (int bit = 0; bit < 8; ++bit)
                crc = (crc >> 1) ^ ((crc & 1) ? 0x8408 : 0);
        }
        return crc;
    }

    Bytes input;
};

} // namespace frondRadio
