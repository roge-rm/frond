#include "PalmNetMultiMail.h"

#include <algorithm>
#include <charconv>
#include <optional>
#include <utility>

namespace frondRadio::palmNet {
namespace {

constexpr char transactionSeparator = 1;
constexpr char actionSeparator = 2;
constexpr char messageSeparator = 3;
constexpr char partSeparator = 4;
constexpr size_t maxFormSize = 64 * 1024;
constexpr size_t maxActions = 8;
constexpr size_t maxMessages = 8;
constexpr size_t maxTextBytes = 12 * 1024;
constexpr size_t maxReplyBytes = 48 * 1024;
constexpr std::string_view gateway = "mailgateway.glb.palm.net:81";

struct Action {
    char kind;
    std::vector<std::string> fields;
};

int HexDigit(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

std::optional<std::string> Unescape(std::string_view text) {
    std::string decoded;
    decoded.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        switch (text[i]) {
            case '+': decoded.push_back(' '); break;
            case '%': {
                if (text.size() - i < 3) return {};
                const int high = HexDigit(text[i + 1]);
                const int low = HexDigit(text[i + 2]);
                if (high < 0 || low < 0 || (!high && !low)) return {};
                decoded.push_back(char((high << 4) | low));
                i += 2;
                break;
            }
            case '\0': return {};
            default: decoded.push_back(text[i]); break;
        }
    }
    return decoded;
}

bool Number(std::string_view text, uint32_t& number) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto converted = std::from_chars(text.data(), end, number);
    return converted.ec == std::errc{} && converted.ptr == end;
}

std::string_view TakeField(std::string_view& rest, char separator) {
    const size_t end = rest.find(separator);
    const auto field = rest.substr(0, end);
    rest.remove_prefix(end == std::string_view::npos ? rest.size() : end + 1);
    return field;
}

std::vector<std::string> Fields(std::string_view rest, char separator) {
    std::vector<std::string> fields;
    while (!rest.empty()) fields.emplace_back(TakeField(rest, separator));
    return fields;
}

std::optional<std::vector<Action>> Parse(std::string_view form) {
    if (form.size() > maxFormSize) return {};
    bool metadata = false;
    std::vector<Action> actions;
    while (!form.empty()) {
        auto pair = TakeField(form, '&');
        if (pair.find('=') == std::string_view::npos) return {};
        const auto name = TakeField(pair, '=');
        auto body = Unescape(pair);
        if (!body) return {};
        if (name == "m" && !metadata) {
            if (body->empty()) return {};
            metadata = true;
            continue;
        }
        if (name.size() < 2 || actions.size() == maxActions) return {};
        uint32_t index = 0;
        if (!Number(name.substr(0, name.size() - 1), index) || index != actions.size() + 1) return {};
        actions.push_back({name.back(), Fields(*body, actionSeparator)});
    }
    if (!metadata || actions.empty()) return {};
    return actions;
}

void AppendField(std::string& out, std::string_view value, char separator) {
    for (char character : value)
        out.push_back(static_cast<unsigned char>(character) <= partSeparator ? ' ' : character);
    out.push_back(separator);
}

void AppendNumber(std::string& out, uint32_t number, char separator) {
    out += std::to_string(number);
    out.push_back(separator);
}

std::optional<MailText> OutgoingText(const Action& action) {
    if (action.fields.size() != 6) return {};
    auto bodyFields = Fields(action.fields.back(), partSeparator);
    if (bodyFields.size() < 7 || bodyFields.front() != "2") return {};
    uint32_t total = 0;
    uint32_t retrieved = 0;
    uint32_t start = 0;
    if (!Number(bodyFields[1], total) || !Number(bodyFields[2], retrieved) ||
        !Number(bodyFields[3], start) || start || (total && total != retrieved) ||
        retrieved != bodyFields[6].size())
        return {};
    MailText message;
    message.replyTo = action.fields[0];
    message.to = action.fields[1];
    message.cc = action.fields[2];
    message.bcc = action.fields[3];
    message.subject = action.fields[4];
    message.body = std::move(bodyFields[6]);
    return message;
}

bool MessageId(std::string_view value, uint32_t& validity, uint32_t& uid) {
    if (value.find('.') == std::string_view::npos) return false;
    const auto generation = TakeField(value, '.');
    return Number(generation, validity) && validity && Number(value, uid) && uid;
}

uint64_t MailboxIdentity(const MailEndpoint& endpoint) {
    uint64_t hash = 14695981039346656037ull;
    for (const std::string_view field : {std::string_view(endpoint.hostname), std::string_view(endpoint.username)}) {
        for (const uint8_t byte : field) hash = (hash ^ byte) * 1099511628211ull;
        hash = (hash ^ 0xff) * 1099511628211ull;
    }
    hash = (hash ^ endpoint.port) * 1099511628211ull;
    return hash ? hash : 1;
}

bool UsesDefaultStart(const Action& action) {
    return action.kind == 'n' && (action.fields.size() < 3 || action.fields[2].empty());
}

std::optional<MailJob> MakeJob(const Action& action) {
    MailJob job;
    switch (action.kind) {
        case 'n': {
            uint32_t requested = 0;
            if (action.fields.empty() || !Number(action.fields.front(), requested)) return {};
            job.checkInbox = true;
            job.newestFirst = true;
            job.messageLimit = std::min<size_t>(requested, maxMessages);
            break;
        }
        case 's': {
            auto message = OutgoingText(action);
            if (!message) return {};
            job.send.push_back(std::move(*message));
            break;
        }
        case 'c': {
            uint32_t uid = 0;
            uint32_t offset = 0;
            uint32_t length = 0;
            if (action.fields.size() != 4 || action.fields[0].empty() || (action.fields[0].front() != '1' && action.fields[0].front() != '2') ||
                !MessageId(std::string_view(action.fields[0]).substr(1), job.fetchUidValidity, uid) ||
                !Number(action.fields[1], offset) || !Number(action.fields[2], length) ||
                action.fields[3] != "1")
                return {};
            job.fetch.push_back(uid);
            break;
        }
        default: return {};
    }
    return job;
}

void AppendFetchedMessage(std::string& out, const MailDelivery& delivery, uint32_t uidValidity) {
    const auto message = ReadMailMessage(delivery.source);
    const auto& text = message.text;
    AppendNumber(out, delivery.uid, messageSeparator);
    AppendField(out, std::to_string(uidValidity) + "." + std::to_string(delivery.uid), messageSeparator);
    AppendField(out, "0", messageSeparator);
    AppendField(out, text.from, messageSeparator);
    AppendField(out, text.replyTo, messageSeparator);
    AppendField(out, text.to, messageSeparator);
    AppendField(out, text.cc, messageSeparator);
    AppendNumber(out, message.palmDate, messageSeparator);
    AppendField(out, text.subject, messageSeparator);

    const auto body = std::string_view(text.body).substr(0, maxTextBytes);
    AppendField(out, "2", partSeparator);  // PlainTextMessagePart.
    AppendNumber(out, text.body.size(), partSeparator);
    AppendNumber(out, body.size(), partSeparator);
    AppendNumber(out, 0, partSeparator);  // Offset within the text part.
    AppendNumber(out, 1, partSeparator);  // Part number.
    AppendField(out, {}, partSeparator);  // No attachment name.
    AppendField(out, body, partSeparator);
    AppendNumber(out, body.size() < text.body.size(), partSeparator);
    out.push_back(messageSeparator);
    out.push_back(actionSeparator);
}

}  // namespace

