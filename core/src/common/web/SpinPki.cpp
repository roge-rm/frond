#include "SpinPki.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string_view>

#include "../sync/Sha256.h"
#include "SpinCrypto.h"

namespace frondWeb {

namespace {

using Bytes = std::vector<uint8_t>;

Bytes Tlv(uint8_t tag, const Bytes& body) {
    Bytes out{tag};
    if (body.size() < 0x80) {
        out.push_back(uint8_t(body.size()));
    } else if (body.size() < 0x100) {
        out.push_back(0x81);
        out.push_back(uint8_t(body.size()));
    } else {
        out.push_back(0x82);
        out.push_back(uint8_t(body.size() >> 8));
        out.push_back(uint8_t(body.size()));
    }
    out.insert(out.end(), body.begin(), body.end());
    return out;
}

Bytes Join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const auto& part : parts) out.insert(out.end(), part.begin(), part.end());
    return out;
}

Bytes Text(std::string_view text) { return Bytes(text.begin(), text.end()); }

// ecdsa-with-SHA1 with a NULL parameter, as in Blazer's root.
Bytes Algorithm() { return Tlv(0x30, Join({Tlv(0x06, {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x04, 0x01}), {0x05, 0x00}})); }

Bytes Name(std::string_view commonName) {
    return Tlv(0x30, Tlv(0x31, Tlv(0x30, Join({Tlv(0x06, {0x55, 0x04, 0x03}), Tlv(0x13, Text(commonName))}))));
}

Bytes PublicKey(const k163::Scalar& key) {
    const auto point = k163::Compress(k163::Multiply(key, k163::Generator()));
    Bytes bits{0x00};
    bits.insert(bits.end(), point.begin(), point.end());
    // id-ecPublicKey, sect163k1
    return Tlv(0x30, Join({Tlv(0x30, Join({Tlv(0x06, {0x2a, 0x86, 0x48, 0xce, 0x3d, 0x02, 0x01}),
                                           Tlv(0x06, {0x2b, 0x81, 0x04, 0x00, 0x01})})),
                           Tlv(0x03, bits)}));
}

Bytes Tbs(int serial, std::string_view issuer, std::string_view subject, const k163::Scalar& key,
          const Bytes& extensions) {
    return Tlv(0x30, Join({Tlv(0xa0, Tlv(0x02, {0x02})), Tlv(0x02, {uint8_t(serial)}), Algorithm(), Name(issuer),
                           Tlv(0x30, Join({Tlv(0x17, Text("000922040000Z")), Tlv(0x17, Text("491231235959Z"))})),
                           Name(subject), PublicKey(key), Tlv(0xa3, Tlv(0x30, extensions))}));
}

Bytes Signed(const Bytes& tbs, const k163::Scalar& signer, const k163::Random& random, size_t wantSize) {
    const auto digest = Sha1::Of(tbs.data(), tbs.size());
    for (;;) {
        k163::Scalar r, s;
        if (!k163::Sign(signer, digest.data(), k163::RandomScalar(random), r, s)) continue;
        Bytes bits{0x00};
        const auto signature = k163::SignatureDer(r, s);
        // r and s are 21 bytes long unless their top bytes are 0, about one time in four each.
        // Blazer refuses the handshake when the leaf's are shorter, and the root has to keep the
        // original's length, so both are signed again until r and s are full length.
        if (signature.size() != 2 + 2 * (2 + 21)) continue;
        bits.insert(bits.end(), signature.begin(), signature.end());
        auto cert = Tlv(0x30, Join({tbs, Algorithm(), Tlv(0x03, bits)}));
        if (!wantSize || cert.size() == wantSize) return cert;
    }
}

constexpr std::string_view rootName = "Certicom A";
// SHA-256 of Blazer's 248-byte "Certicom A" root, the same in the Treo 180, 270 and 300 ROMs.
constexpr std::string_view certicomA = "b1b38b6ec5064e6759f7ae1e9129050e1dc03ebb5a5f612e4c5167981b7120e7";
// The root's first bytes: SEQUENCE 245, TBS SEQUENCE 178, version 3, serial 1.
constexpr uint8_t rootHead[] = {0x30, 0x81, 0xf5, 0x30, 0x81, 0xb2, 0xa0, 0x03, 0x02, 0x01, 0x02, 0x02, 0x01, 0x01};

}  // namespace

