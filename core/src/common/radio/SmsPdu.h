#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace frondRadio {

struct SmsText {
    std::string sender, text;
};

std::vector<uint8_t> MakeSmsText(std::string_view sender, std::string_view text);
std::optional<SmsText> ReadSmsText(const std::vector<uint8_t>& pdu);

struct SmsSubmit {
    std::string destination;
    std::vector<uint8_t> deliver;
};

std::optional<SmsSubmit> MakeSmsDeliver(std::string_view pdu, unsigned length,
                                       std::string_view sender);
std::vector<uint8_t> MakeSmsPush(std::string_view sender, const std::vector<uint8_t>& wsp);
std::string SmsHex(const std::vector<uint8_t>& bytes);

}
