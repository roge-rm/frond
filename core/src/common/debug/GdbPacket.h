#pragma once
// The packet layer of GDB's Remote Serial Protocol, shared by the GDB servers: hex, framing and a bounded reader.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace Gdb {

constexpr size_t packetSize = 4096;  // RSP PacketSize is hexadecimal: 1000.

inline int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool number(std::string_view& in, uint32_t& value) {
    value = 0;
    size_t n = 0;
    while (n < in.size() && hexDigit(in[n]) >= 0) {
        if (value > (UINT32_MAX - unsigned(hexDigit(in[n]))) / 16) return false;
        value = value * 16 + hexDigit(in[n++]);
    }
    in.remove_prefix(n);
    return n != 0;
}

inline bool take(std::string_view& in, char c) {
    if (in.empty() || in.front() != c) return false;
    in.remove_prefix(1);
    return true;
}

inline bool range(uint32_t addr, uint32_t len) { return uint64_t(addr) + len <= (1ull << 32); }

inline bool decodeHex(std::string_view in, uint8_t* out, size_t len) {
    if (in.size() != len * 2) return false;
    // Validate the whole input before writing any guest state.
    for (char c : in) if (hexDigit(c) < 0) return false;
    for (size_t i = 0; i < len; ++i) out[i] = uint8_t(hexDigit(in[2 * i]) * 16 + hexDigit(in[2 * i + 1]));
    return true;
}

inline std::string encodeHex(const uint8_t* bytes, size_t len) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out += digits[bytes[i] >> 4];
        out += digits[bytes[i] & 15];
    }
    return out;
}

inline std::string encodeHex(std::string_view text) {
    return encodeHex(reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

inline uint32_t littleEndian(const uint8_t* in) {
    return uint32_t(in[0]) | uint32_t(in[1]) << 8 | uint32_t(in[2]) << 16 | uint32_t(in[3]) << 24;
}

inline std::string frame(std::string_view data) {
    std::string out = "$";
    uint8_t sum = 0;
    for (unsigned char c : data) {
        if (c == '$' || c == '#' || c == '}' || c == '*') {
            out += '}'; sum += '}'; c ^= 0x20;
        }
        out += char(c); sum += c;
    }
    return out + "#" + encodeHex(&sum, 1);
}

// Takes the client's bytes one at a time. A packet over packetSize is read to its end and refused.
class PacketReader {
   public:
    enum class Event { none, interrupt, resend, refused, packet };

    void reset() {
        state = State::idle;
        input.clear();
    }
    const std::string& packet() const { return input; }

    Event feed(char c) {
        switch (state) {
            case State::idle:
                if (c == 3) return Event::interrupt;
                if (c == '-') return Event::resend;
                if (c == '$') {
                    start();
                    state = State::data;
                    escaped = false;
                }
                return Event::none;
            case State::data:
                if (c == '$' && !escaped) start();
                else if (c == '#' && !escaped) state = State::checksum1;
                else {
                    sum += uint8_t(c);
                    if (++wireSize > packetSize) oversized = true;
                    if (escaped) { if (!oversized) input += char(c ^ 0x20); escaped = false; }
                    else if (c == '}') escaped = true;
                    else if (!oversized) input += c;
                }
                return Event::none;
            case State::checksum1:
                if (hexDigit(c) < 0) {
                    state = State::idle;
                    return Event::refused;
                }
                expected = uint8_t(hexDigit(c) << 4);
                state = State::checksum2;
                return Event::none;
            case State::checksum2:
                state = State::idle;
                return hexDigit(c) < 0 || (expected | hexDigit(c)) != sum || oversized ? Event::refused : Event::packet;
        }
        return Event::none;
    }

   private:
    enum class State { idle, data, checksum1, checksum2 };

    void start() {
        input.clear();
        sum = 0;
        wireSize = 0;
        oversized = false;
    }

    State state = State::idle;
    bool escaped = false, oversized = false;
    uint8_t sum = 0, expected = 0;
    size_t wireSize = 0;
    std::string input;
};

}  // namespace Gdb
