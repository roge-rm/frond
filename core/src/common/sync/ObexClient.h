#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// An OBEX client over any byte link. Needs only the C++17 standard library.

namespace frondSync {

// A phone's OBEX service over USB, serial or Bluetooth. The caller owns the link and keeps it alive longer than
// its ObexClient. Cancel may come from any thread. Everything else is called from the one thread that runs the client.
//
// The client calls Open first, and Send, Receive, Closing and Close only while the service is open. It never opens it
// twice without a Close between. After a failure it makes no more calls.
//
// Lengths are bytes and times are milliseconds. timeoutMs is the time allowed for input and output. It isn't a hard
// limit on returning: Open, Close and cancelled transfers may need a little longer to clean up. It is 0 only for a
// client made with 0, where the link keeps its own limit.
//
// A link moves bytes and never looks for OBEX packets in them. The client uses the length field to put a reply
// together from any number of transfers. A link may also throw, which reaches the client's caller unchanged, but not
// from Send once the last bytes may be out.
class ObexLink {
   public:
    enum class Status {
        done,
        timeout,
        cancelled,
        disconnected,  // the cable, port or radio is gone
        failed         // still there, but refused or stalled the transfer
    };
    struct Transfer {
        Status status{Status::done};
        size_t size{0};     // bytes moved, also when the status isn't done
        std::string error;  // shown to the user, a general text if empty
    };
    virtual ~ObexLink() = default;

    // Makes the service ready, such as by claiming its USB interface and selecting the alternate setting. Discards
    // input left over from an earlier session. The client only notices an extra reply when it shares a transfer
    // with the expected one.
    virtual Transfer Open(unsigned timeoutMs) = 0;

    // Sends up to size bytes, never 0. size is always everything left of the request. The client sends the rest if
    // done has a smaller size, but done with 0 is an error. If the exact count is unknown after a failure, give the
    // most that may have gone out, as the phone may act on it.
    // A zero length packet is the link's own setting, off unless the phone needs it. Send it only once, after the
    // whole request, when that ended on a full packet, and don't count it. If it fails, report the full size with
    // the failure. NokiaUsb.h says which phones need it.
    virtual Transfer Send(const uint8_t* data, size_t size, unsigned timeoutMs) = 0;

    // Returns as soon as any bytes are there, without waiting to fill capacity, which is always receiveCapacity.
    // Over USB, ask for one packet of the IN endpoint's wMaxPacketSize at a time, which can differ from the OUT
    // endpoint's. A short packet doesn't end a reply. Keep bytes that don't fit for the next call.
    // A zero length packet is done with 0, and the client keeps waiting until timeoutMs runs out. With timeoutMs 0
    // the link must limit how many it returns in a row.
    static constexpr size_t receiveCapacity = 1024;
    virtual Transfer Receive(uint8_t* data, size_t capacity, unsigned timeoutMs) = 0;

    // The next request is the OBEX Disconnect. Some phones drop its reply soon after queuing it, so a link that
    // polls should poll fast from here and others can queue their read before sending. Only queues a read or changes
    // the polling, and never waits.
    virtual void Closing() {}

    // Releases the service after the phone answered the Disconnect or refused the Connect. Not called after a failure, so a link also
    // cleans up in its destructor.
    virtual Transfer Close(unsigned timeoutMs) = 0;

