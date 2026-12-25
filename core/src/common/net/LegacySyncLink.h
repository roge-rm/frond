#ifndef FROND_LEGACY_SYNC_LINK_H
#define FROND_LEGACY_SYNC_LINK_H

// The cable end of ActiveSync with a handheld before Windows Mobile 5 (Pocket PC 2003): the CLIENT greeting,
// PPP, the handheld's TCP connection to port 5679 and the computer's to its port 990. The handheld reaches
// port 5679, port 5678 while the session waits for Pocket Outlook, and nothing else. Runs on the caller's thread
// and never blocks; the session has its own.
// Time is nanoseconds from any start. Needs libslirp.

#include <cstddef>
#include <cstdint>
#include <memory>

namespace frondSync { class ActiveSyncSession; }

namespace frondNet {

// For one connection: once closed, the next one needs a new link and a new session.
class LegacySyncLink {
   public:
    // session has Transport::legacy.
    LegacySyncLink(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb);
    // The same as Lost.
    ~LegacySyncLink();
    LegacySyncLink(const LegacySyncLink&) = delete;
    LegacySyncLink& operator=(const LegacySyncLink&) = delete;

    // Bytes from the serial port.
    void FromDevice(const uint8_t* data, size_t size, uint64_t nowNs);
    // Bytes for it, in pieces of any size. Returns how many.
    size_t ToDevice(uint8_t* data, size_t max, uint64_t nowNs);
    // Right after each ToDevice: true if those bytes could hold any of the handheld's password, as it is sent
    // again until the handheld has it. Leave them out of any log. Can be true a little too often.
    bool PasswordOnWire() const;
    // Every 5 ms or so.
    void Service(uint64_t nowNs);
    // The serial port has gone: ends the session and closes the link at once.
    void Lost();

    // closing waits up to 5 s for the handheld to hang up after the session ends.
    enum class State { waiting, negotiating, up, closing, closed };
    State GetState() const;

   private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

}  // namespace frondNet

#endif
