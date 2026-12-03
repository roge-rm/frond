#pragma once

#include "MessagingRouter.h"

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace frondRadio {

class MessagingStore;

class MmsService {
public:
    static constexpr std::string_view localUrl = "http://10.0.2.5:8080/mms/";
    static constexpr std::size_t wapSegmentBytes = 1200;
    static constexpr std::size_t wapMaxSegments = 256;
    static constexpr std::size_t wspReplyHeaderBytes = 4;
    static constexpr std::size_t maxMessageBytes = wapSegmentBytes * wapMaxSegments - wspReplyHeaderBytes;
    struct Response {
        unsigned status;
        std::vector<uint8_t> body;
    };

    MmsService(std::shared_ptr<MessagingRouter> router, std::string retrievalBase = std::string(localUrl));
    explicit MmsService(std::shared_ptr<MessagingStore> store);
    bool SendJpeg(std::string_view sender, std::string_view receiver, std::string_view subject,
                  const std::vector<uint8_t>& jpeg);
    Response Post(std::string_view sender, const std::vector<uint8_t>& request);
    Response Get(std::string_view recipient, std::string_view resource) const;
    void MarkRetrieved(std::string_view recipient, std::string_view resource);

private:
    struct Stored {
        std::string sender, recipient, transaction;
        std::vector<uint8_t> retrieval;
        uint64_t sequence;
        bool retrieved = false;
    };

    std::string Queue(std::string sender, std::string recipient, std::string transaction,
                      std::string_view subject, uint8_t version, std::vector<uint8_t> multipart);

    const std::shared_ptr<MessagingRouter> router;
    const std::shared_ptr<MessagingStore> store;
    const std::string retrievalBase;
    mutable std::mutex mutex;
    std::map<std::string, Stored, std::less<>> messages;
    uint64_t nextId = 1;
};

}
