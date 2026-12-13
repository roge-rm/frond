#include "PalmNetMailHost.h"
#include "PalmNetMultiMail.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <ctime>
#include <sstream>
#include <map>
#include <utility>

namespace frondRadio::palmNet {

namespace {

constexpr uint32_t palmEpoch = 2082844800u;
constexpr size_t maxReplyData = 48 * 1024;

std::string_view Strip(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto begin = text.find_first_not_of(whitespace);
    if (begin == std::string_view::npos) return {};
    return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}

std::string Lower(std::string_view source) {
    std::string result(source);
    for (auto& ch : result) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return result;
}

std::string ReadTransfer(std::string_view data, std::string_view codec) {
    std::string result;
    if (codec == "base64") {
        constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        unsigned accumulator = 0, bits = 0;
        for (const auto ch : data) {
            if (ch == '=') break;
            if (std::isspace(static_cast<unsigned char>(ch))) continue;
            const auto digit = alphabet.find(ch);
            if (digit == std::string_view::npos) return {};
            accumulator = (accumulator << 6) | unsigned(digit);
            bits += 6;
            if (bits >= 8) {
                bits -= 8;
                result += char(accumulator >> bits);
            }
        }
    } else if (codec == "quoted-printable") {
        constexpr std::string_view hex = "0123456789abcdef";
        for (size_t index = 0; index < data.size(); ++index) {
            const auto ch = data[index];
            if (ch == '=' && data.substr(index + 1, 2) == "\r\n") index += 2;
            else if (ch == '=' && data.substr(index + 1, 1) == "\n") ++index;
            else if (ch == '=' && data.size() - index > 2) {
                const auto low = hex.find(char(std::tolower(static_cast<unsigned char>(data[index + 2]))));
                const auto high = hex.find(char(std::tolower(static_cast<unsigned char>(data[index + 1]))));
                if (low == std::string_view::npos || high == std::string_view::npos) return {};
                result += char(high * 16 + low);
                index += 2;
            } else result += ch;
        }
    } else {
        result.assign(data);
    }
    return result;
}

std::string PalmText(std::string_view data, std::string_view charset) {
    if (charset.empty()) charset = "us-ascii";
    std::string result;
    for (size_t index = 0; index < data.size(); ++index) {
        const auto byte = uint8_t(data[index]);
        if (!byte || byte == '\r') continue;
        if (byte < 0x80 || charset == "windows-1252" || charset == "iso-8859-1") {
            result += char(byte);
            continue;
        }
        if (charset == "utf-8" && (byte == 0xc2 || byte == 0xc3) &&
            index + 1 < data.size() && (uint8_t(data[index + 1]) & 0xc0) == 0x80) {
            result += char(((byte & 0x1f) << 6) | (uint8_t(data[++index]) & 0x3f));
        } else if (charset != "utf-8" || (byte & 0xc0) != 0x80) {
            result += '?';
        }
    }
    return result;
}

struct MimePart {
    std::map<std::string, std::string> headers;
    std::string_view body;

