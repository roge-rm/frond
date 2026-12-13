#ifndef FROND_PALM_NET_PROTOCOL_H
#define FROND_PALM_NET_PROTOCOL_H

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace frondRadio::palmNet {

class BitReader {
   public:
    BitReader(const uint8_t* data, size_t size) : data(data), size(size) {}

    uint32_t Get(unsigned count) {
        uint32_t value = 0;
        for (unsigned index = 0; index < count; ++index) {
            if (bit / 8 == size) {
                valid = false;
                return 0;
            }
            value = (value << 1) | ((data[bit / 8] >> (7 - bit % 8)) & 1);
            ++bit;
        }
        return value;
    }

    uint32_t GetUIntV() {
        for (const auto width : {0u, 3u, 6u, 16u}) {
            if (!Get(1)) return Get(width);
        }
        return Get(32);
    }

    void Align() { Get((8 - bit % 8) % 8); }

    bool Valid() const { return valid; }
    size_t ByteOffset() const { return bit / 8; }

   private:
    const uint8_t* data;
    size_t size;
    size_t bit = 0;
    bool valid = true;
};

class BitWriter {
   public:
    void Put(uint32_t value, unsigned count) {
        while (count) {
            if (bit == 0) bytes.push_back(0);
            bytes.back() |= ((value >> --count) & 1) << (7 - bit);
            bit = (bit + 1) % 8;
        }
    }

    void PutUIntV(uint32_t value) {
        if (value == 0)
            Put(0, 1);
        else if (value <= 7)
            Put(0x10 | value, 5);
        else if (value <= 63)
            Put(0x180 | value, 9);
        else if (value <= 65535)
            Put(0xe0000 | value, 20);
        else {
            Put(0xf, 4);
            Put(value, 32);
        }
    }

    void PutString(std::string_view value) {
        for (unsigned char byte : value) Put(byte, 8);
    }

    void Align() { bit = 0; }

    std::vector<uint8_t> Take() { return std::move(bytes); }

   private:
    std::vector<uint8_t> bytes;
    unsigned bit = 0;
};

constexpr size_t maxRmpDatagram = 483;

struct RmpFragment {
    bool last;
    uint16_t sequence;
    size_t offset;
};

inline std::optional<RmpFragment> DecodeRmp(const uint8_t* data, size_t size) {
    if (!data || size == 0 || size > maxRmpDatagram) return {};
    BitReader reader(data, size);
    const bool last = reader.Get(1);
    const auto sequence = reader.GetUIntV();
    reader.Align();
    if (!reader.Valid() || sequence > 65535) return {};
    return RmpFragment{last, uint16_t(sequence), reader.ByteOffset()};
}

inline std::vector<std::vector<uint8_t>> EncodeRmp(const std::vector<uint8_t>& message) {
    constexpr size_t maxMessageSize = 1024 * 1024;
    if (message.size() > maxMessageSize) return {};
    std::vector<std::vector<uint8_t>> datagrams;
    size_t offset = 0;
    do {
        BitWriter writer;
        writer.Put(0, 1);
        writer.PutUIntV(datagrams.size());
        auto datagram = writer.Take();
        const size_t count = std::min(message.size() - offset, maxRmpDatagram - datagram.size());
        if (offset + count == message.size()) datagram.front() |= 0x80;
        datagram.insert(datagram.end(), message.begin() + offset, message.begin() + offset + count);
        datagrams.push_back(std::move(datagram));
        offset += count;
    } while (offset < message.size());
    return datagrams;
}

// This marker is only used on the emulated link to Frond's Palm.Net proxy.
constexpr uint32_t localSecurityMarker = 0x46726f6e;

struct WebRequest {
    std::string url;
    uint64_t responseLimit = 0;
    uint32_t command = 0;
    uint32_t screenWidthCode = 0;
    uint32_t displayFlags = 0;
    uint32_t displayVersion = 0;
    bool localSecurity = false;
    std::optional<uint8_t> compression;
    std::optional<std::vector<uint8_t>> form;
};

inline std::optional<std::string> DecodeUrl(BitReader& reader) {
    const auto scheme = reader.Get(3);
    const bool packed = reader.Get(1);
    std::string url;
    switch (scheme) {
        case 0: url = "http://"; break;
        case 1: url = "https://"; break;
        case 2: url = "ftp://"; break;
        case 7: break;
        default: return {};
    }

    constexpr size_t maxUrlLength = 4096;
    while (reader.Valid() && url.size() <= maxUrlLength) {
        const auto code = reader.Get(packed ? 5 : 8);
        if (code == 0) {
            if (reader.Valid()) return url;
            break;
        }
        if (!packed) url += char(code);
        else if (code == 1) url += char(reader.Get(8));
        else if (code == 2) url += ".com";
        else if (code == 3) url += "www.";
        else if (code == 4) url += '/';
        else if (code == 5) url += '.';
        else url += char('a' + code - 6);
    }
    return {};
}

inline std::optional<WebRequest> DecodeWebRequest(const uint8_t* data, size_t size) {
    if (!data || !size) return {};
    BitReader reader(data, size);
    const auto version = reader.GetUIntV();
    const auto service = reader.GetUIntV();
    WebRequest request;
    request.command = reader.GetUIntV();
    const bool encrypted = reader.Get(1);
    if (version != 0 || service != 0) return {};
    if (encrypted) {
        reader.GetUIntV();
        reader.Align();
        if (reader.Get(32) != localSecurityMarker) return {};
        request.localSecurity = true;
    }

    request.responseLimit = (uint64_t(reader.GetUIntV()) + 1) * 1024;
    request.displayFlags = reader.GetUIntV();
    request.displayVersion = reader.GetUIntV();
    request.screenWidthCode = reader.GetUIntV();
    if (!reader.Get(1)) return {};

    auto url = DecodeUrl(reader);
    if (!url) return {};
    request.url = std::move(*url);
    if (request.localSecurity && request.url.compare(0, 8, "https://")) return {};
    if (reader.Get(1)) {
        while (reader.Valid()) {
            const auto tag = reader.Get(8);
            if (!tag) break;
            const auto length = tag >= 0x80 ? reader.Get(8) : 0;
            if (tag == 0x85 && length == 1)
                request.compression = reader.Get(8);
            else
                for (unsigned index = 0; index < length && reader.Valid(); ++index) reader.Get(8);
        }
    }
    reader.GetUIntV();
    reader.GetUIntV();
    const bool post = reader.Get(1);
    const auto formSize = reader.GetUIntV();
    reader.Align();
    const auto body = reader.ByteOffset();
    if (!reader.Valid() || formSize != size - body || (!post && formSize)) return {};
    if (post) request.form.emplace(data + body, data + size);
    return request;
}

inline std::vector<uint8_t> EncodeTextDocument(std::string_view title, std::string_view text) {
    BitWriter writer;
    auto writeText = [&writer](std::string_view value) {
        for (unsigned char byte : value) {
            if (byte >= 'a' && byte <= 'z') {
                writer.Put(byte - 'a' + 6, 5);
            } else if (byte == ' ') {
                writer.Put(5, 5);
            } else if (byte == '\n') {
                writer.Put(3, 5);
            } else if (byte) {
                writer.Put(2, 5);
                writer.Put(byte, 8);
            }
        }
        writer.Put(0, 5);
    };
    writeText(title);
    writeText(text);
    return writer.Take();
}

inline std::vector<uint8_t> EncodeWebReply(const std::vector<uint8_t>& body, std::string_view type,
                                           bool localSecurity = false, bool includeCompressionTag = false) {
    constexpr size_t maxHeaderSize = 48;
    if (body.size() > UINT32_MAX - maxHeaderSize || type.empty() || type.size() > 31) return {};
    auto makeHeader = [type, localSecurity, includeCompressionTag](uint32_t length) {
        BitWriter writer;
        writer.PutUIntV(length);
        writer.PutUIntV(0);
        if (localSecurity) {
            writer.Align();
            writer.Put(localSecurityMarker, 32);
        }
        writer.Put(0, 1);     // No redirect.
        writer.Put(1, 1);     // Extension tags follow.
        writer.Put(0x80, 8);  // Content type.
        writer.Put(type.size(), 8);
        writer.PutString(type);
        if (includeCompressionTag) {
            writer.Put(0x85, 8);
            writer.Put(1, 8);
            writer.Put(type == "application/cml" ? 0 : 1, 8);  // Bit-packed CML or raw bytes.
        }
        writer.Put(0, 8);
        return writer.Take();
    };
    // The length includes the header, and its field grows at UIntV boundaries.
    auto reply = makeHeader(body.size());
    auto length = body.size() + reply.size();
    reply = makeHeader(length);
    if (body.size() + reply.size() != length) reply = makeHeader(body.size() + reply.size());
    reply.insert(reply.end(), body.begin(), body.end());
    return reply;
}

}  // namespace frondRadio::palmNet

#endif
