#include "wifi_access_point.h"
#include "net/WifiFrames.h"

#include <algorithm>
#include <cstring>

using frondNet::WifiLab;

// Locally administered, "FrAP".
const uint8_t WifiAccessPoint::bssid[6] = {0x02, 0x46, 0x72, 0x41, 0x50, 0x01};
const char WifiAccessPoint::ssid[] = "Frond";

namespace {
    const uint8_t broadcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    // 1 and 2 Mbit/s basic, 5.5 and 11.
    const uint8_t rates[] = {0x82, 0x84, 0x0b, 0x16};
    const uint8_t snap[6] = {0xaa, 0xaa, 0x03, 0x00, 0x00, 0x00};
    // Frame control byte 0: type and subtype.
    enum : uint8_t {
        fcAssocRequest = 0x00, fcAssocResponse = 0x10, fcReassocRequest = 0x20, fcReassocResponse = 0x30,
        fcProbeRequest = 0x40, fcProbeResponse = 0x50, fcBeacon = 0x80, fcDisassoc = 0xa0, fcAuth = 0xb0,
        fcDeauth = 0xc0, fcData = 0x08,
    };
    // Frame control byte 1.
    constexpr uint8_t toDs = 0x01, fromDs = 0x02, protectedFrame = 0x40;
    void put16(std::vector<uint8_t>& b, uint16_t v) {
        b.push_back(uint8_t(v));
        b.push_back(uint8_t(v >> 8));
    }
}

const uint8_t* WifiAccessPoint::address() {
    static constexpr uint8_t other[] = {2, 70, 114, 65, 80, 2};
    return WifiLab::Current().ap ? other : bssid;
}

bool WifiAccessPoint::sync() {
    auto& lab = WifiLab::Current();
    if (generation != lab.generation) {
        if (associated() && linkLost) linkLost();
        reset();
        generation = lab.generation;
    }
    return lab.online && !lab.sleep;
}

void WifiAccessPoint::handshake(uint64_t at) {
    if (!auth) return;
    if (auth->Deauthenticated()) {
        auto f = header(fcDeauth,stationMac,address(),0);
        put16(f,auth->Blocked() ? 14 : 15);
        // Keep the countermeasure timer running while the station is disconnected.
        auth->Disconnect();
        station = idle;
        queue.clear();
        send(std::move(f),at);
        return;
    }
    const auto e = auth->TakeFrame();
    if (e.size() < 14) return;
    auto f = header(fcData,e.data(),e.data()+6,fromDs);
    f.insert(f.end(),snap,snap+6);
    f.insert(f.end(),e.begin()+12,e.end());
    if (auth->ProtectEapol() && !auth->SealData(f,false,++txNumber)) return;
    send(std::move(f),at);
}

void WifiAccessPoint::reset() {
    auth.reset();
    station = idle;
    std::memset(stationMac, 0, 6);
    sequence = 0;
    nextBeacon = 0;
    queue.clear();
}

std::vector<uint8_t> WifiAccessPoint::header(uint8_t type, const uint8_t* to, const uint8_t* from, uint8_t flags) {
    std::vector<uint8_t> f = {type, flags, 0, 0};
    f.insert(f.end(), to, to + 6);
    // Management frames and frames from the DS: address 2 is the BSSID.
    f.insert(f.end(), address(), address() + 6);
    f.insert(f.end(), from, from + 6);
    put16(f, uint16_t(sequence++ << 4));
    return f;
}

std::vector<uint8_t> WifiAccessPoint::beaconFrame(uint8_t type, const uint8_t* to, uint64_t now) {
    auto f = header(type, to, address(), 0);
    const uint64_t tsf = now / 1000;
    for (int i = 0; i < 8; ++i) f.push_back(uint8_t(tsf >> (8 * i)));
    put16(f, 100);
    // ESS, short preamble.
    put16(f, WifiLab::Current().mode == "open" ? 0x0021 : 0x0031);
    const size_t ssidLength = std::strlen(ssid);
    f.push_back(0);
    f.push_back(uint8_t(ssidLength));
    f.insert(f.end(), ssid, ssid + ssidLength);
    f.push_back(1);
    f.push_back(sizeof rates);
    f.insert(f.end(), rates, rates + sizeof rates);
    f.push_back(3);
    f.push_back(1);
    f.push_back(channelNumber());
    Auth::Mode mode;
    if (Auth::ParseMode(WifiLab::Current().mode, mode) && mode != Auth::Mode::open) {
        auto ie = Auth::Elements(mode);
        f.insert(f.end(),ie.begin(),ie.end());
    }
    if (type == fcBeacon) {
        // TIM: DTIM count 0, period 1, nothing buffered.
        const uint8_t tim[] = {5, 4, 0, 1, 0, 0};
        f.insert(f.end(), tim, tim + sizeof tim);
    }
    return f;
}

