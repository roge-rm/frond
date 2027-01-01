#pragma once

#include "MessagingRouter.h"

#include <functional>
#include <memory>

struct sqlite3;

namespace frondRadio {

class MessagingStore final : public MessagingRouter {
public:
    enum class State { Queued, Delivered, Failed, Discarded, Expired };
    struct Address {
        std::string machine, number;
        MessagingCapabilities capabilities;
    };
    struct Message {
        uint64_t id;
        std::string sender, recipient, text;
        MessageKind kind;
        State state;
        bool attachment, attachmentExpired;
    };
    struct MmsPayload {
        std::vector<uint8_t> pdu, retrieval, jpeg;
    };
    static constexpr std::string_view centreNumber = "+15550100000";

    static std::shared_ptr<MessagingStore> Open(const std::string& root);
    ~MessagingStore() override;
    std::string Register(std::string_view machine, MessagingCapabilities capabilities);
    enum class Registration { Force, Discover, Attach };
    std::string Register(std::string_view machine, MessagingCapabilities capabilities, Registration mode);
    bool Acquire(std::string_view number);
    std::vector<Address> Addresses() const;
    std::vector<Message> Messages(std::string_view number) const;
    std::vector<uint8_t> Attachment(uint64_t id) const;

    bool Configure(std::string_view number, MessagingCapabilities capabilities) override;
    Result Submit(std::string_view destination, MessageKind kind, std::vector<uint8_t> pdu) override;
    std::optional<Delivery> Pending(std::string_view destination) const override;
    uint64_t PollInterval() const override { return 250'000'000; }
    bool Reject(std::string_view destination, uint64_t id) override;
    bool Acknowledge(std::string_view destination, uint64_t id) override;
    bool SendText(std::string_view recipient, std::string_view text);
    bool Discard(uint64_t id);
    bool Retry(uint64_t id);

    std::string SubmitMms(std::string_view sender, std::string_view recipient,
        std::string_view transaction, std::string_view subject,
        const std::function<MmsPayload(std::string_view)>& encode);
    std::vector<uint8_t> Retrieval(std::string_view recipient, std::string_view resource) const;
    void Retrieved(std::string_view recipient, std::string_view resource);

private:
    explicit MessagingStore(std::string root);
    bool Init();
    int LockNumber(const std::string& canonical) const;
    bool AcquireLocked(const std::string& canonical);
    Result SubmitSms(std::string_view destination, std::string_view sender, std::string_view text,
                     const std::vector<uint8_t>& pdu);
    void Expire() const;

    std::string root, owner;
    sqlite3* db = nullptr;
    int ownerLock = -1;
    mutable std::mutex guard;
};

}