    // Latched: the running call and all later ones return cancelled. Returns without waiting for that. The running
    // call returns after it has cleaned up, with no transfer still using its buffer. It can also finish just before
    // the cancel reaches it, so it may return done, or cancelled with all of its bytes.
    virtual void Cancel() = 0;
};

// The link failed while it was opened or closed, or while a request was being sent or answered. The phone may have
// acted on that request. Also thrown for a request refused because the link failed along with the reply before it.
struct ObexLinkError : std::runtime_error {
    ObexLinkError(ObexLink::Status status, const std::string& text) : std::runtime_error(text), status(status) {}
    const ObexLink::Status status;
};

// Throws unless the link's call is done.
inline void CheckLink(const ObexLink::Transfer& result) {
    const char* text = "The phone link failed.";
    switch (result.status) {
        case ObexLink::Status::done: return;
        case ObexLink::Status::timeout: text = "The phone stopped answering."; break;
        case ObexLink::Status::cancelled: text = "Cancelled."; break;
        case ObexLink::Status::disconnected: text = "The phone was disconnected."; break;
        case ObexLink::Status::failed: break;
    }
    throw ObexLinkError(result.status, result.error.empty() ? text : result.error);
}

// The phone answered a request with something other than success.
struct ObexRefusal : std::runtime_error {
    explicit ObexRefusal(uint8_t status)
        : std::runtime_error("The phone refused the OBEX request (status " + std::to_string(status) + ")."), status(status) {}
    const uint8_t status;  // the OBEX response code, with the final bit
};

constexpr std::string_view obexSyncMlTarget = "SYNCML-SYNC";
constexpr std::string_view obexFilesTarget{"\xf9\xec\x7b\xc4\x95\x3c\x11\xd2\x98\x4e\x52\x54\x00\xdc\x9e\x09", 16};

// One request at a time, each answered by one reply. Every failure throws std::runtime_error.
//
// A request the phone refuses leaves the client usable. The client is spent after any failed Open, Close or
// Disconnect, any link failure, a malformed reply, a second reply in the same transfer or an object that is too large.
// It then refuses every call without touching the link, so a late reply is never taken for the answer to a later
// request. The link has to be reset and given a new client.
//
// A whole reply counts even if the link was cancelled, disconnected or failed along with it. That call succeeds and
// the client is spent. Only Disconnect still throws, as the service can't be closed any more.
class ObexClient {
   public:
    using Packet = std::vector<uint8_t>;

    // timeoutMs covers opening, closing and each direction of a request.
    explicit ObexClient(ObexLink& link, unsigned timeoutMs = 80000) : link(link), timeoutMs(timeoutMs) {}
    ObexClient(const ObexClient&) = delete;
    ObexClient& operator=(const ObexClient&) = delete;

    // Opens the link and connects to target. If the phone refuses, the link stays open and Connect can be called
    // again, with the same target or another, without opening it again. Also works again after Disconnect.
    void Connect(std::string_view target) {
        Usable();
        if (state == State::connected) throw std::runtime_error("The phone is already connected.");
        if (state == State::closed) {
            spent = true;
            CheckLink(link.Open(timeoutMs));
            spent = false;
            state = State::open;
        }
        connection.clear();
        named = false;
        // OBEX 1.0, no flags, and the largest reply.
        Packet request{0x80, 0, 0, 0x10, 0, maxReply >> 8, maxReply & 255};
        Header(request, 0x46, reinterpret_cast<const uint8_t*>(target.data()), target.size());
        const auto response = Exchange(std::move(request));
        Check(response, 0xa0);
        Parse([&] {
            if (response.size() < 7)
                throw std::runtime_error("The phone sent a short OBEX Connect reply.");
            maxOut = Read16(response, 5);
            if (maxOut < 255) throw std::runtime_error("The phone's OBEX packet size is too small.");
            ForHeaders(response, 7, [&](uint8_t type, size_t off, size_t bytes) {
                if (type == 0xcb) connection.assign(response.begin() + off - 1, response.begin() + off + bytes);
                if (type == 0x4a)
                    named = bytes == target.size() && std::equal(target.begin(), target.end(), response.begin() + off,
                                                                 [](char a, uint8_t b) { return uint8_t(a) == b; });
            });
        });
        state = State::connected;
    }

    // Whether the phone's last Connect reply named the target, as OBEX asks. Some phones accept any without that.
    bool TargetNamed() const { return named; }

