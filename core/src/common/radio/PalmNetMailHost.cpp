#include "PalmNetMailHost.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cctype>
#include <optional>

namespace frondRadio::palmNet {

namespace {

constexpr size_t maxLine = 64 * 1024;
constexpr size_t maxMessage = 16 * 1024;
constexpr size_t maxMessages = 12;

uint16_t MailboxTag(uint32_t validity) {
    const auto tag = uint16_t(validity ^ (validity >> 16));
    return tag ? tag : 1;
}

bool SafeLine(std::string_view value) {
    return std::none_of(value.begin(), value.end(), [](char byte) {
        return byte == '\r' || byte == '\n' || byte == 0;
    });
}

bool Configured(const MailEndpoint& endpoint) {
    return !endpoint.hostname.empty() && endpoint.port && !endpoint.username.empty() &&
           !endpoint.password.empty() && SafeLine(endpoint.hostname) && SafeLine(endpoint.username) &&
           SafeLine(endpoint.password);
}

std::string_view Trim(std::string_view text) {
    const auto start = text.find_first_not_of(" \t");
    if (start == std::string_view::npos) return {};
    return text.substr(start, text.find_last_not_of(" \t") - start + 1);
}

bool Address(std::string_view address) {
    const auto at = address.find('@');
    return at && at != std::string_view::npos && at + 1 < address.size() &&
           address.find('@', at + 1) == std::string_view::npos &&
           std::none_of(address.begin(), address.end(), [](unsigned char byte) {
               return byte < 33 || byte > 126 || std::string_view("<>,:;()\\\"").find(byte) != std::string_view::npos;
           });
}

std::optional<std::vector<std::string>> Recipients(const MailText& message) {
    std::vector<std::string> result;
    for (const std::string_view list : {message.to, message.cc, message.bcc}) {
        auto rest = list;
        while (!rest.empty()) {
            const auto comma = rest.find_first_of(",;");
            auto address = Trim(rest.substr(0, comma));
            if (!Address(address) || result.size() == 32) return {};
            result.emplace_back(address);
            if (comma == std::string_view::npos) break;
            rest.remove_prefix(comma + 1);
        }
    }
    if (result.empty()) return {};
    return result;
}

std::string Base64(std::string_view bytes) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string result;
    for (size_t offset = 0; offset < bytes.size(); offset += 3) {
        const unsigned first = uint8_t(bytes[offset]);
        const unsigned second = offset + 1 < bytes.size() ? uint8_t(bytes[offset + 1]) : 0;
        const unsigned third = offset + 2 < bytes.size() ? uint8_t(bytes[offset + 2]) : 0;
        result += alphabet[first >> 2];
        result += alphabet[(first & 3) << 4 | second >> 4];
        result += offset + 1 < bytes.size() ? alphabet[(second & 15) << 2 | third >> 6] : '=';
        result += offset + 2 < bytes.size() ? alphabet[third & 63] : '=';
    }
    return result;
}

std::string Quote(std::string_view text) {
    std::string value{"\""};
    for (const auto byte : text) {
        if (byte == '\\' || byte == '"') value += '\\';
        value += byte;
    }
    return value + '"';
}

class Stream {
   public:
    explicit Stream(std::unique_ptr<MailConnection> transport) : transport(std::move(transport)) {}

    bool Open(const MailEndpoint& endpoint) {
        return transport && transport->Connect(endpoint.hostname, endpoint.port) &&
               (endpoint.startTls || Tls(endpoint));
    }
    bool Tls(const MailEndpoint& endpoint) {
        return buffer.empty() && transport->StartTls(endpoint.hostname);
    }
    bool Put(std::string_view data) { return transport->Write(data); }
    bool Command(std::string line) { return Put(line + "\r\n"); }
    bool Line(std::string& line) {
        for (;;) {
            const auto end = buffer.find("\r\n");
            if (end != std::string::npos) {
                line.assign(buffer, 0, end);
                buffer.erase(0, end + 2);
                return true;
            }
            if (buffer.size() >= maxLine || !Read()) return false;
        }
    }
    bool Blob(size_t size, std::string* output) {
        if (size > maxMessage) return false;
        while (buffer.size() < size)
            if (!Read()) return false;
        if (output) output->assign(buffer, 0, size);
        buffer.erase(0, size);
        return true;
    }

   private:
    bool Read() {
        std::array<char, 4096> bytes{};
        const auto count = transport->Read(bytes.data(), bytes.size());
        if (!count || count > bytes.size()) return false;
        buffer.append(bytes.data(), count);
        return true;
    }

