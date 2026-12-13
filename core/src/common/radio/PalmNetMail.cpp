#include "PalmNetMail.h"

#include "PalmNetProtocol.h"

namespace frondRadio::palmNet {

namespace {

constexpr size_t maxMailPacket = 64 * 1024;

bool ReadBytes(BitReader& reader, const uint8_t* data, size_t size, size_t count,
               std::vector<uint8_t>& target, bool align) {
    if (align) reader.Align();
    const auto offset = reader.ByteOffset();
    if (!reader.Valid() || count > size - offset) return false;
    if (align) {
        target.assign(data + offset, data + offset + count);
        for (size_t index = 0; index < count; ++index) reader.Get(8);
    } else {
        target.reserve(count);
        for (size_t index = 0; index < count; ++index) target.push_back(reader.Get(8));
    }
    return reader.Valid();
}

std::optional<MailCommand> ReadCommand(BitReader& reader, const uint8_t* data, size_t size) {
    MailCommand result{};
    const auto kind = reader.Get(2);
    result.kind = static_cast<MailCommandKind>(kind);
    switch (result.kind) {
        case MailCommandKind::Send:
            result.fields = {reader.Get(2), reader.GetUIntV()};
            break;
        case MailCommandKind::Sync:
            result.fields = {reader.GetUIntV(), reader.GetUIntV(), reader.GetUIntV(), reader.GetUIntV()};
            break;
        case MailCommandKind::Update:
            result.fields = {reader.GetUIntV()};
            break;
        default:
            return {};
    }
    const auto length = reader.GetUIntV();
    if (!ReadBytes(reader, data, size, length, result.data, length || result.kind == MailCommandKind::Send))
        return {};
    return result;
}

void PutItem(BitWriter& writer, const MailItem& item) {
    writer.Put(1, 1);
    writer.Put(static_cast<uint8_t>(item.kind), 2);
    writer.PutUIntV(item.commandIndex);
    writer.PutUIntV(item.messageId);
    if (item.kind == MailItemKind::NewMessage) {
        writer.Put(item.flags, 2);
        writer.PutUIntV(item.result);
        writer.Put(item.date, 32);
        writer.PutUIntV(item.originalLength);
        writer.PutUIntV(item.format);
    } else {
        writer.PutUIntV(item.flags);
        writer.PutUIntV(item.result);
    }
    writer.PutUIntV(item.data.size());
    if (!item.data.empty() || item.kind != MailItemKind::Acknowledgement) {
        writer.Align();
        for (const auto byte : item.data) writer.Put(byte, 8);
    }
}

}  // namespace

std::optional<MailRequest> DecodeMailRequest(const uint8_t* data, size_t size) {
    if (!data || !size || size > maxMailPacket) return {};
    BitReader reader(data, size);
    const auto version = reader.GetUIntV();
    const auto service = reader.GetUIntV();
    MailRequest request{};
    request.command = reader.GetUIntV();
    if (version || service != 1 || reader.Get(1)) return {};
    for (auto& field : request.clientFields) field = reader.GetUIntV();
    const auto timezone = int(reader.Get(7));
    request.timezoneSteps = timezone < 64 ? timezone : timezone - 128;
    request.accountType = reader.GetUIntV();
    request.accountId = reader.GetUIntV();
    if (request.accountType || request.accountId) {
        request.accountToken = reader.GetUIntV();
        const auto length = reader.GetUIntV();
        if (!ReadBytes(reader, data, size, length, request.accountData, length != 0)) return {};
    }
    // A short mailbox check can end after the account fields.
    if (reader.Get(1)) {
        do {
            auto command = ReadCommand(reader, data, size);
            if (!command) return {};
            request.commands.push_back(std::move(*command));
        } while (reader.Get(1));
    }
    if (reader.Get(1)) {
        while (reader.Valid()) {
            const auto tag = reader.Get(8);
            if (tag == 0) break;
            MailExtension extension{uint8_t(tag), {}};
            const auto length = tag >= 0x80 ? reader.Get(8) : 0;
            if (!ReadBytes(reader, data, size, length, extension.data, false)) return {};
            request.extensions.push_back(std::move(extension));
        }
    }
    reader.Align();
    if (!reader.Valid() || reader.ByteOffset() != size) return {};
    return request;
}

std::optional<MailText> DecodeMailText(const uint8_t* data, size_t size) {
    if (!data || !size || size > maxMailPacket) return {};
    BitReader reader(data, size);
    MailText message;
    std::string field;
    while (reader.Valid()) {
        const auto code = reader.Get(5);
        if (!reader.Valid()) break;
        if (!code) return field.empty() ? std::optional<MailText>(std::move(message)) : std::nullopt;
        if (code == 4) {
            if (field.empty()) return {};
            const auto tag = field.front();
            auto value = field.substr(1);
            auto appendAddress = [&value](std::string& address) {
                if (!address.empty() && !value.empty()) address += ", ";
                address += value;
            };
            switch (tag) {
                case 'f': message.from = std::move(value); break;
                case 't': appendAddress(message.to); break;
                case 'c': appendAddress(message.cc); break;
                case 'r': message.replyTo = std::move(value); break;
                case 's': message.subject = std::move(value); break;
                case 'b': message.body = std::move(value); break;
            }
            field.clear();
        } else if (code == 2) {
            const auto byte = reader.Get(8);
            if (!byte) return {};
            field += char(byte);
        } else if (code == 3) {
            field += '\n';
        } else if (code == 5) {
            field += ' ';
        } else if (code >= 6) {
            field += char('a' + code - 6);
        } else {
            return {};
        }
    }
    return {};
}

std::vector<uint8_t> EncodeMailText(const MailText& message) {
    BitWriter writer;
    auto putText = [&writer](std::string_view text) {
        for (unsigned char byte : text) {
            if (byte >= 'a' && byte <= 'z') writer.Put(byte - 'a' + 6, 5);
            else if (byte == '\n') writer.Put(3, 5);
            else if (byte == ' ') writer.Put(5, 5);
            else if (byte) {
                writer.Put(2, 5);
                writer.Put(byte, 8);
            }
        }
    };
    auto putField = [&writer, &putText](char tag, std::string_view text) {
        if (text.empty()) return;
        putText(std::string_view(&tag, 1));
        putText(text);
        writer.Put(4, 5);
    };
    putField('f', message.from);
    putField('t', message.to);
    putField('c', message.cc);
    putField('r', message.replyTo);
    putField('s', message.subject);
    putField('b', message.body);
    writer.Put(0, 5);
    auto result = writer.Take();
    return result.size() > maxMailPacket ? std::vector<uint8_t>{} : result;
}

std::vector<uint8_t> EncodeMailReply(const MailReply& reply) {
    if (reply.flags > 3) return {};
    BitWriter tail;
    if (reply.status) {
        tail.Put(reply.error, 32);
    } else {
        tail.Put(reply.flags, 2);
        for (const auto count : reply.counts) tail.PutUIntV(count);
        size_t total = 0;
        for (const auto& item : reply.items) {
            const auto kind = static_cast<uint8_t>(item.kind);
            if (!kind || kind > 3 || (item.kind == MailItemKind::NewMessage && item.flags > 3) ||
                item.data.size() > maxMailPacket - total)
                return {};
            total += item.data.size();
            PutItem(tail, item);
        }
        tail.Put(0, 1);
    }
    auto body = tail.Take();
    if (body.size() >= maxMailPacket) return {};
    size_t length = body.size() + 1;
    for (;;) {
        BitWriter header;
        header.PutUIntV(length);
        header.PutUIntV(reply.status);
        auto result = header.Take();
        const auto actual = result.size() + body.size();
        if (actual > maxMailPacket) return {};
        if (actual == length) {
            result.insert(result.end(), body.begin(), body.end());
            return result;
        }
        length = actual;
    }
}

}  // namespace frondRadio::palmNet