    // transmitted is called once the whole object has gone out and before its reply is read. If Put throws after
    // that, the phone may have the object.
    void Put(std::string_view type, const Packet& body, const std::function<void()>& transmitted = {}) {
        Connected();
        size_t offset = 0;
        do {
            Packet request = Request(0x02);
            if (offset == 0) Type(request, type);
            if (request.size() + 3 >= maxOut) throw std::runtime_error("The OBEX type is too long.");
            const size_t count = std::min(body.size() - offset, maxOut - request.size() - 3);
            const bool last = offset + count == body.size();
            request[0] = last ? 0x82 : 0x02;
            Header(request, last ? 0x49 : 0x48, count ? body.data() + offset : nullptr, count);
            const auto response = Exchange(std::move(request), last ? &transmitted : nullptr);
            Check(response, last ? 0xa0 : 0x90);
            offset += count;
        } while (offset < body.size());
    }

    Packet Get(std::string_view type = {}) {
        Connected();
        Packet out;
        for (unsigned part = 0; part < 8192; ++part) {
            Packet request = Request(0x83);
            if (!part && !type.empty()) Type(request, type);
            const auto response = Exchange(std::move(request));
            const bool last = response.front() == 0xa0;
            if (!last) Check(response, 0x90);
            Parse([&] {
                ForHeaders(response, 3, [&](uint8_t code, size_t off, size_t bytes) {
                    if (code != 0x48 && code != 0x49) return;
                    if (bytes > (8u << 20) - out.size()) throw std::runtime_error("The OBEX object is too large.");
                    out.insert(out.end(), response.begin() + off, response.begin() + off + bytes);
                });
            });
            if (last) return out;
        }
        spent = true;
        throw std::runtime_error("The phone sent too many OBEX packets.");
    }

    // The calls below are for a files service (obexFilesTarget). Names are UTF-16, without folders. sent is called once
    // the whole of a request that changes something may have gone out. If the call throws after that and it's no
    // ObexRefusal, the phone may have done it.
    using Sent = std::function<void()>;
    enum class Folder { root, up, into, make };  // make also goes into it

    void Go(Folder to, const std::u16string& name = {}, const Sent& sent = {}) {
        Connected();
        Packet request{0x85, 0, 0, uint8_t(to == Folder::up ? 3 : to == Folder::make ? 0 : 2), 0};
        request.insert(request.end(), connection.begin(), connection.end());
        if (to != Folder::up) Name(request, name);
        Check(Exchange(std::move(request), to == Folder::make ? &sent : nullptr), 0xa0);
    }

    // The file in the current folder, in parts. False if take stopped it, and then the phone was told to as well.
    bool GetFile(const std::u16string& name, const std::function<bool(const uint8_t*, size_t)>& take) {
        Connected();
        for (unsigned part = 0, empty = 0;; ++part) {
            Packet request = Request(0x83);
            if (!part) Name(request, name);
            const auto response = Exchange(std::move(request));
            const bool last = response.front() == 0xa0;
            if (!last) Check(response, 0x90);
            Packet body;
            Parse([&] {
                ForHeaders(response, 3, [&](uint8_t code, size_t off, size_t bytes) {
                    if (code == 0x48 || code == 0x49) body.insert(body.end(), response.begin() + off, response.begin() + off + bytes);
                });
                if (body.empty() && ++empty > 64) throw std::runtime_error("The phone sent too many empty OBEX packets.");
            });
            if (!body.empty()) empty = 0;
            if (!body.empty() && !take(body.data(), body.size())) {
                if (!last) Abort();
                return false;
            }
            if (last) return true;
        }
    }

