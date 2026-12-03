#include "SmsPdu.h"

#include <algorithm>
#include <charconv>
#include <utility>

namespace frondRadio {
namespace {

constexpr size_t maxPdu = 176;

std::vector<uint8_t> Decode(std::string_view text) {
    if (text.size() > maxPdu * 2 || text.size() % 2) return {};
    std::vector<uint8_t> bytes;
    bytes.reserve(text.size() / 2);
    for (size_t i = 0; i < text.size(); i += 2) {
        unsigned byte = 0;
        const auto end = text.data() + i + 2;
        const auto result = std::from_chars(text.data() + i, end, byte, 16);
        if (result.ec != std::errc{} || result.ptr != end) return {};
        bytes.push_back(static_cast<uint8_t>(byte));
    }
    return bytes;
}

std::string Address(const uint8_t* bcd, unsigned digits, uint8_t toa) {
    std::string number;
    if ((toa & 0x70) == 0x10) number += '+';
    for (unsigned i = 0; i < digits; ++i) {
        const unsigned digit = (bcd[i / 2] >> ((i & 1) * 4)) & 15;
        if (digit > 9) return {};
        number += static_cast<char>('0' + digit);
    }
    return number;
}

void EncodeAddress(std::vector<uint8_t>& pdu, std::string_view sender) {
    const bool international = !sender.empty() && sender.front() == '+';
    if (international) sender.remove_prefix(1);
    pdu.push_back(static_cast<uint8_t>(sender.size()));
    pdu.push_back(international ? 0x91 : 0x81);
    for (size_t i = 0; i < sender.size(); i += 2) {
        const unsigned next = i + 1 < sender.size() ? sender[i + 1] - '0' : 15;
        pdu.push_back(static_cast<uint8_t>((next << 4) | (sender[i] - '0')));
    }
}

}

std::optional<SmsSubmit> MakeSmsDeliver(std::string_view hex, unsigned length, std::string_view sender) {
    const auto pdu = Decode(hex);
    if (pdu.empty()) return {};
    const size_t tpdu = 1 + pdu[0];
    if (pdu.size() < tpdu + 7 || pdu.size() - tpdu != length || (pdu[tpdu] & 3) != 1) return {};
    const unsigned digits = pdu[tpdu + 2];
    const auto toa = pdu[tpdu + 3];
    if (!digits || digits > 20 || (toa & 0x70) == 0x50) return {};
    const size_t pid = tpdu + 4 + (digits + 1) / 2;
    const unsigned format = (pdu[tpdu] >> 3) & 3;
    const size_t data = pid + 2 + (format == 0 ? 0 : format == 2 ? 1 : 7);
    if (data >= pdu.size()) return {};
    auto destination = Address(pdu.data() + tpdu + 4, digits, toa);
    if (destination.empty()) return {};

    // The service centre delivers the same user data, including any concatenation header.
    std::vector<uint8_t> deliver{0, static_cast<uint8_t>(0x04 | (pdu[tpdu] & 0x40))};
    EncodeAddress(deliver, sender);
    deliver.insert(deliver.end(), pdu.begin() + pid, pdu.begin() + pid + 2);
    // The local test operator uses a fixed timestamp for repeatable input.
    constexpr uint8_t timestamp[] = {0x50, 0x10, 0x10, 0, 0, 0, 0};
    deliver.insert(deliver.end(), std::begin(timestamp), std::end(timestamp));
    deliver.insert(deliver.end(), pdu.begin() + data, pdu.end());
    return SmsSubmit{std::move(destination), std::move(deliver)};
}

std::vector<uint8_t> MakeSmsPush(std::string_view sender, const std::vector<uint8_t>& wsp) {
    constexpr uint8_t ports[] = {6, 5, 4, 0x0b, 0x84, 0x23, 0xf0};
    if (sender.empty() || wsp.empty() || wsp.size() + sizeof(ports) > 140) return {};
    const auto digits = sender.front() == '+' ? sender.substr(1) : sender;
    if (digits.empty() || digits.size() > 20 || digits.find_first_not_of("0123456789") != digits.npos) return {};
    std::vector<uint8_t> deliver{0, 0x44};
    EncodeAddress(deliver, sender);
    constexpr uint8_t fields[] = {0, 4, 0x50, 0x10, 0x10, 0, 0, 0, 0};
    deliver.insert(deliver.end(), std::begin(fields), std::end(fields));
    deliver.push_back(static_cast<uint8_t>(sizeof(ports) + wsp.size()));
    deliver.insert(deliver.end(), std::begin(ports), std::end(ports));
    deliver.insert(deliver.end(), wsp.begin(), wsp.end());
    return deliver;
}

std::string SmsHex(const std::vector<uint8_t>& bytes) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        result += hex[byte >> 4];
        result += hex[byte & 15];
    }
    return result;
}


