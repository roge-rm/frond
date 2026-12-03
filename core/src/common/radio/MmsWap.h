#pragma once

#include "MmsService.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace frondRadio {

// The stock GSM Treo uses connection-oriented WSP over WTP for its MMS gateway.
class MmsWap {
public:
    using Datagram = std::vector<uint8_t>;
    using Replies = std::vector<Datagram>;

    MmsWap(std::shared_ptr<MmsService> service, std::string line);
    Replies Receive(uint16_t source, const uint8_t* bytes, std::size_t size);

private:
    void ReceivePdu(uint16_t source, const uint8_t* bytes, std::size_t size, Replies& replies);
    void SendResult(Replies& replies, bool repeat = false) const;
    Datagram SessionPdu(const Datagram& pdu);

    std::shared_ptr<MmsService> service;
    std::string line, pendingRetrieval;
    uint16_t peer = 0, transaction = 0;
    bool connected = false, transactionPending = false;
    unsigned nextSegment = 0, resultGroup = 0;
    std::size_t replyLimit = MmsService::maxMessageBytes + MmsService::wspReplyHeaderBytes;
    Datagram request, result;
};

}