    std::string_view Header(std::string_view name) const {
        const auto found = headers.find(std::string(name));
        return found == headers.end() ? std::string_view{} : std::string_view(found->second);
    }
};

MimePart ParsePart(std::string_view data) {
    MimePart part;
    std::string last;
    while (!data.empty()) {
        const auto end = data.find('\n');
        const auto raw = data.substr(0, end);
        const auto line = Strip(raw);
        data.remove_prefix(end == std::string_view::npos ? data.size() : end + 1);
        if (line.empty()) break;
        if ((raw.front() == ' ' || raw.front() == '\t') && !last.empty()) {
            part.headers[last] += " " + std::string(line);
        } else if (const auto colon = line.find(':'); colon != std::string_view::npos) {
            last = Lower(line.substr(0, colon));
            part.headers.try_emplace(last, Strip(line.substr(colon + 1)));
        }
    }
    part.body = data;
    return part;
}

std::string_view Parameter(std::string_view type, std::string_view name) {
    const auto lower = Lower(type);
    const auto found = lower.find(name);
    if (found == std::string::npos) return {};
    type.remove_prefix(found + name.size());
    if (!type.empty() && type.front() == '"') return type.substr(1, type.find('"', 1) - 1);
    return Strip(type.substr(0, type.find(';')));
}

std::string ReadMimeText(const MimePart& part, unsigned depth = 0) {
    const auto type = part.Header("content-type");
    const auto media = Lower(Strip(type.substr(0, type.find(';'))));
    if (media.empty() || media == "text/plain") {
        const auto decoded = ReadTransfer(part.body, Lower(part.Header("content-transfer-encoding")));
        return PalmText(decoded, Lower(Parameter(type, "charset=")));
    }
    if (media.compare(0, 10, "multipart/") != 0 || depth == 4) return {};
    const auto boundary = Parameter(type, "boundary=");
    if (boundary.empty() || boundary.size() > 70) return {};
    const auto marker = "--" + std::string(boundary);
    auto remaining = part.body;
    while (true) {
        const auto start = remaining.find(marker);
        if (start == std::string_view::npos) return {};
        remaining.remove_prefix(start + marker.size());
        if (remaining.substr(0, 2) == "--") return {};
        const auto header = remaining.find('\n');
        if (header == std::string_view::npos) return {};
        remaining.remove_prefix(header + 1);
        const auto end = remaining.find("\n" + marker);
        auto candidate = ReadMimeText(ParsePart(remaining.substr(0, end)), depth + 1);
        if (!candidate.empty() || end == std::string_view::npos) return candidate;
        remaining.remove_prefix(end + 1);
    }
}

std::string ReadHeader(std::string_view raw) {
    std::string value;
    while (!raw.empty()) {
        const auto start = raw.find("=?");
        if (start == std::string_view::npos) {
            value += PalmText(raw, "windows-1252");
            break;
        }
        value += PalmText(raw.substr(0, start), "windows-1252");
        raw.remove_prefix(start);
        const auto delimiter = raw.find('?', 2);
        if (delimiter == std::string_view::npos || delimiter + 3 > raw.size() || raw[delimiter + 2] != '?') {
            value += PalmText(raw, "windows-1252");
            break;
        }
        const auto end = raw.find("?=", delimiter + 3);
        if (end == std::string_view::npos) {
            value += PalmText(raw, "windows-1252");
            break;
        }
        const auto charset = Lower(raw.substr(2, delimiter - 2));
        const char mode = char(std::tolower(static_cast<unsigned char>(raw[delimiter + 1])));
        auto encoded = std::string(raw.substr(delimiter + 3, end - delimiter - 3));
        if (mode == 'q') std::replace(encoded.begin(), encoded.end(), '_', ' ');
        const auto text = ReadTransfer(encoded, mode == 'q' ? "quoted-printable" : mode == 'b' ? "base64" : "");
        value += PalmText(text, charset);
        raw.remove_prefix(end + 2);
    }
    return value;
}

MailItem Acknowledgement(uint32_t kind, uint32_t status) {
    MailItem item{};
    item.kind = MailItemKind::Acknowledgement;
    item.commandIndex = kind;
    item.messageId = status;
    return item;
}

MailReply Failure() {
    MailReply reply;
    reply.status = 1;
    reply.error = 0x1416;
    return reply;
}

uint32_t PalmDate(std::string_view value, int timezoneSteps) {
    const auto weekday = value.find(',');
    if (weekday != std::string_view::npos) value.remove_prefix(weekday + 1);
    std::istringstream fields{std::string(value)};
    int day, year, hour, minute, second = 0;
    std::string monthName, time, zone;
    constexpr std::array<std::string_view, 12> months{
        "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec"};
    constexpr std::array<int, 12> monthDays{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const auto leap = [](int y) { return y % 4 == 0 && (y % 100 != 0 || y % 400 == 0); };
    const int64_t localOffset = timezoneSteps * 12 * 60;
    const auto clamp = [localOffset](int64_t seconds) {
        return uint32_t(std::clamp<int64_t>(seconds + localOffset, 0, UINT32_MAX));
    };
    const auto fallback = clamp(std::time(nullptr) + int64_t(palmEpoch));
    if (!(fields >> day >> monthName >> year >> time >> zone) || year < 1904 || year > 2040 ||
        zone.size() != 5 || (zone[0] != '+' && zone[0] != '-') ||
        !std::all_of(zone.begin() + 1, zone.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return fallback;
    const auto found = std::find(months.begin(), months.end(), Lower(monthName));
    if (found == months.end()) return fallback;
    const size_t month = found - months.begin();
    if (day < 1 || day > monthDays[month] + (month == 1 && leap(year))) return fallback;
    std::istringstream clock(time);
    char separator;
    if (!(clock >> hour >> separator >> minute) || separator != ':' ||
        hour < 0 || hour >= 24 || minute < 0 || minute >= 60)
        return fallback;
    if (clock.peek() != std::char_traits<char>::eof() &&
        (!(clock >> separator >> second) || separator != ':' || second < 0 || second > 60))
        return fallback;
    const int offset = std::stoi(zone.substr(1, 2)) * 60 + std::stoi(zone.substr(3, 2));
    if (offset >= 24 * 60 || zone.substr(3) >= "60") return fallback;
    int64_t days = day - 1;
    for (int prior = 1904; prior < year; ++prior) days += 365 + leap(prior);
    for (size_t prior = 0; prior < month; ++prior) days += monthDays[prior] + (prior == 1 && leap(year));
    return clamp(days * 86400 + hour * 3600 + minute * 60 + second + (zone[0] == '-' ? offset : -offset) * 60);
}

}  // namespace

InternetMailMessage ReadMailMessage(std::string_view source, int timezoneSteps) {
    const auto mime = ParsePart(source);
    MailText text;
    text.from = ReadHeader(mime.Header("from"));
    text.to = ReadHeader(mime.Header("to"));
    text.cc = ReadHeader(mime.Header("cc"));
    text.subject = ReadHeader(mime.Header("subject"));
    text.replyTo = ReadHeader(mime.Header("reply-to"));
    text.body = ReadMimeText(mime);
    return {std::move(text), PalmDate(mime.Header("date"), timezoneSteps)};
}

std::vector<uint8_t> HandleMailRequest(std::string_view packet, const MailAccount& account,
                                       const MailConnectionFactory& connect) {
    if (packet.substr(0, multiMailRequestPrefix.size()) == multiMailRequestPrefix) {
        packet.remove_prefix(multiMailRequestPrefix.size());
        if (packet.empty() || packet.front() != '\0') return HandleMultiMailRequest(packet, account, connect);
        packet.remove_prefix(1);
        auto cursor = TakeMultiMailCursor(packet);
        if (!cursor) return {};
        const auto body = HandleMultiMailRequest(packet, account, connect, &*cursor);
        std::vector<uint8_t> reply;
        AppendMultiMailCursor(reply, *cursor);
        reply.insert(reply.end(), body.begin(), body.end());
        return reply;
    }
    const auto request = DecodeMailRequest(reinterpret_cast<const uint8_t*>(packet.data()), packet.size());
    if (!request || request->command != 2) return EncodeMailReply(Failure());
    MailJob job;
    job.checkInbox = request->accountType || request->accountId;
    if (request->accountType) {
        job.mailboxTag = uint16_t(request->accountType);
        job.afterUid = request->accountId;
    }
    job.messageLimit = 8;
    for (const auto& command : request->commands) {
        if (command.kind == MailCommandKind::Send) {
            auto text = DecodeMailText(command.data.data(), command.data.size());
            if (!text) return EncodeMailReply(Failure());
            job.send.push_back(std::move(*text));
        } else if (command.kind == MailCommandKind::Sync && command.fields[0] && command.fields[1]) {
            job.mailboxTag = uint16_t(command.fields[0]);
            job.fetch.push_back(command.fields[1]);
        } else {
            return EncodeMailReply(Failure());
        }
    }

    const auto result = RunMailJob(job, account, connect);
    MailReply reply;
    size_t sent = 0;
    for (const auto& command : request->commands) {
        if (command.kind == MailCommandKind::Send)
            reply.items.push_back(Acknowledgement(1, sent++ < result.sent ? 0 : 0x1416));
        else {
            const auto available = std::find_if(result.received.begin(), result.received.end(), [&](const MailDelivery& message) {
                return message.uid == command.fields[1];
            });
            if (available == result.received.end()) reply.items.push_back(Acknowledgement(2, 0x1416));
        }
    }

    if (result.imapError != MailHostError::None) reply.items.push_back(Acknowledgement(0, 0x1416));
    size_t bytes = 0;
    const auto tag = uint16_t(result.uidValidity ^ (result.uidValidity >> 16));
    for (const auto& delivery : result.received) {
        if (result.imapError != MailHostError::None) break;
        const auto message = ReadMailMessage(delivery.source, request->timezoneSteps);
        MailItem item{};
        const bool update = std::find(job.fetch.begin(), job.fetch.end(), delivery.uid) != job.fetch.end();
        item.kind = update ? MailItemKind::Update : MailItemKind::NewMessage;
        item.commandIndex = tag ? tag : 1;
        item.messageId = delivery.uid;
        item.date = message.palmDate;
        item.data = EncodeMailText(message.text);
        if (item.data.size() > maxReplyData - bytes) {
            reply.counts[1] = 1;
            break;
        }
        bytes += item.data.size();
        ++reply.counts[0];
        reply.items.push_back(std::move(item));
    }
    if (result.more) reply.counts[1] = 1;
    return EncodeMailReply(reply);
}

}  // namespace frondRadio::palmNet