namespace {
constexpr char32_t alphabet[] =
    U"@£$¥èéùìòÇ\nØø\rÅåΔ_ΦΓΛΩΠΨΣΘΞ\033ÆæßÉ !\"#¤%&'()*+,-./0123456789:;<=>?"
    U"¡ABCDEFGHIJKLMNOPQRSTUVWXYZÄÖÑÜ§¿abcdefghijklmnopqrstuvwxyzäöñüà";
constexpr std::pair<char32_t, uint8_t> extended[] = {
    {U'\f', 10}, {U'^', 20}, {U'{', 40}, {U'}', 41}, {U'\\', 47}, {U'[', 60},
    {U'~', 61}, {U']', 62}, {U'|', 64}, {U'€', 101},
};

void AppendUtf8(std::string& text, uint32_t ch) {
    if (ch < 0x80) {
        text.push_back(static_cast<char>(ch));
    } else if (ch < 0x800) {
        text.push_back(static_cast<char>(0xc0 | ch >> 6));
        text.push_back(static_cast<char>(0x80 | (ch & 63)));
    } else {
        text.push_back(static_cast<char>(0xe0 | ch >> 12));
        text.push_back(static_cast<char>(0x80 | (ch >> 6 & 63)));
        text.push_back(static_cast<char>(0x80 | (ch & 63)));
    }
}

std::optional<std::u32string> ReadText(std::string_view utf8) {
    std::u32string result;
    for (size_t i = 0; i < utf8.size();) {
        const auto first = static_cast<uint8_t>(utf8[i++]);
        unsigned count = first < 0x80 ? 0 : first < 0xe0 ? 1 : 2;
        if ((first >= 0x80 && first < 0xc2) || first >= 0xf0 || count > utf8.size() - i)
            return {};
        uint32_t ch = first & (count == 0 ? 127 : count == 1 ? 31 : 15);
        for (unsigned byte = 0; byte < count; ++byte) {
            const auto next = static_cast<uint8_t>(utf8[i++]);
            if ((next & 0xc0) != 0x80) return {};
            ch = ch << 6 | (next & 63);
        }
        if (!ch || (count == 2 && ch < 0x800) || (ch >= 0xd800 && ch <= 0xdfff)) return {};
        result.push_back(ch);
    }
    return result;
}
}

