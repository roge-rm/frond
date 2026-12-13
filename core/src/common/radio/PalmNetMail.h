#ifndef FROND_PALM_NET_MAIL_H
#define FROND_PALM_NET_MAIL_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace frondRadio::palmNet {

enum class MailCommandKind : uint8_t { Send = 1, Sync = 2, Update = 3 };

struct MailCommand {
    MailCommandKind kind;
    std::vector<uint32_t> fields;
    std::vector<uint8_t> data;
};

struct MailExtension {
    uint8_t tag;
    std::vector<uint8_t> data;
};

struct MailRequest {
    uint32_t command;
    std::array<uint32_t, 3> clientFields;
    int timezoneSteps;
    uint32_t accountType;
    uint32_t accountId;
    uint32_t accountToken = 0;
    std::vector<uint8_t> accountData;
    std::vector<MailCommand> commands;
    std::vector<MailExtension> extensions;
};

enum class MailItemKind : uint8_t { NewMessage = 1, Update = 2, Acknowledgement = 3 };

struct MailItem {
    MailItemKind kind;
    uint32_t commandIndex = 0;
    uint32_t messageId = 0;
    uint32_t flags = 0;
    uint32_t result = 0;
    uint32_t date = 0;
    uint32_t originalLength = 0;
    uint32_t format = 0;
    std::vector<uint8_t> data;
};

struct MailReply {
    uint32_t status = 0;
    uint32_t error = 0;
    uint8_t flags = 0;
    std::array<uint32_t, 3> counts{};
    std::vector<MailItem> items;
};

struct MailText {
    std::string from;
    std::string to;
    std::string cc;
    std::string bcc;
    std::string replyTo;
    std::string subject;
    std::string body;
};

std::optional<MailText> DecodeMailText(const uint8_t* data, size_t size);
std::vector<uint8_t> EncodeMailText(const MailText& message);

std::optional<MailRequest> DecodeMailRequest(const uint8_t* data, size_t size);
std::vector<uint8_t> EncodeMailReply(const MailReply& reply);

}  // namespace frondRadio::palmNet

#endif
