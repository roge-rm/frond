#ifndef FROND_PALM_NET_MAIL_HOST_H
#define FROND_PALM_NET_MAIL_HOST_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "PalmNetMail.h"

namespace frondRadio::palmNet {

struct MailEndpoint {
    std::string hostname;
    uint16_t port = 0;
    bool startTls = false;
    std::string username;
    std::string password;
};

struct MailAccount {
    MailEndpoint imap;
    MailEndpoint smtp;
    std::string sender;
};

struct MailJob {
    std::vector<MailText> send;
    bool checkInbox = false;
    bool newestFirst = false;
    uint32_t afterUid = 0;
    uint32_t afterUidValidity = 0;
    uint16_t mailboxTag = 0;
    std::vector<uint32_t> fetch;
    uint32_t fetchUidValidity = 0;
    uint32_t deleteUidValidity = 0;
    std::vector<uint32_t> remove;
    size_t messageLimit = 10;
};

struct InternetMailMessage {
    MailText text;
    uint32_t palmDate;
};

InternetMailMessage ReadMailMessage(std::string_view source, int timezoneSteps = 0);

struct MailDelivery {
    uint32_t uid;
    std::string source;
};

enum class MailHostError { None, Settings, Connection, Authentication, Protocol, MailboxChanged };

struct MailJobResult {
    MailHostError smtpError = MailHostError::None;
    MailHostError imapError = MailHostError::None;
    size_t sent = 0;
    uint32_t uidValidity = 0;
    bool more = false;
    std::vector<MailDelivery> received;
};

// StartTls must authenticate the host using the platform trust store.
class MailConnection {
   public:
    virtual ~MailConnection() = default;
    virtual bool Connect(std::string_view hostname, uint16_t port) = 0;
    virtual bool StartTls(std::string_view hostname) = 0;
    virtual bool Write(std::string_view bytes) = 0;
    virtual size_t Read(char* bytes, size_t limit) = 0;
};

using MailConnectionFactory = std::function<std::unique_ptr<MailConnection>()>;

std::vector<uint8_t> HandleMailRequest(std::string_view packet, const MailAccount& account,
                                       const MailConnectionFactory& connect);

MailJobResult RunMailJob(const MailJob& job, const MailAccount& account, const MailConnectionFactory& connect);

}  // namespace frondRadio::palmNet

#endif
