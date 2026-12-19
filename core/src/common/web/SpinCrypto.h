#pragma once

// Hashes and ciphers for the SPIN TLS link: SHA-1, MD5 (common/md5.cpp), HMAC, RC4 and the
// TLS 1.0 PRF. Small and portable; nothing here is constant time, the link stays in the emulator.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "../md5.h"

namespace frondWeb {

using Bytes = std::vector<uint8_t>;

class Sha1 {
   public:
    static constexpr size_t size = 20;
    static constexpr size_t block = 64;
    Sha1();
    void Update(const uint8_t* data, size_t length);
    std::array<uint8_t, size> Finish();
    static std::array<uint8_t, size> Of(const uint8_t* data, size_t length);

   private:
    void Compress(const uint8_t* chunk);
    uint32_t state[5];
    uint8_t buffer[block];
    uint64_t total{};
};

class Md5 {
   public:
    static constexpr size_t size = 16;
    static constexpr size_t block = 64;
    Md5();
    void Update(const uint8_t* data, size_t length);
    std::array<uint8_t, size> Finish();
    static std::array<uint8_t, size> Of(const uint8_t* data, size_t length);

   private:
    MD5Context context;
};

enum class Hash { md5, sha1 };

// HMAC with MD5 or SHA-1; the result is 16 or 20 bytes.
Bytes Hmac(Hash hash, const uint8_t* key, size_t keyLength, const uint8_t* data, size_t length);

class Rc4 {
   public:
    Rc4() = default;
    Rc4(const uint8_t* key, size_t length);
    void Apply(uint8_t* data, size_t length);

   private:
    uint8_t s[256]{};
    uint8_t i{}, j{};
};

// TLS 1.0 PRF (RFC 2246 5): P_MD5 over the first half of the secret xor P_SHA1 over the second.
Bytes Tls10Prf(const Bytes& secret, std::string_view label, const Bytes& seed, size_t length);

}  // namespace frondWeb
