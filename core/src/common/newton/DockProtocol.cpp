#include "DockProtocol.h"

#include <array>
#include <chrono>
#include <random>

#include "Des.h"
#include "Nsof.h"

namespace frondNewton {
namespace {
constexpr size_t payloadLimit = 32 * 1024 * 1024;
constexpr auto commandTimeout = std::chrono::seconds(30);

uint64_t nonce(const uint8_t* bytes) {
    return (uint64_t(ReadWord(bytes)) << 32) | ReadWord(bytes + 4);
}

void appendNonce(Bytes& bytes, uint64_t value) {
    AppendWord(bytes, uint32_t(value >> 32));
    AppendWord(bytes, uint32_t(value));
}

uint64_t encodeChallenge(uint64_t challenge, uint64_t key) {
    const uint64_t desKey = (uint64_t(uint32_t(key >> 32) << 1) << 32) | (uint32_t(key) << 1);
    return frondDes::block(challenge, desKey, true);
}

uint64_t passwordKey(std::u16string_view password) {
    // Dante's password input is UniChar blocks. Keep the DES block operation shared with HHE.
    constexpr uint64_t creationKey = 0x57406860626d7464;
    auto key = creationKey;
    for (size_t offset = 0; offset <= password.size(); offset += 4) {
        uint64_t block = 0;
        for (size_t i = 0; i < 4 && i + offset < password.size(); ++i)
            block |= uint64_t(password[offset + i]) << (48 - i * 16);
        key = encodeChallenge(block, key);
        for (unsigned shift = 0; shift < 64; shift += 8) {
            uint8_t byte = uint8_t(key >> shift) & 0xfe;
            byte ^= byte >> 4;
            byte ^= byte >> 2;
            byte ^= byte >> 1;
            if (!(byte & 1)) key |= uint64_t(1) << shift;
        }
    }
    return key;
}

Bytes desktopApplication() {
    Nsof graph;
    const auto symbol = [&](const std::string& value) {
        Nsof::Node object;
        object.kind = Nsof::Kind::symbol;
        object.text = value;
        return graph.Add(std::move(object));
    };
    const auto integer = [&](uint32_t value) {
        Nsof::Node object;
        object.kind = Nsof::Kind::immediate;
        object.immediate = value << 2;
        return graph.Add(std::move(object));
    };
    Nsof::Node name;
    name.kind = Nsof::Kind::string;
    name.bytes = {0, 'F', 0, 'r', 0, 'o', 0, 'n', 0, 'd', 0, 0};
    Nsof::Node app;
    app.kind = Nsof::Kind::frame;
    app.keys = {symbol("name"), symbol("id"), symbol("version")};
    app.values = {graph.Add(std::move(name)), integer(2), integer(1)};
    Nsof::Node list;
    list.kind = Nsof::Kind::plainArray;
    list.values = {graph.Add(std::move(app))};
    Bytes bytes;
    graph.Write(graph.Add(std::move(list)), bytes, 2);
    return bytes;
}

}

bool DockProtocol::Fail(std::string message) {
    if (error.empty()) error = std::move(message);
    return false;
}

bool DockProtocol::ReadExactly(uint8_t* data, size_t size) {
    const auto deadline = std::chrono::steady_clock::now() + commandTimeout;
    while (size) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) return Fail("The Newton stopped replying.");
        const auto millis = std::chrono::ceil<std::chrono::milliseconds>(deadline - now).count();
        const auto count = stream.Read(data, size, static_cast<int>(millis));
        if (count <= 0) return Fail(count ? "The Newton disconnected." : "The Newton stopped replying.");
        data += count;
        size -= count;
    }
    return true;
}

bool DockProtocol::Send(uint32_t command, const Bytes& body) {
    if (body.size() > payloadLimit) return Fail("The Dock message is too large.");
    Bytes header{'n', 'e', 'w', 't', 'd', 'o', 'c', 'k'};
    AppendWord(header, command);
    AppendWord(header, uint32_t(body.size()));
    if (!stream.Write(header.data(), header.size())) return Fail("Could not send a Dock command.");
    if (!body.empty() && !stream.Write(body.data(), body.size())) return Fail("Could not send Dock data.");
    const std::array<uint8_t, 3> zero{};
    const auto padding = (4 - body.size() % 4) % 4;
    return !padding || stream.Write(zero.data(), padding) || Fail("Could not finish a Dock command.");
}