std::vector<uint8_t> EncodeMultiMailError() { return {'1', '0', '0', '5', transactionSeparator}; }

bool MultiMailGatewayUrl(std::string_view url) {
    const auto scheme = url.find("://");
    if (scheme == std::string_view::npos) return false;
    if (url.substr(0, scheme) != "http" && url.substr(0, scheme) != "https") return false;
    url.remove_prefix(scheme + 3);
    if (url.substr(0, gateway.size()) != gateway) return false;
    url.remove_prefix(gateway.size());
    return url.empty() || url == "/" || url.front() == '?' || url.substr(0, 2) == "/?";
}

std::vector<uint8_t> HandleMultiMailRequest(std::string_view form, const MailAccount& account,
                                            const MailConnectionFactory& connect, MultiMailCursor* cursor) {
    const auto actions = Parse(form);
    if (!actions) return EncodeMultiMailError();

    std::vector<MailJob> jobs;
    for (const auto& action : *actions) {
        auto job = MakeJob(action);
        if (!job) return EncodeMultiMailError();
        jobs.push_back(std::move(*job));
    }

    const auto mailbox = MailboxIdentity(account.imap);
    std::string reply = {'0', transactionSeparator};
    for (size_t i = 0; i < actions->size(); ++i) {
        const auto& action = (*actions)[i];
        auto& job = jobs[i];
        const bool useCursor = cursor && UsesDefaultStart(action);
        if (useCursor && cursor->account == mailbox) {
            job.afterUidValidity = cursor->validity;
            job.afterUid = cursor->uid;
        }
        const auto result = RunMailJob(job, account, connect);
        std::string actionReply;
        switch (action.kind) {
            case 'n': {
                if (result.imapError != MailHostError::None) {
                    AppendNumber(actionReply, 1, actionSeparator);
                    break;
                }
                std::string messages;
                uint32_t count = 0;
                MultiMailCursor delivered{mailbox, result.uidValidity,
                                          job.afterUidValidity == result.uidValidity ? job.afterUid : 0};
                for (const auto& delivery : result.received) {
                    std::string record;
                    AppendFetchedMessage(record, delivery, result.uidValidity);
                    if (reply.size() + messages.size() + record.size() > maxReplyBytes) break;
                    messages += record;
                    ++count;
                    delivered.uid = std::max(delivered.uid, delivery.uid);
                }
                if (useCursor && delivered.Valid()) *cursor = delivered;
                AppendNumber(actionReply, 0, actionSeparator);  // Status.
                // The built-in Palm.com account reads the ID from a PalmMessage.
                AppendNumber(actionReply, 2, actionSeparator);
                AppendNumber(actionReply, count, actionSeparator);
                actionReply += messages;
                break;
            }
            case 's':
                AppendNumber(actionReply, result.sent == 1 ? 0 : 1, actionSeparator);
                break;
            case 'c': {
                if (result.imapError != MailHostError::None || result.received.empty()) {
                    AppendNumber(actionReply, 1, actionSeparator);
                    break;
                }
                const auto message = ReadMailMessage(result.received.front().source);
                const std::string_view text = message.text.body;
                uint32_t offset = 0;
                uint32_t length = 0;
                Number(action.fields[1], offset);
                Number(action.fields[2], length);
                const auto remaining = text.substr(std::min<size_t>(offset, text.size()));
                const auto portion = remaining.substr(0, std::min<size_t>(length, maxTextBytes));
                AppendNumber(actionReply, 0, actionSeparator);
                AppendField(actionReply, portion, actionSeparator);
                AppendNumber(actionReply, portion.size() < remaining.size(), actionSeparator);
                break;
            }
        }
        AppendNumber(reply, actionReply.size(), transactionSeparator);
        reply += actionReply;
        reply.push_back(transactionSeparator);
    }
    return {reply.begin(), reply.end()};
}

}  // namespace frondRadio::palmNet
