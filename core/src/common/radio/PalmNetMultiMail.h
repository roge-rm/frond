#ifndef FROND_PALM_NET_MULTI_MAIL_H
#define FROND_PALM_NET_MULTI_MAIL_H

#include <optional>

#include "PalmNetMailHost.h"

namespace frondRadio::palmNet {

inline constexpr std::string_view multiMailRequestPrefix = "MultiMail\n";
inline constexpr size_t multiMailCursorSize = 16;

struct MultiMailCursor {
    uint64_t account = 0;
    uint32_t validity = 0;
    uint32_t uid = 0;

    bool Valid() const { return (account && validity) || (!account && !validity && !uid); }
};

inline void AppendMultiMailCursor(std::vector<uint8_t>& bytes, const MultiMailCursor& cursor) {
    const auto append = [&bytes](uint64_t value) {
        for (int shift = 56; shift >= 0; shift -= 8) bytes.push_back(uint8_t(value >> shift));
    };
    append(cursor.account);
    append((uint64_t(cursor.validity) << 32) | cursor.uid);
}

inline std::optional<MultiMailCursor> TakeMultiMailCursor(std::string_view& bytes) {
    if (bytes.size() < multiMailCursorSize) return {};
    uint64_t account = 0;
    uint64_t message = 0;
    for (size_t i = 0; i < 8; ++i) {
        account = (account << 8) | uint8_t(bytes[i]);
        message = (message << 8) | uint8_t(bytes[8 + i]);
    }
    bytes.remove_prefix(multiMailCursorSize);
    const MultiMailCursor cursor{account, uint32_t(message >> 32), uint32_t(message)};
    return cursor.Valid() ? std::optional<MultiMailCursor>{cursor} : std::nullopt;
}

std::vector<uint8_t> EncodeMultiMailError();
bool MultiMailGatewayUrl(std::string_view url);
std::vector<uint8_t> HandleMultiMailRequest(std::string_view form, const MailAccount& account,
                                            const MailConnectionFactory& connect, MultiMailCursor* cursor = nullptr);

}  // namespace frondRadio::palmNet

#endif
