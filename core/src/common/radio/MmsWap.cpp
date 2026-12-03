#include "MmsWap.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace frondRadio {
namespace {

using Bytes = MmsWap::Datagram;
constexpr uint8_t invoke = 0x08, resultPdu = 0x10, ack = 0x18, abortPdu = 0x20;
constexpr uint8_t segmentedInvoke = 0x28, segmentedResult = 0x30, negativeAck = 0x38;
constexpr uint8_t moreTpi = 0x80, groupTrailer = 0x04, lastSegment = 0x02, retransmission = 0x01;
constexpr unsigned segmentsPerGroup = 4;
constexpr unsigned segmentBytes = MmsService::wapSegmentBytes;
constexpr unsigned maxSdu = segmentBytes * MmsService::wapMaxSegments;
constexpr std::string_view localOrigin = "http://10.0.2.5:8080";

bool Uintvar(const uint8_t*& bytes, std::size_t& size, unsigned& value) {
    value = 0;
    for (unsigned i = 0; size && i < 4; ++i) {
        const uint8_t byte = *bytes++;
        --size;
        value = (value << 7) | (byte & 127);
        if (!(byte & 128)) return true;
    }
    return false;
}

void Uintvar(Bytes& bytes, unsigned value) {
    if (value > 127) {
        Uintvar(bytes, value >> 7);
        bytes.back() |= 0x80;
    }
    bytes.push_back(value & 127);
}

Bytes Header(uint8_t flags, uint16_t tid) {
    return {flags, uint8_t((tid >> 8) | 0x80), uint8_t(tid)};
}

Bytes WspReply(MmsService::Response response) {
    const uint8_t status = response.status == 200 ? 0x20 : response.status == 404 ? 0x44 : 0x40;
    const uint8_t header[] = {0x04, status, 1, 0xbe};
    static_assert(sizeof(header) == MmsService::wspReplyHeaderBytes);
    Bytes reply(std::begin(header), std::end(header));
    reply.insert(reply.end(), response.body.begin(), response.body.end());
    return reply;
}

Bytes ConnectReply(const uint8_t* bytes, std::size_t size, std::size_t& replyLimit) {
    if (size < 4 || bytes[1] != 0x10) return {};
    bytes += 2;
    size -= 2;
    unsigned capabilitySize, headerSize;
    if (!Uintvar(bytes, size, capabilitySize) || !Uintvar(bytes, size, headerSize) ||
        capabilitySize > size || headerSize != size - capabilitySize) return {};
    size = capabilitySize;

    Bytes capabilities;
    replyLimit = maxSdu;
    while (size) {
        unsigned length;
        if (!Uintvar(bytes, size, length) || !length || length > size) return {};
        const uint8_t id = *bytes;
        if (id == 0x80 || id == 0x81 || id == 0x88 || id == 0x89) {
            const auto* parameter = bytes + 1;
            std::size_t left = length - 1;
            unsigned limit;
            if (!Uintvar(parameter, left, limit) || left) return {};
            const auto negotiated = limit ? std::min(limit, maxSdu) : maxSdu;
            if (id == 0x80 || id == 0x88) replyLimit = std::min(replyLimit, std::size_t(negotiated));
            Bytes value{id};
            Uintvar(value, negotiated);
            Uintvar(capabilities, value.size());
            capabilities.insert(capabilities.end(), value.begin(), value.end());
        }
        bytes += length;
        size -= length;
    }

    Bytes reply{0x02, 1}; // Server session ID.
    Uintvar(reply, capabilities.size());
    reply.push_back(0); // No session-wide headers.
    reply.insert(reply.end(), capabilities.begin(), capabilities.end());
    return reply;
}

}

MmsWap::MmsWap(std::shared_ptr<MmsService> service, std::string line)
    : service(std::move(service)), line(std::move(line)) {}

MmsWap::Replies MmsWap::Receive(uint16_t source, const uint8_t* bytes, std::size_t size) {
    Replies replies;
    if (!source || !size || !service) return replies;
    if (*bytes) {
        ReceivePdu(source, bytes, size, replies);
    } else {
        ++bytes;
        --size;
        while (size) {
            unsigned length = *bytes++;
            --size;
            if (length & 0x80) {
                if (!size) break;
                length = ((length & 0x7f) << 8) | *bytes++;
                --size;
            }
            if (!length || length > size) break;
            ReceivePdu(source, bytes, length, replies);
            bytes += length;
            size -= length;
        }
    }
    return replies;
}