std::vector<uint8_t> MakeSmsText(std::string_view sender, std::string_view text) {
    if (text.empty() || text.size() > 480) return {};
    const auto chars = ReadText(text);
    if (!chars) return {};
    const auto digits = !sender.empty() && sender.front() == '+' ? sender.substr(1) : sender;
    if (digits.empty() || digits.size() > 15 || digits.find_first_not_of("0123456789") != digits.npos) return {};
    std::vector<uint8_t> septets;
    bool gsm = true;
    for (auto ch : *chars) {
        const auto direct = std::find(std::begin(alphabet), std::end(alphabet), ch);
        const auto other = std::find_if(std::begin(extended), std::end(extended),
            [ch](const auto& pair) { return pair.first == ch; });
        if (direct != std::end(alphabet) && ch != 27) {
            septets.push_back(static_cast<uint8_t>(direct - std::begin(alphabet)));
        } else if (other != std::end(extended)) {
            septets.insert(septets.end(), {27, other->second});
        } else {
            gsm = false;
            break;
        }
    }
    if ((gsm && septets.size() > 160) || (!gsm && chars->size() > 70)) return {};
    std::vector<uint8_t> pdu{0, 4};
    EncodeAddress(pdu, sender);
    pdu.insert(pdu.end(), {0, static_cast<uint8_t>(gsm ? 0 : 8), 0x50, 0x10, 0x10, 0, 0, 0, 0});
    if (gsm) {
        const auto start = pdu.size() + 1;
        pdu.push_back(static_cast<uint8_t>(septets.size()));
        pdu.resize(start + (7 * septets.size() + 7) / 8);
        for (size_t i = 0; i < septets.size(); ++i) {
            const auto byte = start + i * 7 / 8;
            const unsigned shift = i * 7 % 8;
            pdu[byte] |= static_cast<uint8_t>(septets[i] << shift);
            if (shift > 1) pdu[byte + 1] |= static_cast<uint8_t>(septets[i] >> (8 - shift));
        }
    } else {
        pdu.push_back(static_cast<uint8_t>(chars->size() * 2));
        for (auto ch : *chars) {
            pdu.push_back(static_cast<uint8_t>(ch >> 8));
            pdu.push_back(static_cast<uint8_t>(ch));
        }
    }
    return pdu;
}

std::optional<SmsText> ReadSmsText(const std::vector<uint8_t>& pdu) {
    if (pdu.size() < 14 || pdu[0] || (pdu[1] & 3) || !pdu[2] || pdu[2] > 15) return {};
    const size_t fields = 4 + (pdu[2] + 1) / 2;
    if (fields + 10 > pdu.size()) return {};
    auto sender = Address(pdu.data() + 4, pdu[2], pdu[3]);
    if (sender.empty()) return {};
    const auto coding = pdu[fields + 1] & 12;
    const unsigned units = pdu[fields + 9];
    const auto start = fields + 10;
    if (coding == 4 || coding == 12) return SmsText{std::move(sender), {}};
    size_t header = 0;
    if (pdu[1] & 0x40) {
        if (start == pdu.size()) return {};
        header = 1 + pdu[start];
        if (header > pdu.size() - start) return {};
    }
    std::string text;
    if (coding == 8) {
        if (units > pdu.size() - start || units < header || (units - header) % 2) return {};
        for (auto i = start + header; i < start + units; i += 2) {
            const unsigned ch = unsigned(pdu[i]) << 8 | pdu[i + 1];
            if (ch) AppendUtf8(text, ch >= 0xd800 && ch <= 0xdfff ? 0xfffd : ch);
        }
    } else {
        if ((7 * units + 7) / 8 > pdu.size() - start) return {};
        bool escape = false;
        for (size_t i = (8 * header + 6) / 7; i < units; ++i) {
            const auto byte = start + i * 7 / 8;
            const auto shift = i * 7 % 8;
            const unsigned septet = ((pdu[byte] >> shift) |
                (shift > 1 ? static_cast<unsigned>(pdu[byte + 1]) << (8 - shift) : 0)) & 127;
            if (escape) {
                const auto other = std::find_if(std::begin(extended), std::end(extended),
                    [septet](const auto& pair) { return pair.second == septet; });
                AppendUtf8(text, other == std::end(extended) ? U' ' : other->first);
                escape = false;
            } else if (septet == 27) {
                escape = true;
            } else {
                AppendUtf8(text, alphabet[septet]);
            }
        }
    }
    return SmsText{std::move(sender), std::move(text)};
}

}
