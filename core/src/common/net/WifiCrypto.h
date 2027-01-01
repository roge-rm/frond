#pragma once

#include <algorithm>
#include <dynarmic/common/crypto/aes.h>

#include "../web/SpinCrypto.h"

// Simulated Wi-Fi only. The password is public and the guest clock is repeatable.
namespace frondNet::wifi {
using frondWeb::Bytes;
using frondWeb::Hash;
using frondWeb::Hmac;
namespace aes = Dynarmic::Common::Crypto::AES;

inline Bytes Pmk(std::string_view password, std::string_view ssid) {
    const auto key = reinterpret_cast<const uint8_t*>(password.data());
    Bytes salt(ssid.begin(), ssid.end()), result;
    salt.resize(salt.size() + 4);
    for (unsigned block = 1; block <= 2; ++block) {
        salt.back() = block;
        Bytes u = Hmac(Hash::sha1, key, password.size(), salt.data(), salt.size());
        auto sum = u;
        for (unsigned n = 1; n < 4096; ++n) {
            u = Hmac(Hash::sha1, key, password.size(), u.data(), u.size());
            for (size_t i = 0; i < sum.size(); ++i) sum[i] ^= u[i];
        }
        result.insert(result.end(), sum.begin(), sum.end());
    }
    result.resize(32);
    return result;
}

inline Bytes Prf(const Bytes& key, std::string_view label, const Bytes& data, size_t length) {
    Bytes in(label.begin(), label.end()), result;
    in.push_back(0);
    in.insert(in.end(), data.begin(), data.end());
    in.push_back(0);
    while (result.size() < length) {
        auto hash = Hmac(Hash::sha1, key.data(), key.size(), in.data(), in.size());
        result.insert(result.end(), hash.begin(), hash.end());
        ++in.back();
    }
    result.resize(length);
    return result;
}

// Dynarmic supplies the AES round functions. Only forward AES is needed for key wrap.
inline aes::State Encrypt(aes::State key, aes::State state) {
    constexpr uint8_t constants[]{1, 2, 4, 8, 16, 32, 64, 128, 27, 54};
    auto add = [&] {
        for (unsigned i = 0; i < 16; ++i) state[i] ^= key[i];
    };
    add();
    for (auto rc : constants) {
        aes::State tmp, column;
        // Repeat the rotated last column so ShiftRows leaves it in place.
        for (unsigned i = 0; i < 16; ++i) tmp[i] = key[12 + (i + 1) % 4];
        aes::EncryptSingleRound(column, tmp);
        key[0] ^= rc;
        for (unsigned i = 0; i < 16; ++i) key[i] ^= i < 4 ? column[i] : key[i - 4];
        aes::EncryptSingleRound(tmp, state);
        if (rc == 54)
            state = tmp;
        else
            aes::MixColumns(state, tmp);
        add();
    }
    return state;
}

// RFC 3394. The caller pads the EAPOL key data first.
inline Bytes Wrap(const aes::State& kek, const Bytes& data) {
    if (data.size() < 16 || data.size() % 8) return {};
    Bytes out(8, 0xa6);
    out.insert(out.end(), data.begin(), data.end());
    uint64_t t = 0;
    for (int round = 0; round < 6; ++round) {
        for (size_t pos = 8; pos < out.size(); pos += 8) {
            aes::State block;
            std::copy_n(out.begin(), 8, block.begin());
            std::copy_n(out.begin() + pos, 8, block.begin() + 8);
            block = Encrypt(kek, block);
            ++t;
            for (unsigned i = 0; i < 8; ++i) out[7 - i] = block[7 - i] ^ (t >> (8 * i));
            std::copy_n(block.begin() + 8, 8, out.begin() + pos);
        }
    }
    return out;
}
}  // namespace frondNet::wifi
