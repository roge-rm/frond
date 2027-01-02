#pragma once

#include <algorithm>
#include <optional>

#include "WifiAuthenticator.h"
#include "WifiLab.h"

namespace frondNet {
// Frond-only driver test records, absent on real cards. Select a WPA test AP, set the
// station MAC and SSID and enable infrastructure mode. All counts are little-endian
// 16-bit values. The following payloads exclude the normal Prism record header.
// FCF0 read: version 1, BSSID (6 bytes), advertised IEs. Write: own MAC and one
// advertised WPA or RSN IE to start. FCF1 read/write: byte count and Ethernet
// EAPOL frame (pad odd frames with one zero). Poll until the count is nonzero.
// FCF2/3 write: pairwise/group temporal key, 16 bytes for CCMP or 32 for TKIP.
// FCF4 read: 0 idle, 1 pending, 2 keys ready. Write 0 to disconnect.
// Redo the handshake after loading a save. The card handles ordinary Ethernet data.
class PrismDriver {
    using Auth = WifiAuthenticator;
    using Bytes = Auth::Bytes;
    Auth::Mac base{}, station{};
    std::optional<Auth> auth;
    uint64_t generation{};

    static auto& Lab() { return WifiLab::Current(); }
    Auth::Mac Address() const {
        auto address = base;
        address.back() ^= Lab().ap;
        return address;
    }
    bool Current() const {
        return auth && generation == Lab().generation && Lab().online &&
               Lab().mode == Auth::Name(auth->Security());
    }

   public:
    explicit PrismDriver(const uint8_t* bssid) { std::copy_n(bssid, 6, base.begin()); }
    static bool Reserved(uint16_t rid) { return rid >= 0xfcf0 && rid <= 0xfcf4; }
    static bool Handles(uint16_t rid) {
        const auto& mode = Lab().mode;
        return Reserved(rid) && (mode == "wpa" || mode == "wpa2" || mode == "mixed");
    }
    bool Ready() const { return Current() && auth->KeysReady(); }
    void Reset() { auth.reset(); }

    Bytes Read(uint16_t rid) {
        if (!Handles(rid)) return {};
        if (rid == 0xfcf0) {
            Auth::Mode mode;
            if (!Auth::ParseMode(Lab().mode, mode)) return {};
            const auto ies = Auth::Elements(mode);
            const auto address = Address();
            Bytes result{1, 0};
            result.insert(result.end(), address.begin(), address.end());
            result.insert(result.end(), ies.begin(), ies.end());
            return result;
        }
        if (rid == 0xfcf4) return {uint8_t(Ready() ? 2 : Current() ? 1 : 0), 0};
        if (rid != 0xfcf1 || !Current()) return {};
        auto frame = auth->TakeFrame();
        Bytes result{uint8_t(frame.size()), uint8_t(frame.size() >> 8)};
        result.insert(result.end(), frame.begin(), frame.end());
        if (result.size() & 1) result.push_back(0);
        return result;
    }

    bool Write(uint16_t rid, const uint8_t* data, size_t size) {
        if (!Handles(rid) || !data || size < 2 || size > 512 || (size & 1)) return false;
        if (rid == 0xfcf4) {
            if (size != 2 || data[0] || data[1]) return false;
            Reset();
            return true;
        }
        if (!Lab().online) return false;
        if (rid == 0xfcf0) {
            Auth::Mode mode;
            if (size < 8 || size != 8u + data[7] || !Auth::ParseMode(Lab().mode, mode)) return false;
            if (!Current() || !std::equal(station.begin(), station.end(), data)) {
                std::copy_n(data, 6, station.begin());
                generation = Lab().generation;
                auth.emplace(mode, Address(), station);
            }
            if (auth->Associate(Bytes(data + 6, data + size))) return true;
            Reset();
            return false;
        }
        if (!Current()) return false;
        if (rid == 0xfcf1) {
            const size_t n = data[0] + 256u * data[1];
            if (n < 113 || size != 2 + n + (n & 1) || ((n & 1) && data[size-1])) return false;
            return auth->Receive(data + 2, n);
        }
        return auth->Install(rid == 0xfcf3, data, size);
    }
};
}  // namespace frondNet
