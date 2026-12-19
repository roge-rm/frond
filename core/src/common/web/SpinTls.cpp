#include "SpinTls.h"

#include <algorithm>
#include <utility>

namespace frondWeb {

namespace {
constexpr uint8_t versionMajor = 3, versionMinor = 1;
constexpr size_t recordMax = 16384 + 2048;

// TLS alert descriptions.
constexpr uint8_t unexpectedMessage = 10, badRecordMac = 20, handshakeFailure = 40, decodeError = 50,
                  decryptError = 51;

void Put24(Bytes& out, size_t value) {
    out.push_back(uint8_t(value >> 16));
    out.push_back(uint8_t(value >> 8));
    out.push_back(uint8_t(value));
}

Bytes Message(uint8_t type, const Bytes& body) {
    Bytes out{type};
    Put24(out, body.size());
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

Bytes MacInput(uint64_t sequence, uint8_t type, uint8_t major, uint8_t minor, const uint8_t* data, size_t size) {
    Bytes out;
    for (int i = 7; i >= 0; --i) out.push_back(uint8_t(sequence >> (8 * i)));
    out.push_back(type);
    out.push_back(major);
    out.push_back(minor);
    out.push_back(uint8_t(size >> 8));
    out.push_back(uint8_t(size));
    out.insert(out.end(), data, data + size);
    return out;
}
}  // namespace

SpinTls::SpinTls(Identity identity, k163::Random random) : identity(std::move(identity)), random(std::move(random)) {}

std::string SpinTls::TakeOutput() { return std::exchange(output, {}); }
std::string SpinTls::TakePlain() { return std::exchange(plain, {}); }

void SpinTls::Fail(uint8_t description) {
    if (state == State::failed) return;
    Write(alert, {2, description});
    state = State::failed;
}

void SpinTls::Write(uint8_t type, const Bytes& body) {
    Bytes data = body;
    if (serverEncrypted) {
        const auto mac = MacInput(serverSequence++, type, versionMajor, versionMinor, data.data(), data.size());
        const auto digest = Hmac(Hash::sha1, serverMac.data(), serverMac.size(), mac.data(), mac.size());
        data.insert(data.end(), digest.begin(), digest.end());
        serverCipher.Apply(data.data(), data.size());
    }
    output.push_back(char(type));
    output.push_back(char(versionMajor));
    output.push_back(char(versionMinor));
    output.push_back(char(data.size() >> 8));
    output.push_back(char(data.size()));
    output.append(data.begin(), data.end());
}

void SpinTls::Send(const std::string& text) {
    if (state != State::open) return;
    for (size_t at = 0; at < text.size(); at += recordLimit) {
        const auto end = std::min(text.size(), at + recordLimit);
        Write(applicationData, Bytes(text.begin() + at, text.begin() + end));
    }
}

bool SpinTls::Input(const uint8_t* data, size_t size) {
    if (state == State::failed) return false;
    input.append(reinterpret_cast<const char*>(data), size);
    while (input.size() >= 5 && state != State::failed) {
        const auto* head = reinterpret_cast<const uint8_t*>(input.data());
        const size_t length = size_t(head[3]) << 8 | head[4];
        if (head[1] != versionMajor || length > recordMax) {
            Fail(decodeError);
            break;
        }
        if (input.size() < 5 + length) break;
        const uint8_t type = head[0], major = head[1], minor = head[2];
        Bytes body(head + 5, head + 5 + length);
        input.erase(0, 5 + length);
        if (clientEncrypted) {
            clientCipher.Apply(body.data(), body.size());
            if (body.size() < Sha1::size) {
                Fail(badRecordMac);
                break;
            }
            const size_t content = body.size() - Sha1::size;
            const auto mac = MacInput(clientSequence++, type, major, minor, body.data(), content);
            const auto digest = Hmac(Hash::sha1, clientMac.data(), clientMac.size(), mac.data(), mac.size());
            if (!std::equal(digest.begin(), digest.end(), body.begin() + content)) {
                Fail(badRecordMac);
                break;
            }
            body.resize(content);
        }
        if (!Record(type, std::move(body))) break;
    }
    return state != State::failed;
}

bool SpinTls::Record(uint8_t type, Bytes body) {
    switch (type) {
        case handshake:
            handshakeBuffer.insert(handshakeBuffer.end(), body.begin(), body.end());
            while (handshakeBuffer.size() >= 4) {
                const size_t length = size_t(handshakeBuffer[1]) << 16 | size_t(handshakeBuffer[2]) << 8 |
                                      handshakeBuffer[3];
                if (length > recordMax) {
                    Fail(decodeError);
                    return false;
                }
                if (handshakeBuffer.size() < 4 + length) break;
                const Bytes message(handshakeBuffer.begin(), handshakeBuffer.begin() + 4 + length);
                handshakeBuffer.erase(handshakeBuffer.begin(), handshakeBuffer.begin() + 4 + length);
                if (!Handshake(message[0], message)) return false;
            }
            return true;
        case changeCipherSpec:
            if (state != State::changeCipher || body.size() != 1 || body[0] != 1) {
                Fail(unexpectedMessage);
                return false;
            }
            clientEncrypted = true;
            clientSequence = 0;
            state = State::finished;
            return true;
        case alert:
            if (body.size() >= 2 && body[1] == 0) {
                state = State::closed;
                return false;
            }
            if (body.size() >= 1 && body[0] == 2) {
                state = State::failed;
                return false;
            }
            return true;
        case applicationData:
            if (state != State::open) {
                Fail(unexpectedMessage);
                return false;
            }
            plain.append(body.begin(), body.end());
            return true;
        default:
            Fail(unexpectedMessage);
            return false;
    }
}

bool SpinTls::Handshake(uint8_t type, const Bytes& message) {
    const Bytes body(message.begin() + 4, message.end());
    if (state == State::hello && type == 1) {
        transcript.insert(transcript.end(), message.begin(), message.end());
        return ClientHello(body);
    }
    if (state == State::keyExchange && type == 16) {
        transcript.insert(transcript.end(), message.begin(), message.end());
        return ClientKeyExchange(body);
    }
    if (state == State::finished && type == 20) {
        if (!Finished(body)) return false;
        transcript.insert(transcript.end(), message.begin(), message.end());
        Write(changeCipherSpec, {1});
        serverEncrypted = true;
        serverSequence = 0;
        Write(handshake, Message(20, VerifyData("server finished")));
        state = State::open;
        return true;
    }
    Fail(unexpectedMessage);
    return false;
}

bool SpinTls::ClientHello(const Bytes& body) {
    // version, random, session id, cipher suites, compression methods; extensions ignored.
    size_t at = 2 + 32;
    if (body.size() < at + 1) return Fail(decodeError), false;
    clientRandom.assign(body.begin() + 2, body.begin() + 34);
    at += 1 + body[at];
    if (body.size() < at + 2) return Fail(decodeError), false;
    const size_t suitesLength = size_t(body[at]) << 8 | body[at + 1];
    at += 2;
    if (body.size() < at + suitesLength || suitesLength % 2) return Fail(decodeError), false;
    bool offered = false;
    for (size_t i = 0; i < suitesLength; i += 2)
        offered |= (uint16_t(body[at + i]) << 8 | body[at + i + 1]) == suite;
    if (!offered) return Fail(handshakeFailure), false;

    serverRandom.resize(32);
    random(serverRandom.data(), serverRandom.size());
    Bytes hello{versionMajor, versionMinor};
    hello.insert(hello.end(), serverRandom.begin(), serverRandom.end());
    hello.insert(hello.end(), {0x00, uint8_t(suite >> 8), uint8_t(suite), 0x00});
    Bytes certificates;
    for (const auto& cert : identity.chain) {
        Put24(certificates, cert.size());
        certificates.insert(certificates.end(), cert.begin(), cert.end());
    }
    Bytes certificateBody;
    Put24(certificateBody, certificates.size());
    certificateBody.insert(certificateBody.end(), certificates.begin(), certificates.end());

    Bytes flight = Message(2, hello);
    const auto certificate = Message(11, certificateBody);
    flight.insert(flight.end(), certificate.begin(), certificate.end());
    const auto done = Message(14, {});
    flight.insert(flight.end(), done.begin(), done.end());
    transcript.insert(transcript.end(), flight.begin(), flight.end());
    Write(handshake, flight);
    state = State::keyExchange;
    return true;
}

bool SpinTls::ClientKeyExchange(const Bytes& body) {
    // The client's point, with a 2-byte length (Blazer) or the draft's 1-byte one.
    const uint8_t* point = body.data();
    size_t size = body.size();
    if (size >= 2 && (size_t(body[0]) << 8 | body[1]) == size - 2) point += 2, size -= 2;
    else if (size >= 1 && body[0] == size - 1) point += 1, size -= 1;
    std::array<uint8_t, 21> x;
    if (!k163::SharedX(identity.key, point, size, x)) return Fail(handshakeFailure), false;
    const auto premasterHash = Sha1::Of(x.data(), x.size());
    const Bytes premaster(premasterHash.begin(), premasterHash.end());

    Bytes seed = clientRandom;
    seed.insert(seed.end(), serverRandom.begin(), serverRandom.end());
    master = Tls10Prf(premaster, "master secret", seed, 48);
    Bytes expansionSeed = serverRandom;
    expansionSeed.insert(expansionSeed.end(), clientRandom.begin(), clientRandom.end());
    const auto keys = Tls10Prf(master, "key expansion", expansionSeed, 2 * 20 + 2 * 16);
    clientMac.assign(keys.begin(), keys.begin() + 20);
    serverMac.assign(keys.begin() + 20, keys.begin() + 40);
    clientCipher = Rc4(keys.data() + 40, 16);
    serverCipher = Rc4(keys.data() + 56, 16);
    state = State::changeCipher;
    return true;
}

Bytes SpinTls::VerifyData(const char* label) const {
    const auto md5 = Md5::Of(transcript.data(), transcript.size());
    const auto sha = Sha1::Of(transcript.data(), transcript.size());
    Bytes seed(md5.begin(), md5.end());
    seed.insert(seed.end(), sha.begin(), sha.end());
    return Tls10Prf(master, label, seed, 12);
}

bool SpinTls::Finished(const Bytes& body) {
    if (body != VerifyData("client finished")) return Fail(decryptError), false;
    return true;
}

}  // namespace frondWeb
