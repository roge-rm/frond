#include "WifiAuthenticator.h"
#include "WifiLab.h"

#include <utility>

#include "WifiCrypto.h"

namespace frondNet {
namespace {
using namespace wifi;
using Mode = WifiAuthenticator::Mode;
constexpr uint64_t second = 1000000, maxInterval = 86400 * second;
constexpr size_t header = 14, fixed = 99;
constexpr unsigned pairwise = 8, install = 64, ack = 128, mic = 256, secure = 512, encrypted = 4096;

unsigned Read(const uint8_t* p) { return (unsigned(p[0]) << 8) | p[1]; }
void Write(uint8_t* p, unsigned value) {
    p[0] = value >> 8;
    p[1] = value;
}
void Counter(uint8_t* p, uint64_t n) {
    for (int i = 7; i >= 0; --i, n >>= 8) p[i] = n;
}

Bytes Element(bool rsn, bool mixed) {
    if (!rsn) return {221, 22, 0,80,242,1, 1,0, 0,80,242,2, 1,0, 0,80,242,2, 1,0, 0,80,242,2};
    return {48, 20, 1,0, 0,15,172,uint8_t(mixed ? 2 : 4), 1,0, 0,15,172,4, 1,0, 0,15,172,2, 0,0};
}

bool Matches(const Bytes& ie, bool rsn, bool mixed) {
    auto expected = Element(rsn, mixed);
    size_t required = expected.size() - (rsn ? 2 : 0);
    return ie.size() >= required && ie[1] + 2u == ie.size() &&
           ie.front() == expected.front() &&
           std::equal(expected.begin() + 2, expected.begin() + required, ie.begin() + 2);
}

Bytes Sign(bool rsn, const Bytes& ptk, const uint8_t* p, size_t n) {
    auto signature = Hmac(rsn ? Hash::sha1 : Hash::md5, ptk.data(), 16, p, n);
    signature.resize(16);
    return signature;
}
}  // namespace

WifiAuthenticator::WifiAuthenticator(Mode mode, Mac ap, Mac sta, std::string_view ssid)
    : mode(mode), ap(ap), sta(sta) {
    if (mode != Mode::open) pmk = wifi::Pmk(password, ssid);
}

const char* WifiAuthenticator::Name(Mode mode) {
    switch (mode) {
        case Mode::wpa: return "wpa";
        case Mode::wpa2: return "wpa2";
        case Mode::mixed: return "mixed";
        default: return "open";
    }
}

bool WifiAuthenticator::ParseMode(std::string_view value, Mode& result) {
    for (auto m : {Mode::open, Mode::wpa, Mode::wpa2, Mode::mixed})
        if (value == Name(m)) {
            result = m;
            return true;
        }
    return false;
}

WifiAuthenticator::Bytes WifiAuthenticator::Elements(Mode mode) {
    if (mode == Mode::open) return {};
    Bytes out = Element(mode != Mode::wpa, mode == Mode::mixed);
    if (mode == Mode::mixed) {
        auto wpa = Element(false, false);
        out.insert(out.end(), wpa.begin(), wpa.end());
    }
    return out;
}

WifiAuthenticator::Bytes WifiAuthenticator::Next(std::string_view label, size_t size) {
    Bytes seed(ap.begin(), ap.end());
    seed.insert(seed.end(), sta.begin(), sta.end());
    seed.resize(20);
    Counter(seed.data() + 12, ++sequence);
    return wifi::Prf(pmk, label, seed, size);
}

void WifiAuthenticator::Disconnect() {
    phase = Phase::idle;
    timer = retries = 0;
    rsn = false;
    index = 1;
    for (auto p : {&ptk, &gtk, &pairKey, &groupKey, &previous, &association, &nonce, &outgoing})
        p->clear();
}

void WifiAuthenticator::Fail() {
    Disconnect();
    phase = Phase::failed;
}

bool WifiAuthenticator::Associate(const Bytes& ies) {
    Disconnect();
    if (mode == Mode::open) return true;
    if (blocked) return false;
    Bytes selected;
    for (size_t pos = 0; pos < ies.size();) {
        if (ies.size() - pos < 2 || ies[pos + 1] + 2u > ies.size() - pos) return false;
        size_t end = pos + ies[pos + 1] + 2;
        Bytes ie(ies.begin() + pos, ies.begin() + end);
        if ((mode != Mode::wpa && Matches(ie, true, mode == Mode::mixed)) ||
            (selected.empty() && mode != Mode::wpa2 && Matches(ie, false, false)))
            selected = ie;
        pos = end;
    }
    if (selected.empty()) return false;
    association = std::move(selected);
    rsn = association.front() == 48;
    nonce = Next("Authenticator nonce", 32);
    gtk = Next("Group key", mode == Mode::wpa2 ? 16 : 32);
    phase = Phase::pair1;
    Send();
    return true;
}

WifiAuthenticator::Bytes WifiAuthenticator::GroupData(const Bytes& iv) const {
    if (!rsn) {
        Bytes key = iv, result = gtk;
        key.insert(key.end(), ptk.begin() + 16, ptk.begin() + 32);
        frondWeb::Rc4 cipher(key.data(), key.size());
        uint8_t discard[256]{};
        cipher.Apply(discard, sizeof(discard));
        cipher.Apply(result.data(), result.size());
        return result;
    }
    Bytes data;
    if (phase == Phase::pair3) data = Element(true, mode == Mode::mixed);
    data.insert(data.end(), {221, uint8_t(gtk.size() + 6), 0, 15, 172, 1, index, 0});
    data.insert(data.end(), gtk.begin(), gtk.end());
    if (data.size() % 8) {
        data.push_back(221);
        while (data.size() % 8) data.push_back(0);
    }
    wifi::aes::State kek;
    std::copy_n(ptk.begin() + 16, 16, kek.begin());
    return wifi::Wrap(kek, data);
}

void WifiAuthenticator::Send() {
    timer = second;
    ++replay;
    bool first = phase == Phase::pair1, group = phase == Phase::group;
    outgoing.clear();
    if (dropMessage == (first ? 1u : group ? 5u : 3u)) return;
    WifiLab::Current().Trace("EAPOL send", first ? 1 : group ? 5 : 3);
    unsigned flags = (rsn ? 2 : 1) | ack;
    if (!group) flags |= pairwise;
    Bytes data, iv(16);
    if (!first) {
        flags |= mic;
        if (!group) flags |= install;
        if (rsn) flags |= encrypted | secure;
        if (group && !rsn) {
            flags |= secure | (index << 4);
            iv = Next("Key IV", 16);
        }
        data = rsn || group ? GroupData(iv) : Element(false, false);
    }
    outgoing.resize(header + fixed + data.size());
    std::copy(sta.begin(), sta.end(), outgoing.begin());
    std::copy(ap.begin(), ap.end(), outgoing.begin() + 6);
    Write(outgoing.data() + 12, 0x888e);
    auto p = outgoing.data() + header;
    p[0] = rsn ? 2 : 1;
    p[1] = 3;
    Write(p + 2, fixed - 4 + data.size());
    p[4] = rsn ? 2 : 254;
    Write(p + 5, flags);
    Write(p + 7, group ? gtk.size() : rsn ? 16 : 32);
    Counter(p + 9, replay);
    if (!group) std::copy(nonce.begin(), nonce.end(), p + 17);
    std::copy(iv.begin(), iv.end(), p + 49);
    Write(p + 97, data.size());
    std::copy(data.begin(), data.end(), p + fixed);
    if (!first) {
        const auto signature = Sign(rsn, ptk, p, fixed + data.size());
        std::copy(signature.begin(), signature.end(), p + 81);
    }
}

WifiAuthenticator::Bytes WifiAuthenticator::TakeFrame() { return std::exchange(outgoing, {}); }

bool WifiAuthenticator::Receive(const uint8_t* frame, size_t length) {
    if (length < header || Read(frame + 12) != 0x888e || mode == Mode::open) return false;
    if (length < header + fixed || !std::equal(ap.begin(), ap.end(), frame) ||
        !std::equal(sta.begin(), sta.end(), frame + 6)) return true;
    auto p = frame + header;
    size_t n = Read(p + 2) + 4;
    if (p[1] != 3 || p[4] != (rsn ? 2 : 254) || n > length - header ||
        n != fixed + Read(p + 97)) return true;
    if (phase != Phase::pair1 && phase != Phase::pair3 && phase != Phase::group) return true;
    // Retries are consecutive. A verified reply retires the whole set on the phase change.
    uint64_t counter = 0;
    for (unsigned i = 0; i < 8; ++i) counter = (counter << 8) | p[9 + i];
    if (!counter || counter > replay || replay - counter > retries) return true;
    bool secondMessage = phase == Phase::pair1, group = phase == Phase::group;
    unsigned flags = (rsn ? 2 : 1) | mic | (group ? 0 : pairwise);
    if (group || (rsn && !secondMessage)) flags |= secure;
    // Windows Mobile leaves the WPA group index zero in its signed reply.
    if (group && !rsn && (Read(p + 5) & 0x30)) flags |= index << 4;
    if (Read(p + 5) != flags) return true;
    auto candidate = ptk;
    if (secondMessage) {
        if (n != fixed + association.size() ||
            !std::equal(association.begin(), association.end(), p + fixed)) return true;
        Bytes seed;
        auto append = [&](const auto& a) { seed.insert(seed.end(), a.begin(), a.end()); };
        append(std::min(ap, sta));
        append(std::max(ap, sta));
        Bytes peer(p + 17, p + 49);
        append(std::min(peer, nonce));
        append(std::max(peer, nonce));
        candidate = wifi::Prf(pmk, "Pairwise key expansion", seed, 64);
    }
    Bytes copy(p, p + n);
    std::fill_n(copy.begin() + 81, 16, 0);
    auto signature = Sign(rsn, candidate, copy.data(), n);
    if (!std::equal(signature.begin(), signature.end(), p + 81)) return true;
    WifiLab::Current().Trace("EAPOL accepted", secondMessage ? 2 : group ? 6 : 4);
    retries = 0;
    if (secondMessage) {
        ptk = std::move(candidate);
        phase = Phase::pair3;
        Send();
    } else if (!group && !rsn) {
        phase = Phase::group;
        Send();
    } else {
        phase = Phase::ready;
        previous.clear();
        outgoing.clear();
        timer = WifiLab::Current().rekeySeconds * second;
        rekeyRevision = WifiLab::Current().rekeyRevision;
    }
    return true;
}

bool WifiAuthenticator::Rekey() {
    if (phase != Phase::ready) return false;
    previous = gtk;
    gtk = Next("Group key", gtk.size());
    index = 3 - index;
    phase = Phase::group;
    Send();
    return true;
}

void WifiAuthenticator::MicFailure() {
    if (mode == Mode::open || mode == Mode::wpa2) return;
    if (micWindow) {
        Fail();
        blocked = 60 * second;
        micWindow = 0;
    } else micWindow = 60 * second;
}

void WifiAuthenticator::Advance(uint64_t elapsed) {
    if (phase == Phase::ready && rekeyRevision != WifiLab::Current().rekeyRevision) {
        timer = WifiLab::Current().rekeySeconds * second;
        rekeyRevision = WifiLab::Current().rekeyRevision;
    }
    blocked -= std::min(blocked, elapsed);
    micWindow -= std::min(micWindow, elapsed);
    while (timer && elapsed >= timer) {
        elapsed -= timer;
        if (phase == Phase::ready)
            Rekey();
        else if (retries >= 3)
            Fail();
        else {
            ++retries;
            Send();
        }
    }
    timer -= std::min(timer, elapsed);
}

bool WifiAuthenticator::Install(bool group, const uint8_t* key, size_t length) {
    auto& installed = group ? groupKey : pairKey;
    installed.clear();
    if (!key || length != (group ? gtk.size() : rsn ? 16u : 32u) || !length) return false;
    installed.assign(key, key + length);
    return true;
}

bool WifiAuthenticator::Installed(bool group) const {
    // TKIP's two directional MIC keys may be swapped by the driver.
    auto matches = [](const Bytes& installed, const Bytes& expected, size_t start) {
        if (installed.size() < 16 || start + installed.size() > expected.size()) return false;
        auto key = expected.begin() + start;
        if (std::equal(installed.begin(), installed.end(), key)) return true;
        return installed.size() == 32 && std::equal(installed.begin(), installed.begin() + 16, key) &&
               std::equal(installed.begin() + 16, installed.begin() + 24, key + 24) &&
               std::equal(installed.begin() + 24, installed.end(), key + 16);
    };
    bool allowed = (phase == Phase::ready || phase == Phase::group) && matches(pairKey, ptk, 32);
    if (group) allowed &= matches(groupKey, gtk, 0) || matches(groupKey, previous, 0);
    return allowed;
}

bool WifiAuthenticator::KeysReady() const {
    return (phase == Phase::ready || (phase == Phase::group && !previous.empty())) && Installed(true);
}

bool WifiAuthenticator::Allow(bool group) {
    if (mode == Mode::open) return true;
    if (Installed(group)) {
        fraction += dropPercent;
        if (fraction < 100) return true;
        fraction -= 100;
    }
    ++dropped;
    return false;
}

WifiAuthenticator::Bytes WifiAuthenticator::Save() const {
    Bytes out{1, uint8_t(mode), uint8_t(phase), uint8_t(rsn), index, retries,
              uint8_t(dropMessage), uint8_t(dropPercent), uint8_t(fraction)};
    for (auto n : {sequence, replay, timer, micWindow, blocked, dropped}) {
        out.resize(out.size() + 8);
        Counter(out.data() + out.size() - 8, n);
    }
    for (auto p : {&nonce, &ptk, &gtk, &previous, &pairKey, &groupKey, &association, &outgoing}) {
        out.push_back(p->size() >> 8);
        out.push_back(p->size());
        out.insert(out.end(), p->begin(), p->end());
    }
    return out;
}

bool WifiAuthenticator::Load(const Bytes& in) {
    if (in.size() < 57 || in[0] != 1 || in[1] != uint8_t(mode) || in[2] > uint8_t(Phase::failed) ||
        in[3] > 1 || in[4] < 1 || in[4] > 2 || in[5] > 3 || in[7] > 100 || in[8] >= 100)
        return false;
    auto next = *this;
    next.phase = Phase(in[2]);
    next.rsn = in[3];
    next.index = in[4];
    next.retries = in[5];
    next.dropMessage = in[6];
    next.dropPercent = in[7];
    next.fraction = in[8];
    size_t pos = 9;
    for (auto p : {&next.sequence, &next.replay, &next.timer, &next.micWindow,
                   &next.blocked, &next.dropped}) {
        *p = 0;
        for (unsigned i = 0; i < 8; ++i) *p = (*p << 8) | in[pos++];
    }
    for (auto p : {&next.nonce, &next.ptk, &next.gtk, &next.previous, &next.pairKey,
                   &next.groupKey, &next.association, &next.outgoing}) {
        if (in.size() - pos < 2) return false;
        auto n = Read(in.data() + pos);
        pos += 2;
        if (n > in.size() - pos || n > 257) return false;
        p->assign(in.begin() + pos, in.begin() + pos + n);
        pos += n;
    }
    bool active = next.phase != Phase::idle && next.phase != Phase::failed;
    if (pos != in.size() || (next.phase != Phase::ready && (next.timer != 0) != active) || next.timer > maxInterval ||
        next.micWindow > 60 * second || next.blocked > 60 * second) return false;
    if (active && (mode == Mode::open || (next.rsn ? mode == Mode::wpa : mode == Mode::wpa2) ||
                   !Matches(next.association, next.rsn, mode == Mode::mixed) ||
                   next.gtk.size() != (mode == Mode::wpa2 ? 16u : 32u) ||
                   next.nonce.size() != 32 || next.ptk.size() != (next.phase == Phase::pair1 ? 0u : 64u)))
        return false;
    if ((!next.groupKey.empty() && next.groupKey.size() != next.gtk.size()) ||
        (!next.pairKey.empty() && next.pairKey.size() != (next.rsn ? 16u : 32u)) ||
        (!next.previous.empty() && (next.phase != Phase::group ||
                                   next.previous.size() != next.gtk.size())) ||
        (!next.outgoing.empty() && (!active || next.phase == Phase::ready ||
                                    next.outgoing.size() < header + fixed ||
                                    Read(next.outgoing.data() + 12) != 0x888e ||
                                    Read(next.outgoing.data() + header + 97) + header + fixed !=
                                        next.outgoing.size())))
        return false;
    *this = std::move(next);
    return true;
}

}  // namespace frondNet
