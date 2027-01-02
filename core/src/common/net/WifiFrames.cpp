#include "WifiFrames.h"
#include "WifiCrypto.h"
#include "WifiAuthenticator.h"

namespace frondNet::wifi {
namespace {
using Block = aes::State;
uint16_t le16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t le32(const uint8_t* p) { return le16(p) | (uint32_t(le16(p+2)) << 16); }
void append(Frame& out, uint32_t n) {
    for (unsigned i = 0; i != 4; ++i) out.push_back(n >> (8*i));
}
uint32_t icv(const Frame& data) {
    uint32_t n = ~0u;
    for (auto b : data) {
        n ^= b;
        for (unsigned i = 0; i < 8; ++i) n = (n >> 1) ^ ((n & 1) ? 0xedb88320u : 0);
    }
    return ~n;
}

Frame michael(const Frame& frame, const Frame& data, const uint8_t* key) {
    uint32_t l = le32(key), r = le32(key+4);
    Frame bytes;
    for (unsigned pos : (frame[1] & 1) ? std::array<unsigned,2>{16,10} : std::array<unsigned,2>{4,16})
        bytes.insert(bytes.end(), frame.begin()+pos, frame.begin()+pos+6);
    append(bytes, (frame[0] & 128) ? frame[24] & 15 : 0);
    bytes.insert(bytes.end(), data.begin(), data.end());
    bytes.push_back(0x5a);
    while (bytes.size()%4) bytes.push_back(0);
    append(bytes, 0);
    for (size_t i = 0; i < bytes.size(); i += 4) {
        l ^= le32(bytes.data()+i);
        r ^= (l << 17) | (l >> 15);
        l += r;
        r ^= ((l & 0xff00ff00) >> 8) | ((l & 0x00ff00ff) << 8);
        l += r;
        r ^= (l << 3) | (l >> 29);
        l += r;
        r ^= (l >> 2) | (l << 30);
        l += r;
    }
    Frame out;
    append(out,l);
    append(out,r);
    return out;
}

uint16_t swap(uint16_t x) { return (x << 8) | (x >> 8); }
uint16_t sub(uint16_t x) {
    static const auto table = [] {
        std::array<uint16_t,256> t{};
        for (unsigned i = 0; i < t.size(); ++i) {
            Block input{}, output;
            input[0] = i;
            aes::EncryptSingleRound(output,input);
            uint8_t b = output[0], twice = (b << 1) ^ ((b & 128) ? 0x1b : 0);
            t[i] = (twice << 8) | (twice ^ b);
        }
        return t;
    }();
    return table[x & 255] ^ swap(table[x >> 8]);
}
uint16_t rotate(uint16_t x) { return (x >> 1) | (x << 15); }

Frame tkip(const uint8_t* key, const uint8_t* address, const uint8_t* iv) {
    uint16_t p[6]{le16(iv+4), le16(iv+6), le16(address), le16(address+2), le16(address+4)};
    for (unsigned i = 0; i < 8; ++i) {
        for (unsigned j = 0; j < 5; ++j)
            p[j] += sub(p[(j+4)%5] ^ le16(key + (j%4)*4 + (i%2)*2));
        p[4] += i;
    }
    p[5] = p[4] + (iv[0] << 8) + iv[2];
    for (unsigned j = 0; j < 6; ++j) p[j] += sub(p[(j+5)%6] ^ le16(key+2*j));
    p[0] += rotate(p[5] ^ le16(key+12));
    p[1] += rotate(p[0] ^ le16(key+14));
    for (unsigned j = 2; j < 6; ++j) p[j] += rotate(p[j-1]);
    Frame result{iv[0],iv[1],iv[2],uint8_t((p[5]^le16(key)) >> 1)};
    for (auto x : p) {
        result.push_back(x);
        result.push_back(x >> 8);
    }
    return result;
}

// CCMP uses an eight-byte tag and a two-byte length.
bool ccmp(const Frame& f, Frame& body, const uint8_t* key, uint64_t pn, bool receive) {
    if (receive && body.size() < 8) return false;
    const size_t n = body.size() - (receive ? 8 : 0);
    Block k{}, counter{};
    std::copy_n(key,16,k.begin());
    counter[0] = 1;
    if (f[0] & 128) counter[1] = f[24] & 15;
    std::copy_n(f.begin()+10,6,counter.begin()+2);
    for (unsigned i = 0; i < 6; ++i) counter[13-i] = pn >> (8*i);
    auto tag = Encrypt(k,counter);
    Block mac = counter;
    mac[0] = 0x59;
    mac[14] = n >> 8;
    mac[15] = n;
    mac = Encrypt(k,mac);
    Frame aad{0,uint8_t((f[0]&128) ? 24 : 22),uint8_t(f[0]&0x8f),uint8_t(f[1]&0xc7)};
    aad.insert(aad.end(), f.begin()+4, f.begin()+22);
    aad.push_back(f[22] & 15);
    aad.push_back(0);
    if (f[0]&128) aad.push_back(counter[1]);
    for (size_t at = 0; at < aad.size(); at += 16) {
        for (unsigned i = 0; i < 16 && at+i < aad.size(); ++i) mac[i] ^= aad[at+i];
        mac = Encrypt(k,mac);
    }
    for (size_t at = 0; at < n; at += 16) {
        const auto number = at/16+1;
        counter[14] = number >> 8;
        counter[15] = number;
        auto stream = Encrypt(k,counter);
        for (unsigned i = 0; i < 16 && at+i < n; ++i) {
            if (receive) body[at+i] ^= stream[i];
            mac[i] ^= body[at+i];
            if (!receive) body[at+i] ^= stream[i];
        }
        mac = Encrypt(k,mac);
    }
    for (unsigned i = 0; i < 8; ++i) tag[i] ^= mac[i];
    if (receive) {
        if (!std::equal(tag.begin(), tag.begin()+8, body.begin()+n)) return false;
        body.resize(n);
    } else body.insert(body.end(),tag.begin(),tag.begin()+8);
    return true;
}

bool crypt(Frame& f, const uint8_t* key, unsigned length, unsigned index, uint64_t& pn, bool receive,
           bool* michaelFailure = nullptr) {
    if (!key || (length != 5 && length != 16 && length != 32) || f.size() < 24 || f.size() > 2400) return false;
    const bool wep = length == 5, aesKey = length == 16;
    const unsigned header = (f[0]&128) ? 26 : 24;
    const unsigned prefix = wep ? 4 : 8;
    if (f.size() < header + (receive ? prefix : 0)) return false;
    Frame iv(prefix);
    uint64_t number = pn;
    if (receive) {
        std::copy_n(f.begin()+header,prefix,iv.begin());
        if (!(f[1] & 64) || (iv[3] >> 6) != index || bool(iv[3]&32) == wep) return false;
        if (!wep) {
            number = (uint64_t(le32(iv.data()+4)) << 16) | (aesKey ? le16(iv.data()) : (iv[0]<<8) | iv[2]);
            if (number <= pn) return false;
        }
    } else {
        if (number >= (uint64_t{1} << 48)) return false;
        iv[0] = wep ? number >> 16 : aesKey ? number : number >> 8;
        iv[1] = length == 32 ? (iv[0] | 0x20) & 0x7f : number >> 8;
        iv[2] = aesKey ? 0 : number;
        iv[3] = (index << 6) | (wep ? 0 : 32);
        for (unsigned i = 4; i < prefix; ++i) iv[i] = number >> (8*(i-2));
        f[1] |= 64;
    }
    Frame body(f.begin()+header+(receive ? prefix : 0),f.end());
    if (aesKey) {
        if (!ccmp(f,body,key,number,receive)) return false;
    } else {
        auto rc = wep ? Frame(iv.begin(),iv.begin()+3) : tkip(key,f.data()+10,iv.data());
        if (wep) rc.insert(rc.end(),key,key+length);
        const auto* mic = wep ? nullptr : key + ((f[1]&1) ? 24 : 16);
        if (!receive) {
            if (mic) {
                auto tag = michael(f,body,mic);
                body.insert(body.end(),tag.begin(),tag.end());
            }
            append(body,icv(body));
        }
        frondWeb::Rc4 cipher(rc.data(),rc.size());
        cipher.Apply(body.data(),body.size());
        if (receive) {
            if (body.size() < (wep ? 4u : 12u)) return false;
            const auto check = le32(body.data()+body.size()-4);
            body.resize(body.size()-4);
            if (icv(body) != check) return false;
            if (mic) {
                Frame tag(body.end()-8,body.end());
                body.resize(body.size()-8);
                if (michael(f,body,mic) != tag) {
                    if (michaelFailure) *michaelFailure = true;
                    return false;
                }
            }
        }
    }
    f.resize(header);
    if (!receive) f.insert(f.end(),iv.begin(),iv.end());
    else f[1] &= ~64;
    f.insert(f.end(),body.begin(),body.end());
    pn = number;
    return true;
}
}

bool Open(Frame& f, const uint8_t* key, unsigned length, unsigned index, uint64_t& last) {
    return crypt(f,key,length,index,last,true);
}
bool Seal(Frame& f, const uint8_t* key, unsigned length, unsigned index, uint64_t pn) {
    return crypt(f,key,length,index,pn,false);
}
}

namespace frondNet {
bool WifiAuthenticator::OpenData(Bytes& frame, uint64_t& last) {
    if ((phase != Phase::ready && phase != Phase::group) || ptk.size() != 64) return false;
    bool michaelFailure = false;
    if (wifi::crypt(frame, ptk.data()+32, rsn ? 16 : 32, 0, last, true, &michaelFailure)) return true;
    if (michaelFailure) MicFailure();
    return false;
}
bool WifiAuthenticator::SealData(Bytes& frame, bool group, uint64_t pn) const {
    if ((phase != Phase::ready && phase != Phase::group) || ptk.size() != 64) return false;
    return group ? wifi::Seal(frame, gtk.data(), gtk.size(), index, pn)
                 : wifi::Seal(frame, ptk.data()+32, rsn ? 16 : 32, 0, pn);
}
}