void WifiAccessPoint::send(std::vector<uint8_t> frame, uint64_t at) {
    if (queue.size() >= 64) return;
    queue.push_back({at, std::move(frame)});
}

void WifiAccessPoint::tuned(unsigned channel, uint64_t now) {
    if (sync() && channel == channelNumber() && toStation && !WifiLab::Current().Drop()) {
        auto f = beaconFrame(fcBeacon, broadcast, now);
        toStation(f.data(), f.size(), channelNumber(), now);
        ++beacons;
    }
}

void WifiAccessPoint::stationFrame(const uint8_t* f, size_t size, unsigned channel, uint64_t now) {
    auto& lab = WifiLab::Current();
    if (!sync() || channel != channelNumber() || size < 24 || size > 2400 || lab.Drop()) return;
    lab.Trace("station", f[0]);
    const uint8_t type = f[0] & 0xfc, flags = f[1];
    const uint8_t* addr1 = f + 4;
    const uint8_t* source = f + 10;
    const bool forUs = !std::memcmp(addr1, address(), 6);
    const uint64_t at = now + replyNs;
    switch (type) {
        case fcProbeRequest: {
            // Answer a wildcard SSID or ours.
            const uint8_t* ie = f + 24;
            const size_t left = size - 24;
            bool match = true;
            if (left >= 2 && ie[0] == 0 && ie[1] && size_t(ie[1]) + 2 <= left)
                match = ie[1] == std::strlen(ssid) && !std::memcmp(ie + 2, ssid, ie[1]);
            if (match) send(beaconFrame(fcProbeResponse, source, at), at);
            return;
        }
        case fcAuth: {
            if (!forUs || size < 30) return;
            const uint16_t algorithm = uint16_t(f[24] | f[25] << 8), seq = uint16_t(f[26] | f[27] << 8);
            if (seq != 1) return;
            auto r = header(fcAuth, source, address(), 0);
            put16(r, algorithm);
            put16(r, 2);
            // Open system only: shared key gets "algorithm not supported".
            const bool blocked = auth && auth->Blocked();
            put16(r, algorithm ? 13 : blocked ? 1 : 0);
            if (!algorithm && !blocked) {
                if (std::memcmp(stationMac,source,6)) auth.reset();
                if (auth) auth->Disconnect();
                std::memcpy(stationMac, source, 6);
                station = authenticatedState;
            }
            send(std::move(r), at);
            return;
        }
        case fcAssocRequest:
        case fcReassocRequest: {
            if (!forUs) return;
            const bool known = station != idle && !std::memcmp(stationMac, source, 6);
            auto r = header(type == fcAssocRequest ? fcAssocResponse : fcReassocResponse, source, address(), 0);
            put16(r, WifiLab::Current().mode == "open" ? 0x0021 : 0x0031);
            unsigned status = known ? 0 : 9;
            if (known && lab.mode != "open" && lab.mode != "wep") {
                const unsigned pos = type == fcAssocRequest ? 28 : 34;
                Auth::Mode mode;
                if (size < pos || !Auth::ParseMode(lab.mode,mode)) return;
                Auth::Mac ap{}, sta{};
                std::copy_n(address(),6,ap.begin());
                std::copy_n(stationMac,6,sta.begin());
                if (!auth) auth.emplace(mode,ap,sta);
                if (!auth->Associate({f+pos,f+size})) status = 40;
                lastUs = now/1000;
                txNumber = 0;
                rxNumbers.fill(0);
            }
            put16(r, status);
            put16(r, 0xc001);
            r.push_back(1);
            r.push_back(sizeof rates);
            r.insert(r.end(), rates, rates + sizeof rates);
            if (!status) joinedAp = address();
            if (known) station = status ? authenticatedState : associatedState;
            send(std::move(r), at);
            if (!status) handshake(at+replyNs);
            return;
        }
        case fcDeauth:
        case fcDisassoc:
            if (forUs && !std::memcmp(stationMac, source, 6)) {
                station = type == fcDeauth ? idle : authenticatedState;
                if (auth) auth->Disconnect();
            }
            return;
        case 0x88:
        case fcData: {
            // Data to the DS from the associated station: 802.11 + LLC/SNAP to Ethernet II.
            if (!(flags & toDs) || (flags & fromDs) || !forUs || !associated() || std::memcmp(stationMac, source, 6))
                return;
            const unsigned start = type == fcData ? 24 : 26;
            if (size < start + 8) return;
            std::vector<uint8_t> plain;
            if (flags & protectedFrame) {
                plain.assign(f,f+size);
                auto& last = rxNumbers[type == fcData ? 16 : f[24] & 15];
                if (lab.mode == "wep") {
                    if (!frondNet::wifi::Open(plain,lab.wepKey.data(),lab.wepKey.size(),0,last)) return;
                } else if (!auth || !auth->OpenData(plain,last)) {
                    if (auth && auth->Deauthenticated()) {
                        lastUs = now/1000;
                        handshake(at);
                    }
                    return;
                }
                f = plain.data();
                size = plain.size();
                if (size < start + 8) return;
            }
            if (std::memcmp(f + start, snap, 6)) return;
            std::vector<uint8_t> e(f + 16, f + 22);
            e.insert(e.end(), source, source + 6);
            e.insert(e.end(), f + start + 6, f + size);
            if (auth && auth->ProtectEapol() && !(flags & protectedFrame)) return;
            if (auth && auth->Receive(e.data(), e.size())) {
                handshake(at);
                return;
            }
            if (lab.mode != "open" && !(flags & protectedFrame)) return;
            ++dataUp;
            if (ethernetOut && e.size() >= 14 && e.size() <= 1518) ethernetOut(e.data(), e.size());
            return;
        }
        default:
            return;
    }
}