    std::unique_ptr<MailConnection> transport;
    std::string buffer;
};

bool SmtpReply(Stream& stream, unsigned code) {
    std::string line;
    const auto prefix = std::to_string(code);
    for (size_t lineCount = 0; lineCount < 64 && stream.Line(line); ++lineCount) {
        if (line.compare(0, 3, prefix) || line.size() < 3) return false;
        if (line.size() == 3 || line[3] == ' ') return true;
        if (line[3] != '-') return false;
    }
    return false;
}

bool SmtpCommand(Stream& stream, std::string command, unsigned code) {
    return stream.Command(std::move(command)) && SmtpReply(stream, code);
}

bool SendData(Stream& stream, const MailText& message, const std::string& sender) {
    const auto recipients = Recipients(message);
    if (!recipients || !SafeLine(message.subject) || message.subject.size() > 512 ||
        (!message.replyTo.empty() && !Address(message.replyTo)) || message.body.size() > maxMessage)
        return false;
    if (!SmtpCommand(stream, "MAIL FROM:<" + sender + ">", 250)) return false;
    for (const auto& recipient : *recipients)
        if (!SmtpCommand(stream, "RCPT TO:<" + recipient + ">", 250)) return false;
    if (!SmtpCommand(stream, "DATA", 354)) return false;

    const auto headerAddresses = [](std::string addresses) {
        std::replace(addresses.begin(), addresses.end(), ';', ',');
        return addresses;
    };
    std::string data = "From: " + sender + "\r\nTo: " + headerAddresses(message.to) + "\r\n";
    if (!message.cc.empty()) data += "Cc: " + headerAddresses(message.cc) + "\r\n";
    if (!message.replyTo.empty()) data += "Reply-To: " + message.replyTo + "\r\n";
    data += "Subject: =?Windows-1252?B?" + Base64(message.subject) + "?=\r\n"
            "MIME-Version: 1.0\r\nContent-Type: text/plain; charset=Windows-1252\r\n"
            "Content-Transfer-Encoding: base64\r\n\r\n";
    const auto body = Base64(message.body);
    for (size_t offset = 0; offset < body.size(); offset += 76) data += body.substr(offset, 76) + "\r\n";
    return stream.Put(data + ".\r\n") && SmtpReply(stream, 250);
}

MailHostError Send(const MailJob& job, const MailAccount& account, Stream& stream, MailJobResult& result) {
    const auto& endpoint = account.smtp;
    if (!Configured(endpoint) || !Address(account.sender)) return MailHostError::Settings;
    if (!stream.Open(endpoint)) return MailHostError::Connection;
    if (!SmtpReply(stream, 220) || !SmtpCommand(stream, "EHLO frond.local", 250))
        return MailHostError::Protocol;
    if (endpoint.startTls &&
        (!SmtpCommand(stream, "STARTTLS", 220) || !stream.Tls(endpoint) ||
         !SmtpCommand(stream, "EHLO frond.local", 250)))
        return MailHostError::Connection;
    const auto credentials = '\0' + endpoint.username + '\0' + endpoint.password;
    if (!SmtpCommand(stream, "AUTH PLAIN " + Base64(credentials), 235)) return MailHostError::Authentication;

    for (const auto& message : job.send) {
        if (!SendData(stream, message, account.sender)) return MailHostError::Protocol;
        ++result.sent;
    }
    SmtpCommand(stream, "QUIT", 221);
    return MailHostError::None;
}

bool Number(std::string_view text, uint32_t& value) {
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

class Imap {
   public:
    explicit Imap(Stream& stream) : stream(stream) {}

    bool Request(std::string command, const std::function<bool(const std::string&)>& line = {},
                 std::string* message = nullptr) {
        const std::string tag = "F" + std::to_string(++nextTag);
        if (!stream.Command(tag + " " + command)) return false;
        std::string response;
        for (size_t lines = 0; lines < 256 && stream.Line(response); ++lines) {
            if (response.compare(0, tag.size() + 1, tag + " ") == 0)
                return response.compare(tag.size() + 1, 3, "OK ") == 0 || response == tag + " OK";
            if (line && !line(response)) return false;
            if (!response.empty() && response.back() == '}') {
                const auto marker = response.rfind('{');
                uint32_t length = 0;
                if (marker == std::string::npos ||
                    !Number(std::string_view(response).substr(marker + 1, response.size() - marker - 2), length) ||
                    !stream.Blob(length, message))
                    return false;
            }
        }
        return false;
    }

   private:
    Stream& stream;
    unsigned nextTag = 0;
};

MailHostError Receive(const MailJob& job, const MailAccount& account, Stream& stream, MailJobResult& result) {
    const auto& endpoint = account.imap;
    if (!Configured(endpoint)) return MailHostError::Settings;
    if (!stream.Open(endpoint)) return MailHostError::Connection;
    std::string greeting;
    if (!stream.Line(greeting) || greeting.compare(0, 5, "* OK ") != 0)
        return MailHostError::Protocol;
    Imap imap(stream);
    if (endpoint.startTls && (!imap.Request("STARTTLS") || !stream.Tls(endpoint)))
        return MailHostError::Connection;
    if (!imap.Request("LOGIN " + Quote(endpoint.username) + " " + Quote(endpoint.password)))
        return MailHostError::Authentication;
    bool uidPlus = false;
    if (!job.remove.empty() &&
        !imap.Request("CAPABILITY", [&uidPlus](const std::string& line) {
            if (line.compare(0, 13, "* CAPABILITY ") == 0)
                uidPlus = (line + " ").find(" UIDPLUS ") != std::string::npos;
            return true;
        }))
        return MailHostError::Protocol;
    std::optional<uint32_t> messageCount;
    if (!imap.Request(job.remove.empty() ? "EXAMINE INBOX" : "SELECT INBOX",
                      [&result, &messageCount](const std::string& line) {
                          if (line.size() >= 10 && line.compare(0, 2, "* ") == 0 &&
                              line.compare(line.size() - 7, 7, " EXISTS") == 0) {
                              uint32_t count = 0;
                              if (!Number(std::string_view(line).substr(2, line.size() - 9), count))
                                  return false;
                              messageCount = count;
                          }
                          const auto field = line.find("[UIDVALIDITY ");
                          if (field == std::string::npos) return true;
                          const auto end = line.find(']', field);
                          return end != std::string::npos &&
                                 Number(std::string_view(line).substr(field + 13, end - field - 13),
                                        result.uidValidity);
                      }))
        return MailHostError::Protocol;
    if (!job.remove.empty()) {
        if (!job.deleteUidValidity || result.uidValidity != job.deleteUidValidity)
            return MailHostError::MailboxChanged;
        if (!uidPlus) return MailHostError::Protocol;
        for (auto uid : job.remove) {
            if (!uid) return MailHostError::Protocol;
            const auto id = std::to_string(uid);
            if (!imap.Request("UID STORE " + id + " +FLAGS.SILENT (\\Deleted)") ||
                !imap.Request("UID EXPUNGE " + id))
                return MailHostError::Protocol;
        }
    }

    if (job.fetchUidValidity && result.uidValidity != job.fetchUidValidity)
        return MailHostError::MailboxChanged;
    auto uids = job.fetch;
    const auto currentTag = MailboxTag(result.uidValidity);
    if (!uids.empty() && job.mailboxTag && job.mailboxTag != currentTag)
        return MailHostError::MailboxChanged;
    const bool sameMailbox = job.afterUidValidity ? job.afterUidValidity == result.uidValidity :
                                                   job.mailboxTag == currentTag;
    const auto after = sameMailbox ? job.afterUid : 0;
    const bool newestFirst = job.newestFirst && !after;
    const auto limit = std::min(job.messageLimit, maxMessages);
    std::string search = "UID SEARCH UID " + std::to_string(uint64_t(after) + 1) + ":*";
    if (newestFirst && messageCount && *messageCount > limit) {
        const auto first = *messageCount - limit + 1;
        search += " " + std::to_string(first) + ":*";
        result.more = true;
    }
    if (job.checkInbox && after < UINT32_MAX &&
        (!job.newestFirst || (limit && messageCount != 0)) &&
        !imap.Request(std::move(search),
                      [&uids, after](const std::string& line) {
                          if (line != "* SEARCH" && line.compare(0, 9, "* SEARCH ") != 0) return true;
                          std::string_view fields(line);
                          fields.remove_prefix(8);
                          while (!(fields = Trim(fields)).empty()) {
                              const auto next = fields.find(' ');
                              uint32_t uid = 0;
                              if (!Number(fields.substr(0, next), uid)) return false;
                              if (uid > after) uids.push_back(uid);
                              if (next == std::string_view::npos) break;
                              fields.remove_prefix(next + 1);
                          }
                          return true;
                      }))
        return MailHostError::Protocol;
    std::sort(uids.begin(), uids.end());
    uids.erase(std::unique(uids.begin(), uids.end()), uids.end());
    if (newestFirst) std::reverse(uids.begin(), uids.end());
    if (uids.size() > limit) {
        result.more = true;
        uids.resize(limit);
    }
    for (auto uid : uids) {
        if (!uid) return MailHostError::Protocol;
        std::string message;
        if (!imap.Request("UID FETCH " + std::to_string(uid) + " (BODY.PEEK[]<0." +
                              std::to_string(maxMessage) + ">)", {}, &message))
            return MailHostError::Protocol;
        if (!message.empty()) result.received.push_back({uid, std::move(message)});
    }
    imap.Request("LOGOUT");
    return MailHostError::None;
}

}  // namespace

MailJobResult RunMailJob(const MailJob& job, const MailAccount& account, const MailConnectionFactory& connect) {
    MailJobResult result;
    if (!job.send.empty()) {
        Stream stream(connect());
        result.smtpError = Send(job, account, stream, result);
    }
    if (job.checkInbox || !job.fetch.empty() || !job.remove.empty()) {
        Stream stream(connect());
        result.imapError = Receive(job, account, stream, result);
    }
    return result;
}

}  // namespace frondRadio::palmNet
