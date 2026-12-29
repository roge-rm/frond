#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace frondRadio {

enum class MessageKind { Sms, Mms };

struct MessagingCapabilities {
    bool sms = false;
    bool mms = false;
};

// The wire message is an SMS-DELIVER PDU. MMS uses a WAP Push over the same air interface.
class MessagingRouter {
public:
    enum class Result { Accepted, UnknownNumber, Unavailable };
    struct Delivery {
        uint64_t id;
        MessageKind kind;
        std::vector<uint8_t> pdu;
    };

    static std::string CanonicalNumber(std::string_view number);
    virtual ~MessagingRouter() = default;
    virtual bool Configure(std::string_view number, MessagingCapabilities capabilities);
    virtual Result Submit(std::string_view destination, MessageKind kind, std::vector<uint8_t> pdu);
    // Pending and Acknowledge are separate. Use one active consumer per number.
    virtual std::optional<Delivery> Pending(std::string_view destination) const;
    virtual uint64_t PollInterval() const { return 10'000'000; }
    // Reject only a permanently unsupported delivery. Leave a busy inbox pending.
    virtual bool Reject(std::string_view destination, uint64_t id);
    virtual bool Acknowledge(std::string_view destination, uint64_t id);

private:
    struct Route {
        MessagingCapabilities capabilities;
        std::deque<Delivery> queue;
    };

    mutable std::mutex mutex;
    std::map<std::string, Route, std::less<>> routes;
    uint64_t nextId = 1;
};

}
