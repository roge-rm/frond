#include "SpinCrypto.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace frondWeb {

namespace {
uint32_t Rotate(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
}  // namespace

Sha1::Sha1() : state{0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0} {}

void Sha1::Compress(const uint8_t* chunk) {
    uint32_t w[80];
    for (int t = 0; t < 16; ++t)
        w[t] = uint32_t(chunk[4 * t]) << 24 | uint32_t(chunk[4 * t + 1]) << 16 |
               uint32_t(chunk[4 * t + 2]) << 8 | chunk[4 * t + 3];
    for (int t = 16; t < 80; ++t) w[t] = Rotate(w[t - 3] ^ w[t - 8] ^ w[t - 14] ^ w[t - 16], 1);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int t = 0; t < 80; ++t) {
        uint32_t f, k;
        if (t < 20) f = (b & c) | (~b & d), k = 0x5a827999;
        else if (t < 40) f = b ^ c ^ d, k = 0x6ed9eba1;
        else if (t < 60) f = (b & c) | (b & d) | (c & d), k = 0x8f1bbcdc;
        else f = b ^ c ^ d, k = 0xca62c1d6;
        const uint32_t next = Rotate(a, 5) + f + e + k + w[t];
        e = d;
        d = c;
        c = Rotate(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void Sha1::Update(const uint8_t* data, size_t length) {
    size_t used = total % block;
    total += length;
    while (length) {
        const size_t take = std::min(length, block - used);
        std::memcpy(buffer + used, data, take);
        used += take;
        data += take;
        length -= take;
        if (used == block) {
            Compress(buffer);
            used = 0;
        }
    }
}

std::array<uint8_t, Sha1::size> Sha1::Finish() {
    const uint64_t bits = total * 8;
    const uint8_t pad = 0x80;
    Update(&pad, 1);
    const uint8_t zero = 0;
    while (total % block != block - 8) Update(&zero, 1);
    uint8_t length[8];
    for (int i = 0; i < 8; ++i) length[i] = uint8_t(bits >> (56 - 8 * i));
    Update(length, 8);
    std::array<uint8_t, size> out;
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j) out[4 * i + j] = uint8_t(state[i] >> (24 - 8 * j));
    return out;
}

std::array<uint8_t, Sha1::size> Sha1::Of(const uint8_t* data, size_t length) {
    Sha1 hash;
    hash.Update(data, length);
    return hash.Finish();
}

Md5::Md5() { md5Init(&context); }

void Md5::Update(const uint8_t* data, size_t length) {
    md5Update(&context, const_cast<uint8_t*>(data), length);
}

std::array<uint8_t, Md5::size> Md5::Finish() {
    md5Finalize(&context);
    std::array<uint8_t, size> out;
    std::memcpy(out.data(), context.digest, size);
    return out;
}

std::array<uint8_t, Md5::size> Md5::Of(const uint8_t* data, size_t length) {
    Md5 hash;
    hash.Update(data, length);
    return hash.Finish();
}

namespace {
template <typename H>
Bytes HmacWith(const uint8_t* key, size_t keyLength, const uint8_t* data, size_t length) {
    uint8_t pad[H::block] = {};
    if (keyLength > H::block) {
        const auto digest = H::Of(key, keyLength);
        std::memcpy(pad, digest.data(), digest.size());
    } else {
        std::memcpy(pad, key, keyLength);
    }
    for (auto& byte : pad) byte ^= 0x36;
    H inner;
    inner.Update(pad, sizeof(pad));
    inner.Update(data, length);
    const auto innerDigest = inner.Finish();
    for (auto& byte : pad) byte ^= 0x36 ^ 0x5c;
    H outer;
    outer.Update(pad, sizeof(pad));
    outer.Update(innerDigest.data(), innerDigest.size());
    const auto digest = outer.Finish();
    return Bytes(digest.begin(), digest.end());
}

// P_hash from RFC 2246 5.
Bytes PHash(Hash hash, const uint8_t* secret, size_t secretLength, const Bytes& seed, size_t length) {
    Bytes out;
    Bytes a = Hmac(hash, secret, secretLength, seed.data(), seed.size());
    while (out.size() < length) {
        Bytes input = a;
        input.insert(input.end(), seed.begin(), seed.end());
        const auto block = Hmac(hash, secret, secretLength, input.data(), input.size());
        out.insert(out.end(), block.begin(), block.end());
        a = Hmac(hash, secret, secretLength, a.data(), a.size());
    }
    out.resize(length);
    return out;
}
}  // namespace

Bytes Hmac(Hash hash, const uint8_t* key, size_t keyLength, const uint8_t* data, size_t length) {
    return hash == Hash::md5 ? HmacWith<Md5>(key, keyLength, data, length)
                             : HmacWith<Sha1>(key, keyLength, data, length);
}

Rc4::Rc4(const uint8_t* key, size_t length) {
    for (int n = 0; n < 256; ++n) s[n] = uint8_t(n);
    uint8_t k = 0;
    for (int n = 0; n < 256; ++n) {
        k = uint8_t(k + s[n] + key[n % length]);
        std::swap(s[n], s[k]);
    }
}

void Rc4::Apply(uint8_t* data, size_t length) {
    for (size_t n = 0; n < length; ++n) {
        i = uint8_t(i + 1);
        j = uint8_t(j + s[i]);
        std::swap(s[i], s[j]);
        data[n] ^= s[uint8_t(s[i] + s[j])];
    }
}

Bytes Tls10Prf(const Bytes& secret, std::string_view label, const Bytes& seed, size_t length) {
    Bytes labelSeed(label.begin(), label.end());
    labelSeed.insert(labelSeed.end(), seed.begin(), seed.end());
    const size_t half = (secret.size() + 1) / 2;
    auto out = PHash(Hash::md5, secret.data(), half, labelSeed, length);
    const auto sha = PHash(Hash::sha1, secret.data() + secret.size() - half, half, labelSeed, length);
    for (size_t n = 0; n < length; ++n) out[n] ^= sha[n];
    return out;
}

}  // namespace frondWeb