    // Sends a file to the current folder. give fills in the next part and returns its size, 0 at the end and -1 to stop.
    // False if it did, and then the phone was told to drop what it got. A phone may replace a file of that name
    // without a word. time is the file's, as 20060101T090004Z. Without it the Nokia 9300 writes a date in 2048.
    bool PutFile(const std::u16string& name, const std::function<long(uint8_t*, size_t)>& give, const Sent& sent = {},
                 std::string_view time = {}) {
        Connected();
        for (bool first = true;; first = false) {
            Packet request = Request(0x02);
            if (first) Name(request, name);
            if (first && !time.empty()) Header(request, 0x44, reinterpret_cast<const uint8_t*>(time.data()), time.size());
            if (request.size() + 3 >= maxOut) throw std::runtime_error("The name is too long for the phone.");
            Packet part(std::min(maxOut, largestPart) - request.size() - 3);
            const long count = give(part.data(), part.size());
            if (count < 0 || size_t(count) > part.size()) {
                if (!first) Abort();
                return false;
            }
            if (!count) request[0] = 0x82;
            Header(request, count ? 0x48 : 0x49, part.data(), size_t(count));
            const auto response = Exchange(std::move(request), count ? nullptr : &sent);
            Check(response, count ? 0x90 : 0xa0);
            if (!count) return true;
        }
    }

    // A file or folder in the current one. Some phones delete a folder with all that's in it.
    void Delete(const std::u16string& name, const Sent& sent = {}) {
        Connected();
        Packet request = Request(0x82);
        Name(request, name);
        Check(Exchange(std::move(request), &sent), 0xa0);
    }

    // While on, every request that could change the phone throws before it reaches the link.
    void SetReadOnly(bool on) { readOnly = on; }

    void Disconnect() {
        Connected();
        try {
            link.Closing();
            Check(Exchange(Request(0x81)), 0xa0);
            CloseLink();
        } catch (...) {
            spent = true;
            throw;
        }
    }

    // Disconnects after a finished job, or only closes the link after a refused Connect. If that fails the job still
    // counts and only Reusable changes.
    void Finish() {
        try {
            if (state == State::open) CloseLink();
            else Disconnect();
        } catch (const std::exception&) {
        }
    }

    // False once the client is spent and the link has to be reset before its next job.
    bool Reusable() const { return !spent; }

   private:
    enum class State { closed, open, connected };  // open has the link ready but no OBEX connection
    static constexpr size_t maxReply = 1024;       // told to the phone, which counts the whole packet
    static constexpr size_t largestPart = 16384;   // so a cancel doesn't wait long, whatever the phone takes

    ObexLink& link;
    const unsigned timeoutMs;
    State state = State::closed;
    bool spent = false;
    ObexLink::Transfer late;  // the failure that came along with a whole reply
    bool named = false;
    bool readOnly = false;
    size_t maxOut = 1024;
    Packet connection;

    void Usable() const {
        CheckLink(late);
        if (spent) throw std::runtime_error("The phone link has to be opened again.");
    }
    void Connected() const {
        Usable();
        if (state != State::connected) throw std::runtime_error("The phone isn't connected.");
    }

    void CloseLink() {
        Usable();
        spent = true;
        CheckLink(link.Close(timeoutMs));
        spent = false;
        state = State::closed;
    }

    // Reads a reply's contents. The client is spent if that throws.
    template <class Read>
    void Parse(Read read) {
        const bool before = std::exchange(spent, true);
        read();
        spent = before;
    }

    class Deadline {
       public:
        explicit Deadline(unsigned ms) : limited(ms != 0), end(Clock::now() + std::chrono::milliseconds(ms)) {}
        unsigned Left() const {
            if (!limited) return 0;
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now()).count();
            if (left <= 0) CheckLink({ObexLink::Status::timeout, 0, {}});
            return unsigned(left);
        }

       private:
        using Clock = std::chrono::steady_clock;
        const bool limited;
        const Clock::time_point end;
    };

    // Ends a Get or Put that isn't done.
    void Abort() {
        const auto response = Exchange(Request(0xff));
        if (response.front() == 0xa0) return;
        spent = true;
        throw ObexRefusal(response.front());
    }

    Packet Request(uint8_t opcode) const {
        Packet out{opcode, 0, 0};
        out.insert(out.end(), connection.begin(), connection.end());
        return out;
    }

