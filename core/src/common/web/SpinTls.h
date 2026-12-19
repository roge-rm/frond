#pragma once

// Server side of Blazer 2's TLS 1.0 link to the SPIN proxy (Certicom SSL Plus on the guest).
// One suite, 0x0048 from draft-ietf-tls-ecc-01: static ECDH on K-163 (the leaf's key), RC4-128
// and HMAC-SHA1. The premaster secret is SHA-1 of the shared point's 21-byte x. No session
// resumption: every connection gets a full handshake with an empty session id.
// One object per TCP connection, used on the core thread only.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "K163.h"
#include "SpinCrypto.h"

namespace frondWeb {

class SpinTls {
   public:
    struct Identity {
        k163::Scalar key{};                       // the leaf's private key
        std::vector<std::vector<uint8_t>> chain;  // leaf first, DER
    };

    SpinTls(Identity identity, k163::Random random);

    // Bytes from the client. False once the link has failed (bad record, MAC or Finished);
    // a fatal alert is queued for the client then.
    bool Input(const uint8_t* data, size_t size);
    // Records to send to the client.
    std::string TakeOutput();
    // Decrypted application data from the client.
    std::string TakePlain();
    // Encrypts application data for the client, split into records.
    void Send(const std::string& plain);

    bool Established() const { return state == State::open; }
    bool Failed() const { return state == State::failed; }
    // The client sent close_notify.
    bool Closed() const { return state == State::closed; }

    static constexpr uint16_t suite = 0x0048;
    // Record size for replies, as tried with Blazer 2.1.4.
    static constexpr size_t recordLimit = 4000;

   private:
    enum class State { hello, keyExchange, changeCipher, finished, open, closed, failed };
    enum : uint8_t { changeCipherSpec = 20, alert = 21, handshake = 22, applicationData = 23 };

    void Fail(uint8_t description);
    bool Record(uint8_t type, Bytes body);
    bool Handshake(uint8_t type, const Bytes& message);
    bool ClientHello(const Bytes& body);
    bool ClientKeyExchange(const Bytes& body);
    bool Finished(const Bytes& body);
    void Write(uint8_t type, const Bytes& body);
    Bytes VerifyData(const char* label) const;

    Identity identity;
    k163::Random random;
    State state{State::hello};
    std::string input, output, plain;
    Bytes handshakeBuffer;   // handshake bytes not yet a whole message
    Bytes transcript;        // every handshake message so far, for Finished
    Bytes clientRandom, serverRandom, master;
    Bytes clientMac, serverMac;
    Rc4 clientCipher, serverCipher;
    bool clientEncrypted{false}, serverEncrypted{false};
    uint64_t clientSequence{0}, serverSequence{0};
};

}  // namespace frondWeb
