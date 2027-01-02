#ifndef FROND_LIBERTAS_SECURITY_H
#define FROND_LIBERTAS_SECURITY_H

#include <memory>
#include "net/WifiAuthenticator.h"
#include "net/WifiLab.h"

namespace libertas {
inline frondNet::WifiLab& Lab() { return frondNet::WifiLab::Current(); }
inline uint8_t Bssid() { return 0x65 + Lab().ap; }
class Security {
    using Auth = frondNet::WifiAuthenticator;
    using Mode = Auth::Mode;
    using Bytes = Auth::Bytes;
    std::unique_ptr<Auth> auth;
    bool changed{}, rsn{}, wep{}, wepMatched{};
    uint64_t generation{Lab().generation};
    uint8_t ap{Lab().ap};
    uint64_t lastUs{};

    static std::unique_ptr<Auth> Make(Mode mode, uint8_t ap) {
        return std::make_unique<Auth>(mode, Auth::Mac{2, 70, 114, 111, 110, uint8_t(101 + ap)},
                                     Auth::Mac{2, 70, 114, 111, 110, 100});
    }

    // The Windows Mobile 8686 driver installs both keys without ENABLE_RSN.
    // Check this association each time, including after a restore or rekey.
    bool PortOpen(bool sd8686) const { return rsn || (sd8686 && auth->KeysReady()); }

   public:
    bool Set(std::string_view name) {
        Mode mode;
        if (name == "wep") mode = Mode::open;
        else if (!Auth::ParseMode(name, mode)) return false;
        if (name != Name()) {
            wep = name == "wep";
            wepMatched = false;
            ap = Lab().ap;
            generation = Lab().generation;
            auth = mode == Mode::open ? nullptr : Make(mode, ap);
            changed = true;
            rsn = false;
            lastUs = 0;
        }
        return true;
    }
    const char* Name() const { return wep ? "wep" : auth ? Auth::Name(auth->Security()) : "open"; }
    bool Protected() const { return wep || bool(auth); }
    bool Wep() const { return wep; }
    void WepKey(bool match) { wepMatched = match; }
    bool Rekey() {
        if (!auth) return false;
        return auth->Rekey();
    }
    Bytes Elements() const { return auth ? Auth::Elements(auth->Security()) : Bytes{}; }
    bool Join(const Bytes& elements) {
        if (ap != Lab().ap && auth) auth = Make(auth->Security(), Lab().ap);
        ap = Lab().ap;
        generation = Lab().generation;
        changed = false;
        lastUs = 0;
        return !auth || auth->Associate(elements);
    }
    void Disconnect() {
        if (auth) auth->Disconnect();
    }
    void Enable(bool enabled) {
        rsn = enabled;
        if (!rsn && auth) auth->Disconnect();
    }
    void Install(bool group, const uint8_t* key, size_t length) {
        if (auth) auth->Install(group, key, length);
    }
    // Advance from guest nanoseconds. A changed access point drops the old association.
    bool Lost(uint64_t now) {
        if (!Lab().online || generation != Lab().generation || ap != Lab().ap) return true;
        if (changed) {
            changed = false;
            return true;
        }
        if (!auth) return false;
        const uint64_t us = now / 1000;
        if (lastUs && us > lastUs) auth->Advance(us - lastUs);
        lastUs = us;
        return auth->Deauthenticated();
    }
    bool Available() const {
        return !changed && Lab().online && !Lab().sleep && generation == Lab().generation && ap == Lab().ap;
    }
    Bytes Next() {
        if (!auth || !Available()) return {};
        auto packet = auth->TakeFrame();
        return !packet.empty() && Lab().Drop() ? Bytes{} : packet;
    }
    bool Send(const uint8_t* frame, size_t length, bool sd8686 = false) {
        if (!Available() || Lab().Drop()) return false;
        if (wep) return wepMatched;
        if (!auth) return true;
        if (length >= 22 && frame[12] <= 5 && frame[14] == 0xaa && frame[15] == 0xaa &&
            frame[20] == 0x88 && frame[21] == 0x8e) {
            Bytes ethernet(frame, frame + 12);
            ethernet.insert(ethernet.end(), frame + 20, frame + length);
            auth->Receive(ethernet.data(), ethernet.size());
            return false;
        }
        return !auth->Receive(frame, length) && PortOpen(sd8686) && auth->Allow(false);
    }
    bool Receive(const uint8_t* frame, bool sd8686 = false) {
        return Available() && !Lab().Drop() && (wep ? wepMatched : !auth || (PortOpen(sd8686) && auth->Allow(frame[0] & 1)));
    }
    Bytes Save() const {
        // Only the simulated WEP key match is needed to resume the radio.
        if (wep) return {4, uint8_t(wepMatched), uint8_t(changed), ap};
        if (!auth) return {};
        Bytes bytes{uint8_t(uint8_t(auth->Security()) | (ap << 7)), uint8_t(rsn), uint8_t(changed)};
        for (int i = 0; i < 8; ++i) bytes.push_back(lastUs >> (8 * i));
        const auto body = auth->Save();
        bytes.insert(bytes.end(), body.begin(), body.end());
        return bytes;
    }
    bool Load(const Bytes& bytes) {
        if (bytes.size() < 4 || bytes[1] > 1 || bytes[2] > 1) return false;
        if (bytes[0] == 4 && bytes.size() == 4 && bytes[3] <= 1) {
            Set("wep");
            wepMatched = bytes[1];
            changed = bytes[2];
            ap = bytes[3];
            generation = Lab().generation;
            return true;
        }
        const unsigned mode = bytes[0] & 0x7f;
        if (bytes.size() < 12 || !mode || mode > uint8_t(Mode::mixed)) return false;
        auto restored = Make(Mode(mode), bytes[0] >> 7);
        if (!restored->Load(Bytes(bytes.begin() + 11, bytes.end()))) return false;
        ap = bytes[0] >> 7;
        generation = Lab().generation;
        wep = wepMatched = false;
        auth = std::move(restored);
        rsn = bytes[1];
        changed = bytes[2];
        lastUs = 0;
        for (int i = 0; i < 8; ++i) lastUs |= uint64_t(bytes[3 + i]) << (8 * i);
        return true;
    }
};
}  // namespace libertas
#endif
