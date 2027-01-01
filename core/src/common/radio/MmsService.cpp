#include "MmsService.h"

#include <algorithm>
#include <array>
#include <utility>

#include "MessagingStore.h"
#include "SmsPdu.h"

namespace frondRadio {
namespace {

using Bytes = std::vector<uint8_t>;
using Input = std::string_view;

// OMA MMS Encapsulation field and message codes, including the WSP short-integer bit.
constexpr uint8_t contentLocation = 0x83, contentType = 0x84, date = 0x85;
constexpr uint8_t expiry = 0x88, from = 0x89, messageClass = 0x8a, messageId = 0x8b;
constexpr uint8_t type = 0x8c, versionField = 0x8d, messageSize = 0x8e, responseStatus = 0x92;
constexpr uint8_t deliveryStatus = 0x95, subjectField = 0x96, to = 0x97, transactionField = 0x98;
constexpr uint8_t sendRequest = 0x80, sendConfirmation = 0x81, notification = 0x82;
constexpr uint8_t notificationResponse = 0x83, retrieval = 0x84, acknowledge = 0x85;
constexpr uint8_t mms10 = 0x90, ok = 0x80, retrieved = 0x81, rejected = 0x84;

void Text(Bytes& out, std::string_view text) {
    out.insert(out.end(), text.begin(), text.end());
    out.push_back(0);
}

void Header(Bytes& out, uint8_t field, std::string_view text) {
    out.push_back(field);
    Text(out, text);
}

void Integer(Bytes& out, uint32_t value) {
    unsigned bytes = 1;
    for (auto rest = value >> 8; rest; rest >>= 8) ++bytes;
    out.push_back(bytes);
    while (bytes) out.push_back(static_cast<uint8_t>(value >> (8 * --bytes)));
}

void Uintvar(Bytes& out, std::size_t value) {
    std::array<uint8_t, 5> digits{};
    std::size_t first = digits.size() - 1;
    digits[first] = value & 127;
    for (value >>= 7; value; value >>= 7) digits[--first] = 0x80 | (value & 127);
    out.insert(out.end(), digits.begin() + first, digits.end());
}

void Subject(Bytes& out, std::string_view text) {
    const auto nonAscii = std::find_if(text.begin(), text.end(), [](unsigned char ch) { return ch >= 0x80; });
    if (nonAscii == text.end()) {
        Header(out, subjectField, text);
        return;
    }
    // WSP encoded-string-value with the UTF-8 charset and a quoted text string.
    out.push_back(subjectField);
    const bool quote = nonAscii == text.begin();
    const auto length = text.size() + 2 + quote;
    if (length < 31) out.push_back(static_cast<uint8_t>(length));
    else {
        out.push_back(31);
        Uintvar(out, length);
    }
    out.push_back(0xea);
    if (quote) out.push_back(0x7f);
    Text(out, text);
}

bool Take(Input& input, uint8_t& value) {
    if (input.empty()) return false;
    value = input.front();
    input.remove_prefix(1);
    return true;
}

bool TakeUintvar(Input& input, std::size_t& value) {
    value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        uint8_t byte;
        if (!Take(input, byte)) return false;
        value = (value << 7) | (byte & 127);
        if (!(byte & 128)) return true;
    }
    return false;
}

bool ReadText(Input& input, std::string& result) {
    if (!input.empty() && input.front() == 0x7f) input.remove_prefix(1);
    const auto end = input.find(uint8_t{});
    if (end == input.npos) return false;
    result.assign(input.data(), end);
    input.remove_prefix(end + 1);
    return true;
}

bool Value(Input& input, Input& value) {
    if (input.empty()) return false;
    const auto original = input;
    uint8_t first = 0;
    Take(input, first);
    if (first <= 31) {
        std::size_t size = first;
        if ((first == 31 && !TakeUintvar(input, size)) || size > input.size()) return false;
        value = input.substr(0, size);
        input.remove_prefix(size);
    } else if (first >= 0x80) {
        value = original.substr(0, 1);
    } else {
        input = original;
        std::string text;
        if (!ReadText(input, text)) return false;
        value = original.substr(0, original.size() - input.size());
    }
    return true;
}

bool EncodedString(Input value, std::string& text) {
    if (value.empty()) return false;
    const auto first = static_cast<uint8_t>(value.front());
    if (first >= 0x80) {
        value.remove_prefix(1); // Short-integer charset.
    } else if (first > 0 && first <= 30) {
        if (first >= value.size()) return false;
        value.remove_prefix(first + 1); // Long-integer charset.
    }
    return ReadText(value, text);
}

std::string Phone(std::string_view address) {
    return MessagingRouter::CanonicalNumber(address.substr(0, address.find('/')));
}

void Sender(Bytes& out, std::string_view sender) {
    const std::string address = std::string(sender) + "/TYPE=PLMN";
    out.insert(out.end(), {from, static_cast<uint8_t>(address.size() + 2), 0x80});
    Text(out, address);
}

Bytes JpegPart(const Bytes& multipart) {
    Input input(reinterpret_cast<const char*>(multipart.data()), multipart.size());
    Input header;
    if (!Value(input, header)) return {};
    std::size_t parts = 0;
    if (!TakeUintvar(input, parts) || parts > 64) return {};
    for (std::size_t i = 0; i < parts; ++i) {
        std::size_t headers, data;
        if (!TakeUintvar(input, headers) || !TakeUintvar(input, data) || headers > input.size()) return {};
        input.remove_prefix(headers);
        if (data > input.size()) return {};
        if (data >= 4 && static_cast<uint8_t>(input[0]) == 0xff &&
            static_cast<uint8_t>(input[1]) == 0xd8)
            return Bytes(input.begin(), input.begin() + data);
        input.remove_prefix(data);
    }
    return {};
}

Bytes Confirmation(std::string_view transaction, uint8_t version, std::string_view id) {
    Bytes result{type, sendConfirmation};
    Header(result, transactionField, transaction);
    result.insert(result.end(), {versionField, version, responseStatus, id.empty() ? rejected : ok});
    if (!id.empty()) Header(result, messageId, id);
    return result;
}

} // namespace

