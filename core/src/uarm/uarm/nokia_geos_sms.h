#pragma once

#include "radio/SmsPdu.h"

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

namespace frond::nokiaGeos {

namespace sms {
constexpr size_t addressWidth = 22;
constexpr size_t textWidth = 160;
constexpr size_t submitBytes = 221;
constexpr size_t incomingBytes = 222;

// The stock VP translation for these characters matches the GSM default alphabet.
inline bool supportedText(std::string_view text) {
    return !text.empty() && text.size() <= textWidth &&
        std::all_of(text.begin(), text.end(), [](unsigned char c) {
            return (c >= 0x20 && c <= 0x7a && c != '$' && c != '@' &&
                    c != '[' && c != '\\' && c != ']' && c != '^' &&
                    c != '_' && c != '`') || c == '\n' || c == '\r';
        });
}

inline std::vector<uint8_t> submit(const uint8_t* fields, size_t size, bool e3g = false) {
    // Early E3G firmware omits the byte between DCS and the text length.
    if (size != submitBytes && !(e3g && size == submitBytes - 1)) return {};
    const size_t textStart = size - textWidth;
    const auto textLength = fields[textStart - 2];
    if (fields[0] != addressWidth || fields[23] != addressWidth || fields[46] != 7 ||
        fields[55] != 0x11 || fields[56] != 0 || fields[57] != 0 ||
        fields[textStart - 1] != textWidth || textLength > textWidth) return {};

    const auto* end = std::find(fields + 1, fields + 23, 0);
    const std::string_view recipient(reinterpret_cast<const char*>(fields + 1), end - fields - 1);
    const std::string_view text(reinterpret_cast<const char*>(fields + textStart), textLength);
    if (!supportedText(text)) return {};

    auto pdu = frondRadio::MakeSmsText(recipient, text);
    if (pdu.empty()) return {};
    const size_t timestamp = 6 + (pdu[2] + 1) / 2;
    pdu.erase(pdu.begin() + timestamp, pdu.begin() + timestamp + 7);
    pdu[1] = 1;
    pdu.insert(pdu.begin() + 2, 0);
    return pdu;
}

inline bool delivery(const std::vector<uint8_t>& pdu, std::array<uint8_t, incomingBytes>& fields) {
    if (pdu.size() < 14 || pdu[0] || pdu[1] != 4 || !pdu[2] || pdu[2] > 15) return false;
    const size_t offset = 4 + (pdu[2] + 1) / 2;
    if (offset + 10 > pdu.size() || pdu[offset] || pdu[offset + 1]) return false;
    const auto message = frondRadio::ReadSmsText(pdu);
    if (!message || !supportedText(message->text)) return false;

    fields.fill(0);
    fields[4] = addressWidth;
    fields[27] = addressWidth;
    fields[52] = 7;
    fields[60] = uint8_t(message->text.size());
    fields[61] = textWidth;
    std::copy(message->sender.begin(), message->sender.end(), fields.begin() + 5);
    std::copy_n(pdu.begin() + offset + 2, 7, fields.begin() + 53);
    std::copy(message->text.begin(), message->text.end(), fields.begin() + 62);
    return true;
}
}
}
