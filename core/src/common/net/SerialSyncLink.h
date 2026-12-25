#ifndef FROND_SERIAL_SYNC_LINK_H
#define FROND_SERIAL_SYNC_LINK_H

// The cable end of ActiveSync with a Windows Mobile 5 handheld on a serial cable: the CLIENT greeting, PPP, and
// the handheld's TCP connections to this computer's ports 990 and 26675. It reaches nothing else, and nothing
// listens on this computer. Runs on the caller's thread and never blocks; the session has its own.
// Time is nanoseconds from any start. Needs libslirp.
//
// The handheld sends CLIENT when the cable goes in or the port opens, so read the port from the moment it opens and
// give the link every byte, without flushing any. The emulated rx1950 sends it four times in about 10 seconds if
// nobody answers, then nothing until the cable is out and in again. A real rx5915 on USB was only seen to send it
// once. So after the cable went in, a link that is still waiting after 15 seconds most likely won't get one: close the
// port, open it again with a new link and session, and if that doesn't bring it, ask for the cable to be taken out and
// put back. After a connection that was cut, wait longer: a real Pocket PC 2003 handheld took about 35 seconds to send
// it, and this hasn't been measured on Windows Mobile 5.

#include <cstddef>
#include <cstdint>
#include <memory>

namespace frondSync { class ActiveSyncSession; }

namespace frondNet {

// For one connection: once closed, the next one needs a new link and a new session. The link also closes when the
// handheld starts over, with a CLIENT once PPP is up, new PPP or another connection to port 990, and when the session
// had a link before.
class SerialSyncLink {
   public:
    // session has Transport::serial. usb is for a USB serial cable, which works the same for now.
    SerialSyncLink(std::shared_ptr<frondSync::ActiveSyncSession> session, bool usb);
    // The same as Lost.
    ~SerialSyncLink();
    SerialSyncLink(const SerialSyncLink&) = delete;
    SerialSyncLink& operator=(const SerialSyncLink&) = delete;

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