void MmsWap::ReceivePdu(uint16_t source, const uint8_t* bytes, std::size_t size, Replies& replies) {
    if (size < 3 || (bytes[1] & 0x80)) return;
    const uint8_t flags = bytes[0], type = flags & 0x78;
    const uint16_t tid = uint16_t(bytes[1] << 8 | bytes[2]);
    unsigned sequence = 0;
    std::size_t headerSize = 3;
    if (type == invoke || type == segmentedInvoke) {
        if (size < 4) return;
        if (type == segmentedInvoke) sequence = bytes[3];
        else if ((bytes[3] & 3) == 3 || (bytes[3] & 0xc0)) return;
        headerSize = 4;
    }

    if (flags & moreTpi) {
        uint8_t tpi;
        do {
            if (headerSize == size) return;
            tpi = bytes[headerSize++];
            unsigned length = tpi & 3;
            if (tpi & 4) {
                if (headerSize == size) return;
                length = bytes[headerSize++];
            }
            if (length > size - headerSize) return;
            if (type == ack && (tpi & 0x78) == 0x18 && length == 1) sequence = bytes[headerSize];
            headerSize += length;
        } while (tpi & moreTpi);
    }

    if (type == invoke && source != peer) {
        if (headerSize == size || bytes[headerSize] != 1) return;
        peer = source;
        connected = transactionPending = false;
        pendingRetrieval.clear();
    }
    if (source != peer) return;

    if (type == abortPdu && tid == transaction) {
        transactionPending = false;
        request.clear();
        result.clear();
        pendingRetrieval.clear();
        return;
    }

    if (type == ack && !(flags & groupTrailer) && tid == transaction && !result.empty()) {
        const auto end = std::min(result.size(), std::size_t(resultGroup + segmentsPerGroup) * segmentBytes);
        if (end < result.size()) {
            if (sequence == resultGroup + segmentsPerGroup - 1) {
                resultGroup += segmentsPerGroup;
                SendResult(replies);
            }
        } else if (!pendingRetrieval.empty() &&
                   (result.size() <= segmentBytes || sequence == (result.size() - 1) / segmentBytes)) {
            service->MarkRetrieved(line, pendingRetrieval);
            pendingRetrieval.clear();
        }
        return;
    }

    if (type == negativeAck && tid == transaction && !result.empty()) {
        SendResult(replies, true);
        return;
    }

    if (type != invoke && type != segmentedInvoke) return;
    if (type == invoke && (!transactionPending || tid != transaction)) {
        transaction = tid;
        transactionPending = true;
        nextSegment = resultGroup = 0;
        request.clear();
        result.clear();
        pendingRetrieval.clear();
    }
    if (!transactionPending || tid != transaction) return;
    if (!result.empty()) {
        if (flags & (groupTrailer | lastSegment)) SendResult(replies, true);
        return;
    }
    if (sequence > nextSegment) {
        Bytes missing = Header(negativeAck, tid);
        missing.push_back(1);
        missing.push_back(nextSegment);
        replies.push_back(std::move(missing));
        return;
    }
    if (sequence == nextSegment) {
        if (size - headerSize > maxSdu - request.size()) {
            auto error = Header(abortPdu, tid);
            error.push_back(9);
            replies.push_back(std::move(error));
            request.clear();
            transactionPending = false;
            return;
        }
        request.insert(request.end(), bytes + headerSize, bytes + size);
        ++nextSegment;
    }
    if (flags & lastSegment) {
        result = SessionPdu(request);
        request.clear();
        if (!result.empty()) SendResult(replies);
    } else if (flags & groupTrailer) {
        auto confirm = Header(ack | moreTpi, tid);
        confirm.insert(confirm.end(), {0x19, uint8_t(sequence)});
        replies.push_back(std::move(confirm));
    }
}

void MmsWap::SendResult(Replies& replies, bool repeat) const {
    if (result.size() > replyLimit) {
        auto error = Header(abortPdu, transaction);
        error.push_back(9);
        replies.push_back(std::move(error));
        return;
    }
    if (result.size() <= segmentBytes) {
        Bytes packet = Header(resultPdu | groupTrailer | lastSegment | (repeat ? retransmission : 0), transaction);
        packet.insert(packet.end(), result.begin(), result.end());
        replies.push_back(std::move(packet));
        return;
    }
    for (unsigned number = resultGroup, position = number * segmentBytes;
         number < resultGroup + segmentsPerGroup && position < result.size();
         ++number, position += segmentBytes) {
        const auto end = std::min(result.size(), std::size_t(position) + segmentBytes);
        const uint8_t trailer = end == result.size() ? lastSegment :
            number == resultGroup + segmentsPerGroup - 1 ? groupTrailer : 0;
        Bytes packet = Header((number ? segmentedResult : resultPdu) | trailer |
                              (repeat ? retransmission : 0), transaction);
        if (number) packet.push_back(static_cast<uint8_t>(number));
        packet.insert(packet.end(), result.begin() + position, result.begin() + end);
        replies.push_back(std::move(packet));
    }
}

MmsWap::Datagram MmsWap::SessionPdu(const Datagram& pdu) {
    if (pdu.empty()) return {};
    const uint8_t type = pdu.front();
    if (type == 0x01) {
        auto reply = ConnectReply(pdu.data(), pdu.size(), replyLimit);
        connected = !reply.empty();
        return reply;
    }
    if (type == 0x05) {
        connected = false;
        transactionPending = false;
        return {};
    }
    if (!connected) return {};
    if (type != 0x40 && type != 0x60) return WspReply({400, {}});

    const auto* bytes = pdu.data() + 1;
    std::size_t size = pdu.size() - 1;
    unsigned uriLength, headerLength = 0;
    if (!Uintvar(bytes, size, uriLength) ||
        (type == 0x60 && !Uintvar(bytes, size, headerLength)) ||
        uriLength > size || headerLength > size - uriLength)
        return WspReply({400, {}});
    auto path = std::string_view(reinterpret_cast<const char*>(bytes), uriLength);
    if (path.substr(0, localOrigin.size()) == localOrigin) path.remove_prefix(localOrigin.size());
    if (type == 0x40 && path.substr(0, 5) == "/mms/") {
        const auto resource = path.substr(5);
        auto response = service->Get(line, resource);
        if (response.status == 200 && response.body.size() + MmsService::wspReplyHeaderBytes <= replyLimit)
            pendingRetrieval = resource;
        return WspReply(std::move(response));
    }
    if (type == 0x60 && (path == "/mms" || path == "/mms/"))
        return WspReply(service->Post(line, {bytes + uriLength + headerLength, bytes + size}));
    return WspReply({404, {}});
}

}
