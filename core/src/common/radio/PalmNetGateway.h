#ifndef FROND_PALM_NET_GATEWAY_H
#define FROND_PALM_NET_GATEWAY_H

#include <array>
#include <chrono>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "MobitexCudp.h"
#include "PalmNetProtocol.h"
#include "PalmNetMail.h"
#include "PalmNetMultiMail.h"

namespace frondRadio::palmNet {

class Gateway {
   public:
    using Clock = std::chrono::steady_clock;

    struct Request {
        uint64_t id;
        std::variant<WebRequest, std::vector<uint8_t>> content;
    };

    void Enable(bool on, bool includeCompressionTag = false) {
        if (enabled == on && this->includeCompressionTag == includeCompressionTag) return;
        enabled = on;
        this->includeCompressionTag = includeCompressionTag;
        Reset();
    }

    void Reset() {
        ClearTransfer();
        radioReplyCursor.reset();
    }

    bool Input(const std::vector<uint8_t>& packet, uint64_t now) {
        using namespace mobitexCudp;
        if (!enabled || packet.size() < ipHeaderSize + udpHeaderSize || packet[0] != 0x45 ||
            packet[9] != udp || (Read16(packet.data() + 6) & 0x3fff) ||
            !std::equal(proxyAddress.begin(), proxyAddress.end(), packet.begin() + 16) ||
            Read16(packet.data() + ipHeaderSize + 2) != proxyPort)
            return false;

        const auto* data = packet.data() + ipHeaderSize + udpHeaderSize;
        const size_t size = packet.size() - ipHeaderSize - udpHeaderSize;
        const auto fragment = DecodeRmp(data, size);
        if (!fragment || Read16(packet.data() + ipHeaderSize + 4) != size + udpHeaderSize)
            return true;

        Poll(now);
        // The launcher may already have submitted SMTP DATA. Only its result ends the host job.
        if (hostMailId ||
            (transfer && (transfer->wireline ||
                          (transfer->mail != MailProtocol::none && !transfer->reply.empty()))))
            return true;
        if (fragment->sequence == 0 && (!transfer || !SamePeer(packet) ||
                                         transfer->nextSequence == 0)) {
            ClearTransfer();
            transfer.emplace(Transfer{});
            std::copy_n(packet.begin() + 12, 4, transfer->address.begin());
            transfer->port = Read16(packet.data() + ipHeaderSize);
            transfer->expires = now + timeout;
        }
        if (!transfer || !SamePeer(packet) || transfer->ready ||
            fragment->sequence != transfer->nextSequence)
            return true;
        if (size - fragment->offset > maxMessage - transfer->message.size()) {
            Fail("The request is too large.");
            return true;
        }
        ++transfer->nextSequence;
        transfer->message.insert(transfer->message.end(), data + fragment->offset, data + size);
        if (!fragment->last) return true;

        Submit();
        return true;
    }

    bool SubmitWireline(std::vector<uint8_t> message, uint64_t) {
        if (!enabled || hostMailId || radioReplyCursor || transfer || message.size() > maxMessage) return false;
        transfer.emplace(Transfer{});
        transfer->wireline = true;
        transfer->message = std::move(message);
        Submit();
        return true;
    }

    std::vector<uint8_t> TakeWirelineReply() {
        if (!transfer || !transfer->wireline || transfer->wireReply.empty()) return {};
        auto reply = std::move(transfer->wireReply);
        if (transfer->mailCursor) mailCursor = *transfer->mailCursor;
        Reset();
        return reply;
    }

    void CancelWireline() {
        if (transfer && transfer->wireline) Reset();
    }

    void ResetRadio() {
        radioReplyCursor.reset();
        if (transfer && !transfer->wireline) Reset();
    }

    const MultiMailCursor& MailCursor() const { return mailCursor; }
    void SetMailCursor(MultiMailCursor cursor) { mailCursor = cursor; }

    void AcknowledgeRadioReply() {
        if (radioReplyCursor) mailCursor = *std::exchange(radioReplyCursor, {});
    }

    void Poll(uint64_t now) {
        if (transfer && !transfer->wireline) Expire(now);
    }

    void PollWireline(uint64_t now) {
        if (transfer && transfer->wireline) Expire(now);
    }

    void PollHost(Clock::time_point now) {
        if (transfer && transfer->webDeadline && now >= *transfer->webDeadline)
            Fail("The server didn't answer.");
    }