void WifiAccessPoint::ethernetIn(const uint8_t* e, size_t size, uint64_t now) {
    auto& lab = WifiLab::Current();
    if (!sync() || size < 14 || size > 1518 || !associated()) return;
    // Unicast only to the station; group frames go to it too.
    if (!(e[0] & 1) && std::memcmp(e, stationMac, 6)) return;
    auto f = header(fcData, e, e + 6, fromDs);
    f.insert(f.end(), snap, snap + 6);
    f.insert(f.end(), e + 12, e + size);
    if (lab.mode == "wep") {
        if (!frondNet::wifi::Seal(f,lab.wepKey.data(),lab.wepKey.size(),0,++txNumber)) return;
    } else if (lab.mode != "open" && (!auth || !auth->SealData(f,e[0] & 1,++txNumber))) return;
    ++dataDown;
    send(std::move(f), now);
}

void WifiAccessPoint::advance(uint64_t now, bool listening) {
    const bool awake = sync();
    if (auth && now/1000 > lastUs) {
        auth->Advance(now/1000-lastUs);
        lastUs = now/1000;
        if (associated()) handshake(now);
    }
    if (listening && now >= nextBeacon) {
        if (nextBeacon) tuned(channelNumber(), now);
        nextBeacon = (now / beaconNs + 1) * beaconNs;
    }
    while (!queue.empty() && queue.front().at <= now) {
        auto f = std::move(queue.front().frame);
        queue.pop_front();
        if (awake && toStation && !WifiLab::Current().Drop()) toStation(f.data(), f.size(), channelNumber(), now);
    }
}

uint64_t WifiAccessPoint::nextEvent(bool listening) const {
    uint64_t at = UINT64_MAX;
    if (listening) at = nextBeacon;
    if (!queue.empty()) at = std::min(at, queue.front().at);
    return at;
}
