#pragma once

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace frondNet {

// One station on the simulated access point. Called on the guest thread, in guest time.
class WifiAuthenticator {
   public:
    enum class Mode : uint8_t { open, wpa, wpa2, mixed };
    using Bytes = std::vector<uint8_t>;
    using Mac = std::array<uint8_t, 6>;
    static constexpr std::string_view password = "FrondWifi";

    WifiAuthenticator(Mode mode, Mac ap, Mac sta, std::string_view ssid = "Frond");
    static bool ParseMode(std::string_view, Mode&);
    static const char* Name(Mode);
    Mode Security() const { return mode; }
    static Bytes Elements(Mode);
    bool Associate(const Bytes& ies);
    void Disconnect();
    bool Deauthenticated() const { return phase == Phase::failed; }
    // Ethernet frames including the header. True if the frame was consumed.
    bool Receive(const uint8_t* frame, size_t length);
    void Advance(uint64_t elapsedUsec);
    Bytes TakeFrame();
    bool Install(bool group, const uint8_t* key, size_t length);
    bool Allow(bool group);
    bool KeysReady() const;
    bool ProtectEapol() const { return phase == Phase::group; }
    bool Blocked() const { return blocked != 0; }
    bool OpenData(Bytes& frame, uint64_t& last);
    bool SealData(Bytes& frame, bool group, uint64_t pn) const;
    uint64_t Drops() const { return dropped; }
    Bytes Save() const;
    bool Load(const Bytes&);
    bool Rekey();
    void MicFailure();
    void DropMessage(unsigned message) { dropMessage = message <= 5 ? message : 0; }
    void DropData(unsigned percent) { dropPercent = percent > 100 ? 100 : percent; }

   private:
    enum class Phase : uint8_t { idle, pair1, pair3, group, ready, failed };
    bool Installed(bool group) const;
    void Fail();
    void Send();
    Bytes Next(std::string_view label, size_t size);
    Bytes GroupData(const Bytes& iv) const;
    Mode mode;
    Mac ap, sta;
    Phase phase{Phase::idle};
    bool rsn{};
    uint8_t index{1}, retries{};
    uint64_t rekeyRevision{};
    uint64_t sequence{}, replay{}, timer{}, micWindow{}, blocked{}, dropped{};
    unsigned dropMessage{}, dropPercent{}, fraction{};
    Bytes pmk, nonce, ptk, gtk, previous, pairKey, groupKey, association, outgoing;
};

}  // namespace frondNet