MmsService::MmsService(std::shared_ptr<MessagingRouter> router, std::string retrievalBase)
    : router(std::move(router)), retrievalBase(std::move(retrievalBase)) {}

MmsService::MmsService(std::shared_ptr<MessagingStore> store)
    : router(store), store(std::move(store)), retrievalBase(localUrl) {}

std::string MmsService::Queue(std::string sender, std::string recipient, std::string transaction,
                              std::string_view subject, uint8_t version, Bytes multipart) {
    if (!router || sender.empty() || recipient.empty() || multipart.empty() ||
        multipart.size() > maxMessageBytes || subject.size() > 140 || subject.find('\0') != subject.npos)
        return {};
    const auto encodeRetrieval = [&](std::string_view id) {
        auto received = Bytes{type, retrieval};
        Header(received, transactionField, id);
        received.insert(received.end(), {versionField, version});
        Header(received, messageId, id);
        received.push_back(date);
        Integer(received, 1136073600); // Fixed time for repeatable local delivery.
        Sender(received, sender);
        Header(received, to, recipient + "/TYPE=PLMN");
        if (!subject.empty()) Subject(received, subject);
        received.push_back(contentType);
        if (multipart.size() > maxMessageBytes - received.size()) return Bytes{};
        received.insert(received.end(), multipart.begin(), multipart.end());
        return received;
    };
    const auto encodePush = [&](std::string_view id, size_t size) {
        // WSP connectionless Push, MMS MIME type and application ID.
        Bytes push{0x01, 0x06, 0x03, 0xbe, 0xaf, 0x84, type, notification};
        Header(push, transactionField, id);
        push.insert(push.end(), {versionField, version});
        Sender(push, sender);
        push.insert(push.end(), {messageClass, 0x80, messageSize});
        Integer(push, size);
        push.insert(push.end(), {expiry, 5, 0x81, 3, 0x01, 0x51, 0x80});
        Header(push, contentLocation, retrievalBase + std::string(id));

        return MakeSmsPush(sender, push);
    };
    if (store) {
        return store->SubmitMms(sender, recipient, transaction, subject, [&](std::string_view id) {
            auto received = encodeRetrieval(id);
            auto push = encodePush(id, received.size());
            return MessagingStore::MmsPayload{std::move(push), std::move(received), JpegPart(multipart)};
        });
    }
    const std::lock_guard lock(mutex);
    if (!transaction.empty()) {
        for (const auto& [id, message] : messages) {
            if (message.sender == sender && message.transaction == transaction)
                return message.recipient == recipient && message.retrieval == encodeRetrieval(id) ? id : std::string{};
        }
    }
    auto oldestRetrieved = messages.end();
    if (messages.size() >= 64) {
        for (auto candidate = messages.begin(); candidate != messages.end(); ++candidate) {
            if (candidate->second.retrieved && (oldestRetrieved == messages.end() ||
                candidate->second.sequence < oldestRetrieved->second.sequence))
                oldestRetrieved = candidate;
        }
        if (oldestRetrieved == messages.end()) return {};
    }
    const auto sequence = nextId;
    const auto id = std::to_string(sequence);
    auto received = encodeRetrieval(id);
    if (received.empty()) return {};

    auto pdu = encodePush(id, received.size());
    if (router->Submit(recipient, MessageKind::Mms, std::move(pdu)) != MessagingRouter::Result::Accepted)
        return {};
    ++nextId;
    if (oldestRetrieved != messages.end()) messages.erase(oldestRetrieved);
    messages.emplace(id, Stored{std::move(sender), std::move(recipient), std::move(transaction), std::move(received),
                                sequence});
    return id;
}

