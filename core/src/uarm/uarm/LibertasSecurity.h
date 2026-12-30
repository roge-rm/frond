#ifndef FROND_LIBERTAS_SECURITY_H
#define FROND_LIBERTAS_SECURITY_H

#include <memory>
#include "net/WifiAuthenticator.h"

namespace libertas {
class Security {
    using Auth = frondNet::WifiAuthenticator;
    using Mode = Auth::Mode;
    using Bytes = Auth::Bytes;
    std::unique_ptr<Auth> auth;
    bool changed{}, rsn{};
    uint64_t lastUs{};

    static std::unique_ptr<Auth> Make(Mode mode) {
        return std::make_unique<Auth>(mode, Auth::Mac{2, 70, 114, 111, 110, 101},
                                     Auth::Mac{2, 70, 114, 111, 110, 100});
    }

   public:
    bool Set(std::string_view name) {
        Mode mode;
        if (!Auth::ParseMode(name, mode)) return false;
        if (mode != (auth ? auth->Security() : Mode::open)) {
            auth = mode == Mode::open ? nullptr : Make(mode);
            changed = true;
            rsn = false;
            lastUs = 0;
        }
        return true;
    }
    const char* Name() const { return auth ? Auth::Name(auth->Security()) : "open"; }
    bool Protected() const { return bool(auth); }
    bool Rekey() {
        if (!auth) return false;
        return auth->Rekey();
    }
    Bytes Elements() const { return Auth::Elements(auth->Security()); }
    bool Join(const Bytes& elements) {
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
    Bytes Next() { return auth ? auth->TakeFrame() : Bytes{}; }
    bool Send(const uint8_t* frame, size_t length) {
        if (changed) return false;
        if (!auth) return true;
        if (length >= 22 && frame[12] <= 5 && frame[14] == 0xaa && frame[15] == 0xaa &&
            frame[20] == 0x88 && frame[21] == 0x8e) {
            Bytes ethernet(frame, frame + 12);
            ethernet.insert(ethernet.end(), frame + 20, frame + length);
            auth->Receive(ethernet.data(), ethernet.size());
            return false;
        }
        return !auth->Receive(frame, length) && rsn && auth->Allow(false);
    }
    bool Receive(const uint8_t* frame) {
        return !changed && (!auth || (rsn && auth->Allow(frame[0] & 1)));
    }
    Bytes Save() const {
        if (!auth) return {};
        Bytes bytes{uint8_t(auth->Security()), uint8_t(rsn), uint8_t(changed)};
        for (int i = 0; i < 8; ++i) bytes.push_back(lastUs >> (8 * i));
        const auto body = auth->Save();
        bytes.insert(bytes.end(), body.begin(), body.end());
        return bytes;
    }
    bool Load(const Bytes& bytes) {
        if (bytes.size() < 12 || !bytes[0] || bytes[0] > uint8_t(Mode::mixed) ||
            bytes[1] > 1 || bytes[2] > 1) return false;
        auto restored = Make(Mode(bytes[0]));
        if (!restored->Load(Bytes(bytes.begin() + 11, bytes.end()))) return false;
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