void SpinPki::SystemRandom(uint8_t* data, size_t size) {
    static std::mutex lock;
    static std::random_device device;
    std::lock_guard<std::mutex> guard(lock);
    for (size_t i = 0; i < size; i += 4) {
        const uint32_t word = device();
        for (size_t j = 0; j < 4 && i + j < size; ++j) data[i + j] = uint8_t(word >> (8 * j));
    }
}

namespace {

constexpr const char* defaultHost = "spin.handspring.com";

// keyUsage critical digitalSignature and keyAgreement.
Bytes MakeLeaf(const k163::Scalar& rootKey, const k163::Scalar& leafKey, const std::string& host,
               const k163::Random& random) {
    const Bytes leafExtensions =
        Tlv(0x30, Join({Tlv(0x06, {0x55, 0x1d, 0x0f}), {0x01, 0x01, 0xff}, Tlv(0x04, {0x03, 0x02, 0x03, 0x88})}));
    return Signed(Tbs(2, rootName, host, leafKey, leafExtensions), rootKey, random, 0);
}

}  // namespace

SpinPki SpinPki::Make(const k163::Scalar& rootKey, const k163::Scalar& leafKey, const std::string& host,
                      const k163::Random& random) {
    SpinPki pki;
    pki.rootKey = rootKey;
    pki.leafKey = leafKey;
    // keyUsage keyCertSign and cRLSign, basicConstraints critical CA.
    const Bytes rootExtensions =
        Join({Tlv(0x30, Join({Tlv(0x06, {0x55, 0x1d, 0x0f}), Tlv(0x04, {0x03, 0x02, 0x01, 0x06})})),
              Tlv(0x30, Join({Tlv(0x06, {0x55, 0x1d, 0x13}), {0x01, 0x01, 0xff}, Tlv(0x04, {0x30, 0x03, 0x01, 0x01, 0xff})}))});
    pki.root = Signed(Tbs(1, rootName, rootName, rootKey, rootExtensions), rootKey, random, rootSize);
    pki.leaf = MakeLeaf(rootKey, leafKey, host, random);
    return pki;
}

const std::vector<uint8_t>& SpinPki::Leaf(const std::string& host) {
    const auto& pki = Get();
    if (host == defaultHost) return pki.leaf;
    static std::mutex lock;
    static std::map<std::string, Bytes> leaves;
    std::lock_guard<std::mutex> hold(lock);
    auto found = leaves.find(host);
    if (found == leaves.end())
        found = leaves.emplace(host, MakeLeaf(pki.rootKey, pki.leafKey, host, SystemRandom)).first;
    return found->second;
}

const SpinPki& SpinPki::Get() {
    static const SpinPki pki = [] {
        const k163::Random random = SystemRandom;
        const auto rootKey = k163::RandomScalar(random);
        const auto leafKey = k163::RandomScalar(random);
        return Make(rootKey, leafKey, defaultHost, random);
    }();
    return pki;
}

int SpinPki::SwapTrustAnchor(uint8_t* image, size_t size, const std::vector<uint8_t>& root) {
    if (root.size() != rootSize || size < rootSize) return 0;
    int swapped = 0;
    uint8_t* end = image + size;
    for (uint8_t* at = image; (at = std::search(at, end, std::begin(rootHead), std::end(rootHead))) != end; ++at) {
        if (size_t(end - at) < rootSize) break;
        if (frondSync::Sha256Hex(at, rootSize) != certicomA) continue;
        std::memcpy(at, root.data(), rootSize);
        ++swapped;
    }
    return swapped;
}

int SpinPki::SwapTrustAnchor(uint8_t* image, size_t size) {
    return SwapTrustAnchor(image, size, Get().root);
}

}  // namespace frondWeb