    std::optional<Request> TakeRequest(Clock::time_point now = Clock::now()) {
        if (!request || radioReplyCursor) return {};
        if (transfer->mail == MailProtocol::none) {
            transfer->webDeadline = now + webTimeout;
        } else {
            hostMailId = request->id;
            if (transfer->mail == MailProtocol::multiMail) {
                auto& body = std::get<std::vector<uint8_t>>(request->content);
                std::vector<uint8_t> form(multiMailRequestPrefix.begin(), multiMailRequestPrefix.end());
                form.push_back(0);
                AppendMultiMailCursor(form, mailCursor);
                form.insert(form.end(), body.begin(), body.end());
                body = std::move(form);
            }
        }
        return std::exchange(request, {});
    }

    // A reset invalidates the guest transfer. The old launcher callback still retires its job.
    void MailFinished(uint64_t id) {
        if (id == hostMailId) hostMailId = 0;
    }

    std::optional<size_t> ResponseLimit(uint64_t id) const {
        if (!transfer || !id || transfer->id != id) return {};
        return transfer->limit;
    }

    bool Complete(uint64_t id, const std::vector<uint8_t>& body, std::string_view type) {
        const auto limit = ResponseLimit(id);
        if (!limit || transfer->mail != MailProtocol::none) return false;
        if (body.size() > *limit) {
            Fail("The page is too large.");
            return true;
        }
        auto reply = EncodeWebReply(body, type, transfer->localSecurity, includeCompressionTag);
        if (reply.empty() || reply.size() > *limit) {
            Fail("The page couldn't be opened.");
            return true;
        }
        Reply(std::move(reply));
        return true;
    }

    bool CompleteMail(uint64_t id, std::vector<uint8_t> reply) {
        MailFinished(id);
        const auto limit = ResponseLimit(id);
        if (!limit || transfer->mail == MailProtocol::none) return false;
        std::optional<MultiMailCursor> cursor;
        if (transfer->mail == MailProtocol::multiMail && !reply.empty()) {
            std::string_view body(reinterpret_cast<const char*>(reply.data()), reply.size());
            cursor = TakeMultiMailCursor(body);
            if (cursor && !body.empty())
                reply = EncodeWebReply({body.begin(), body.end()}, multiMailContentType,
                                       transfer->localSecurity, includeCompressionTag);
            else reply.clear();
        }
        if (reply.empty() || reply.size() > *limit) {
            Fail("The mailbox couldn't be opened.");
        } else {
            transfer->mailCursor = cursor;
            Reply(std::move(reply));
        }
        return true;
    }

    bool Error(uint64_t id, std::string_view reason) {
        MailFinished(id);
        if (!ResponseLimit(id)) return false;
        Fail(reason);
        return true;
    }

    bool Receive(std::vector<uint8_t>& packet) {
        using namespace mobitexCudp;
        if (!transfer || transfer->reply.empty()) return false;
        const auto& datagram = transfer->reply[transfer->nextReply++];
        packet.assign(ipHeaderSize + udpHeaderSize + datagram.size(), 0);
        packet[0] = 0x45;
        packet[8] = 250;
        packet[9] = udp;
        Write16(packet.data() + 2, packet.size());
        std::copy(proxyAddress.begin(), proxyAddress.end(), packet.begin() + 12);
        std::copy(transfer->address.begin(), transfer->address.end(), packet.begin() + 16);
        Write16(packet.data() + 10, HeaderChecksum(packet.data()));
        Write16(packet.data() + ipHeaderSize, proxyPort);
        Write16(packet.data() + ipHeaderSize + 2, transfer->port);
        Write16(packet.data() + ipHeaderSize + 4, udpHeaderSize + datagram.size());
        std::copy(datagram.begin(), datagram.end(), packet.begin() + ipHeaderSize + udpHeaderSize);
        if (transfer->nextReply == transfer->reply.size()) {
            auto cursor = transfer->mailCursor;
            ClearTransfer();
            radioReplyCursor = cursor;
        }
        return true;
    }

   private:
    static constexpr std::array<uint8_t, 4> proxyAddress{10, 1, 134, 165};
    static constexpr uint16_t proxyPort = 5002;
    static constexpr uint64_t timeout = 20'000'000'000;
    static constexpr auto webTimeout = std::chrono::seconds(60);
    static constexpr size_t maxMessage = 64 * 1024;

    static constexpr std::string_view multiMailContentType = "application/octet-stream";

    enum class MailProtocol { none, iMessenger, multiMail };