bool DockProtocol::Receive(DockMessage& message) {
    std::array<uint8_t, 16> header{};
    if (!ReadExactly(header.data(), header.size())) return false;
    if (ReadWord(header.data()) != Tag("newt") || ReadWord(header.data() + 4) != Tag("dock"))
        return Fail("Invalid Dock message header.");
    const auto length = ReadWord(header.data() + 12);
    if (length > payloadLimit) return Fail("The Newton sent an oversized Dock message.");
    message.command = ReadWord(header.data() + 8);
    message.body.resize(length);
    if (length && !ReadExactly(message.body.data(), length)) return false;
    std::array<uint8_t, 3> padding{};
    return ReadExactly(padding.data(), (4 - length % 4) % 4);
}

bool DockProtocol::Expect(uint32_t command, DockMessage& message) {
    for (int count = 0; count < 8; ++count) {
        if (!Receive(message)) return false;
        if (message.command == command) return true;
        if (message.command == Tag("helo")) continue;
        if (message.command == Tag("dres") && message.body.size() == 4) {
            return Fail("The Newton returned Dock error " +
                        std::to_string(static_cast<int32_t>(ReadWord(message.body.data()))) + ".");
        }
        if (message.command == Tag("disc")) return Fail("The Newton ended the Dock session.");
        return Fail("The Newton sent an unexpected Dock reply.");
    }
    return Fail("The Newton did not complete the Dock command.");
}

bool DockProtocol::Result(int32_t& status) {
    DockMessage message;
    if (!Expect(Tag("dres"), message)) return false;
    if (message.body.size() != 4) return Fail("Invalid Dock result.");
    status = static_cast<int32_t>(ReadWord(message.body.data()));
    return true;
}

bool DockProtocol::Result() {
    int32_t status = 0;
    return Result(status) && (!status || Fail("The Newton returned Dock error " + std::to_string(status) + "."));
}

bool DockProtocol::Open(Mode mode, std::u16string_view password) {
    DockMessage message;
    if (!Expect(Tag("rtdk"), message)) return false;
    if (message.body.size() != 4 || (ReadWord(message.body.data()) != 9 && ReadWord(message.body.data()) != 10))
        return Fail("Unsupported Newton Dock protocol.");
    if (!Send(Tag("dock"), Word(static_cast<uint32_t>(mode))) || !Expect(Tag("name"), message)) return false;
    newtonInfo = std::move(message.body);
    if (newtonInfo.size() < 20 || ReadWord(newtonInfo.data()) < 16 ||
        ReadWord(newtonInfo.data()) > newtonInfo.size() - 4)
        return Fail("Invalid Newton identification.");
    dante = ReadWord(newtonInfo.data() + 16) >= 0x00020000;
    opened = dante ? OpenDante(mode, password) : Send(Tag("stim"), Word(30)) && Result();
    return opened;
}

bool DockProtocol::OpenDante(Mode mode, std::u16string_view password) {
    DockMessage message;
    std::random_device random;
    const uint64_t challenge = (uint64_t(random()) << 32) | random();
    Bytes info;
    AppendWord(info, 10);
    AppendWord(info, 0);
    appendNonce(info, challenge);
    AppendWord(info, static_cast<uint32_t>(mode));
    AppendWord(info, 0);
    const auto app = desktopApplication();
    info.insert(info.end(), app.begin(), app.end());
    if (!Send(Tag("dinf"), info) || !Expect(Tag("ninf"), message)) return false;
    if (message.body.size() < 12 || ReadWord(message.body.data()) != 10)
        return Fail("Unsupported Newton 2.x Dock protocol.");
    const auto guestChallenge = nonce(message.body.data() + 4);
    if (!Send(Tag("wicn"), Word(7)) || !Result() ||
        !Send(Tag("stim"), Word(30)) || !Expect(Tag("pass"), message)) return false;
    const auto key = passwordKey(password);
    if (message.body.size() != 8 || nonce(message.body.data()) != encodeChallenge(challenge, key))
        return Fail("The Newton's Dock password did not match.");
    Bytes answer;
    appendNonce(answer, encodeChallenge(guestChallenge, key));
    return Send(Tag("pass"), answer);
}

bool DockProtocol::Close() {
    if (!opened) return true;
    opened = false;
    return (!dante || Send(Tag("opdn"))) && Send(Tag("disc"));
}

}  // namespace frondNewton