    Packet Exchange(Packet request, const std::function<void()>* transmitted = nullptr) {
        Usable();
        if (request.size() > 0xffff) throw std::runtime_error("The OBEX request is too long.");
        if (readOnly) {
            const auto op = request[0] & 0x7f;
            const bool reads = op == 0 || op == 1 || op == 3 || op == 0x7f || (op == 5 && (request[3] & 2));
            if (!reads) throw std::logic_error("The phone is open for reading only.");
        }
        request[1] = request.size() >> 8;
        request[2] = request.size();
        spent = true;
        const Deadline sending(timeoutMs);
        for (size_t sent = 0; sent < request.size();) {
            const size_t left = request.size() - sent;
            const auto result = link.Send(request.data() + sent, left, sending.Left());
            sent += std::min(result.size, left);
            // All of it may be out even when the link reports a failure.
            if (sent == request.size() && transmitted && *transmitted) (*transmitted)();
            CheckLink(result);
            if (!result.size || result.size > left) CheckLink({ObexLink::Status::failed, 0, {}});
        }

        Packet response;
        ObexLink::Transfer result;
        const Deadline receiving(timeoutMs);
        while (!Whole(response)) {
            std::array<uint8_t, ObexLink::receiveCapacity> bytes;
            result = link.Receive(bytes.data(), bytes.size(), receiving.Left());
            if (result.size > bytes.size()) CheckLink({ObexLink::Status::failed, 0, {}});
            response.insert(response.end(), bytes.begin(), bytes.begin() + result.size);
            // A reply that is all here still answers its request.
            if (!Whole(response)) CheckLink(result);
        }
        if (response.size() != Read16(response, 1)) throw std::runtime_error("Invalid OBEX packet length.");
        // Running out of time as the reply came in does no harm.
        if (result.status == ObexLink::Status::done || result.status == ObexLink::Status::timeout) spent = false;
        else late = std::move(result);
        return response;
    }

    // Whether the reply is all here. Throws as soon as its length can't be right.
    static bool Whole(const Packet& response) {
        if (response.size() < 3) return false;
        const size_t length = Read16(response, 1);
        if (length < 3 || length > maxReply) throw std::runtime_error("Invalid OBEX packet length.");
        return response.size() >= length;
    }

    static unsigned Read16(const Packet& bytes, size_t off) {
        return unsigned(bytes[off]) << 8 | bytes[off + 1];
    }

    static void Check(const Packet& packet, uint8_t expected) {
        if (packet.front() != expected) throw ObexRefusal(packet.front());
    }

    static void Header(Packet& packet, uint8_t id, const uint8_t* bytes, size_t size) {
        const size_t total = size + 3;
        packet.insert(packet.end(), {id, uint8_t(total >> 8), uint8_t(total)});
        if (size) packet.insert(packet.end(), bytes, bytes + size);
    }

    static void Name(Packet& packet, const std::u16string& name) {
        Packet value;
        for (const auto unit : name) value.insert(value.end(), {uint8_t(unit >> 8), uint8_t(unit)});
        if (!name.empty()) value.insert(value.end(), 2, 0);
        Header(packet, 0x01, value.data(), value.size());
    }

    static void Type(Packet& packet, std::string_view type) {
        Packet value(type.begin(), type.end());
        value.push_back(0);
        Header(packet, 0x42, value.data(), value.size());
    }

    template <class Visit>
    static void ForHeaders(const Packet& packet, size_t offset, Visit visit) {
        for (size_t off = offset; off < packet.size();) {
            const uint8_t id = packet[off];
            size_t prefix = 1, length = id >= 0xc0 ? 5 : 2;
            if (id < 0x80) {
                prefix = 3;
                if (packet.size() - off < prefix) throw std::runtime_error("Short OBEX header.");
                length = Read16(packet, off + 1);
            }
            if (length < prefix || length > packet.size() - off) throw std::runtime_error("Invalid OBEX header length.");
            visit(id, off + prefix, length - prefix);
            off += length;
        }
    }
};

}  // namespace frondSync
