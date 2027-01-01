#pragma once

#include "MessagingCalls.h"
#include "MessagingStore.h"
#include "MmsService.h"

namespace frondRadio {

class MessagingFax;

class MessagingCentre {
public:
    // Calls and fax pages also work without a message database.
    using Calls = MessagingCalls;
    using Fax = MessagingFax;
    using Message = MessagingStore::Message;
    using State = MessagingStore::State;
    static constexpr auto centreNumber = MessagingStore::centreNumber;
    static constexpr auto maxMessageBytes = MmsService::maxMessageBytes;

    // A modem can have both a paired line and a local mailbox.
    class Radio {
    public:
        bool Bind(std::shared_ptr<MessagingRouter> next, std::string_view address, MessagingCapabilities caps) {
            auto canonical = MessagingRouter::CanonicalNumber(address);
            if (next && (canonical.empty() || !next->Configure(canonical, caps))) return false;
            router = std::move(next);
            number = router ? std::move(canonical) : std::string{};
            sms = !router || caps.sms;
            return true;
        }

        explicit operator bool() const { return bool(router); }
        std::string_view Number() const { return number; }
        bool AcceptsSms() const { return sms; }
        MessagingRouter::Result SendSmsResult(Calls& calls, std::string_view destination,
                                               const std::vector<uint8_t>& pdu) {
            using Result = MessagingRouter::Result;
            if (!sms) return Result::Unavailable;
            if (router) {
                const auto result = router->Submit(destination, MessageKind::Sms, pdu);
                if (result != Result::UnknownNumber) return result;
            }
            return calls.SendSms(destination, pdu) ? Result::Accepted : Result::UnknownNumber;
        }

        bool SendSms(Calls& calls, std::string_view destination, const std::vector<uint8_t>& pdu) {
            return SendSmsResult(calls, destination, pdu) == MessagingRouter::Result::Accepted;
        }

        uint64_t PollInterval() const { return router ? router->PollInterval() : 0; }
        std::optional<MessagingRouter::Delivery> Pending() const {
            return router ? router->Pending(number) : std::nullopt;
        }
        bool Reject(uint64_t id) { return router && router->Reject(number, id); }
        bool Acknowledge(uint64_t id) { return router && router->Acknowledge(number, id); }

    private:
        std::shared_ptr<MessagingRouter> router;
        std::string number;
        bool sms = true;
    };

    struct Attachment {
        std::string number;
        MessagingCapabilities capabilities;
        std::shared_ptr<MessagingRouter> router;
        std::shared_ptr<MmsService> mms;
    };

    // The radio and its MMS gateway share the number lock until both disconnect.
    static std::optional<Attachment> Attach(const std::string& root, std::string_view machine,
                                            MessagingCapabilities capabilities) {
        if (!capabilities.sms && !capabilities.mms) return {};
        auto store = MessagingStore::Open(root);
        if (!store) return {};
        auto number = store->Register(machine, capabilities, MessagingStore::Registration::Attach);
        if (number.empty()) return {};
        return Attachment{std::move(number), capabilities, store,
                          capabilities.mms ? std::make_shared<MmsService>(store) : nullptr};
    }

    static std::shared_ptr<MessagingCentre> Open(const std::string& root) {
        auto store = MessagingStore::Open(root);
        if (!store) return {};
        return std::shared_ptr<MessagingCentre>(new MessagingCentre(std::move(store)));
    }

    std::string Register(std::string_view machine, MessagingCapabilities capabilities) {
        return store->Register(machine, capabilities, MessagingStore::Registration::Discover);
    }
    std::vector<Message> Messages(std::string_view number) const { return store->Messages(number); }
    std::vector<uint8_t> AttachmentBytes(uint64_t id) const { return store->Attachment(id); }
    bool SendText(std::string_view number, std::string_view text) { return store->SendText(number, text); }
    bool SendJpeg(std::string_view number, std::string_view subject, const std::vector<uint8_t>& jpeg) {
        return MmsService(store).SendJpeg(centreNumber, number, subject, jpeg);
    }
    bool Discard(uint64_t id) { return store->Discard(id); }
    bool Retry(uint64_t id) { return store->Retry(id); }

private:
    explicit MessagingCentre(std::shared_ptr<MessagingStore> store) : store(std::move(store)) {}
    std::shared_ptr<MessagingStore> store;
};

}