bool MmsService::SendJpeg(std::string_view sender, std::string_view receiver, std::string_view subject,
                          const Bytes& jpeg) {
    if (jpeg.size() < 4 || jpeg.size() > maxMessageBytes ||
        jpeg[0] != 0xff || jpeg[1] != 0xd8) return false;
    constexpr uint8_t headers[] = {0x9e, 0x8e, 'p','i','c','t','u','r','e','.','j','p','g',0};
    Bytes multipart{0xa3, 1}; // application/vnd.wap.multipart.mixed, one part.
    Uintvar(multipart, sizeof(headers));
    Uintvar(multipart, jpeg.size());
    multipart.insert(multipart.end(), std::begin(headers), std::end(headers));
    multipart.insert(multipart.end(), jpeg.begin(), jpeg.end());
    return !Queue(Phone(sender), Phone(receiver), {}, subject, mms10, std::move(multipart)).empty();
}

MmsService::Response MmsService::Post(std::string_view sender, const Bytes& request) {
    if (request.size() < 2 || request.size() > maxMessageBytes ||
        request[0] != type) return {400, {}};
    const bool notice = request[1] == notificationResponse;
    const bool acknowledgement = request[1] == acknowledge;
    if (!notice && !acknowledgement && request[1] != sendRequest) return {400, {}};
    Input input(reinterpret_cast<const char*>(request.data() + 2), request.size() - 2);
    std::string transaction, recipient, subject;
    uint8_t version = mms10, disposition = 0;
    uint8_t header;
    while (Take(input, header)) {
        if (header == contentType) {
            if (notice) return {200, {}};
            if (acknowledgement) return {400, {}};
            if (transaction.empty() || recipient.empty()) break;
            const auto id = Queue(Phone(sender), Phone(recipient), transaction, subject, version,
                                  Bytes(input.begin(), input.end()));
            return {200, Confirmation(transaction, version, id)};
        }
        Input value;
        const bool valid = header >= 0x80 && Value(input, value) &&
            (header != transactionField || (transaction.empty() && ReadText(value, transaction))) &&
            (header != versionField || (Take(value, version) && version >= 0x90 && version <= 0x93)) &&
            (header != deliveryStatus || !notice ||
             (!disposition && value.size() == 1 && Take(value, disposition) && disposition >= 0x80)) &&
            (header != to || (recipient.empty() && EncodedString(value, recipient))) &&
            (header != subjectField || EncodedString(value, subject));
        if (!valid) {
            if (notice) return {200, {}};
            if (acknowledgement) return {400, {}};
            break;
        }
    }
    if (notice) {
        if (!transaction.empty() && disposition == retrieved) MarkRetrieved(sender, transaction);
        return {200, {}};
    }
    if (transaction.empty()) return {400, {}};
    if (acknowledgement) {
        MarkRetrieved(sender, transaction);
        return {200, {}};
    }
    return {200, Confirmation(transaction, version, {})};
}

MmsService::Response MmsService::Get(std::string_view recipient, std::string_view resource) const {
    const auto canonical = Phone(recipient);
    if (store) {
        auto body = store->Retrieval(canonical, resource);
        return {body.empty() ? 404u : 200u, std::move(body)};
    }
    const std::lock_guard lock(mutex);
    const auto found = messages.find(resource);
    if (found == messages.end() || found->second.recipient != canonical) return {404, {}};
    return {200, found->second.retrieval};
}

void MmsService::MarkRetrieved(std::string_view recipient, std::string_view resource) {
    const auto canonical = Phone(recipient);
    if (store) { store->Retrieved(canonical, resource); return; }
    const std::lock_guard lock(mutex);
    const auto found = messages.find(resource);
    if (found != messages.end() && found->second.recipient == canonical)
        found->second.retrieved = true;
}

}