    struct Transfer {
        std::array<uint8_t, 4> address{};
        uint16_t port = 0;
        uint16_t nextSequence = 0;
        uint64_t expires = 0;
        uint64_t id = 0;
        std::optional<Clock::time_point> webDeadline;
        std::optional<MultiMailCursor> mailCursor;
        size_t limit = maxMessage;
        std::vector<uint8_t> message;
        std::vector<std::vector<uint8_t>> reply;
        std::vector<uint8_t> wireReply;
        size_t nextReply = 0;
        bool ready = false;
        bool wireline = false;
        bool localSecurity = false;
        MailProtocol mail = MailProtocol::none;
    };

    bool SamePeer(const std::vector<uint8_t>& packet) const {
        return std::equal(transfer->address.begin(), transfer->address.end(), packet.begin() + 12) &&
               transfer->port == mobitexCudp::Read16(packet.data() + mobitexCudp::ipHeaderSize);
    }

    void ClearTransfer() {
        transfer.reset();
        request.reset();
    }

    void Expire(uint64_t now) {
        if (!transfer->ready && now >= transfer->expires) ClearTransfer();
    }

    void Submit() {
        transfer->ready = true;
        if (!transfer->message.empty()) {
            BitReader header(transfer->message.data(), transfer->message.size());
            const auto version = header.GetUIntV();
            const auto service = header.GetUIntV();
            header.GetUIntV();  // Command.
            const bool encrypted = header.Get(1);
            if (header.Valid() && version == 0 && service == 1 && !encrypted) {
                transfer->mail = MailProtocol::iMessenger;
                transfer->id = ++nextId;
                request = Request{transfer->id, std::move(transfer->message)};
                return;
            }
        }
        auto web = DecodeWebRequest(transfer->message.data(), transfer->message.size());
        transfer->message.clear();
        if (!web) {
            Fail("The proxy couldn't read the request.");
        } else if (web->url.compare(0, 7, "http://") && web->url.compare(0, 8, "https://")) {
            Fail("The proxy only opens HTTP and HTTPS pages.");
        } else {
            transfer->limit = std::min<uint64_t>(web->responseLimit, maxMessage);
            transfer->localSecurity = web->localSecurity;
            transfer->id = ++nextId;
            if (includeCompressionTag && MultiMailGatewayUrl(web->url)) {
                transfer->mail = MailProtocol::multiMail;
                if (!web->form || web->form->empty()) {
                    Fail("The mailbox request needs form data.");
                    return;
                }
                const std::string_view body(reinterpret_cast<const char*>(web->form->data()), web->form->size());
                const auto separator = body.find('&');
                if (body.compare(0, 2, "m=") || separator == std::string_view::npos || separator <= 2) {
                    Fail("The mailbox request has invalid form data.");
                    return;
                }
                // The launcher uses its configured account. The guest's login stays on the emulated radio.
                constexpr std::string_view metadata = "m=1";
                std::vector<uint8_t> form(metadata.begin(), metadata.end());
                form.insert(form.end(), body.begin() + separator, body.end());
                request = Request{transfer->id, std::move(form)};
            } else {
                request = Request{transfer->id, std::move(*web)};
            }
        }
    }

    void Fail(std::string_view reason) {
        if (transfer->mail == MailProtocol::multiMail) {
            Reply(EncodeWebReply(EncodeMultiMailError(), multiMailContentType,
                                 transfer->localSecurity, includeCompressionTag));
            return;
        }
        if (transfer->mail == MailProtocol::iMessenger) {
            MailReply error;
            error.status = 1;
            error.error = 0x1401;
            Reply(EncodeMailReply(error));
            return;
        }
        Reply(EncodeWebReply(EncodeTextDocument("Palm.Net", reason), "application/cml",
                             transfer->localSecurity, includeCompressionTag));
    }

    void Reply(std::vector<uint8_t> reply) {
        request.reset();
        transfer->id = 0;
        transfer->webDeadline.reset();
        transfer->ready = true;
        if (transfer->wireline) transfer->wireReply = std::move(reply);
        else transfer->reply = EncodeRmp(reply);
    }

    bool enabled = false;
    bool includeCompressionTag = false;
    uint64_t nextId = 0;
    uint64_t hostMailId = 0;
    MultiMailCursor mailCursor;
    std::optional<MultiMailCursor> radioReplyCursor;
    std::optional<Transfer> transfer;
    std::optional<Request> request;
};

}  // namespace frondRadio::palmNet

#endif
