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
// Lengths are bytes and times are milliseconds. timeoutMs is the longest one call may take. It is 0 only for a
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

    // Makes the service ready, such as by claiming its USB interface and selecting the alternate setting.
    virtual Transfer Open(unsigned timeoutMs) = 0;

    // Sends up to size bytes, never 0. The client sends the rest if done has a smaller size, but done with 0 is an
    // error. If the exact count is unknown after a failure, give the most that may have gone out, as the phone may
    // act on it. A link whose phone needs a zero length packet after a full last one adds it without counting it.
    virtual Transfer Send(const uint8_t* data, size_t size, unsigned timeoutMs) = 0;

    // Returns as soon as any bytes are there, without waiting to fill capacity, which is always receiveCapacity.
    // Over USB, ask for one packet of the endpoint's size at a time. A short packet doesn't end a reply.
    // A zero length packet is done with 0, and the client keeps waiting. Keep bytes that don't fit for the next call.
    static constexpr size_t receiveCapacity = 1024;
    virtual Transfer Receive(uint8_t* data, size_t capacity, unsigned timeoutMs) = 0;

    // The next request is the OBEX Disconnect. Some phones drop its reply soon after queuing it, so a link that
    // polls should poll fast from here and others can queue their read before sending.
    virtual void Closing() {}

    // Releases the service after the phone answered the Disconnect. Not called after a failure, so a link also
    // cleans up in its destructor.
    virtual Transfer Close(unsigned timeoutMs) = 0;

    // Makes the running call and all later ones return cancelled. Returns without waiting for that.
    virtual void Cancel() = 0;
};

// The link failed while a request was being sent or answered. The phone may have acted on that request.
struct ObexLinkError : std::runtime_error {
    ObexLinkError(ObexLink::Status status, const std::string& text) : std::runtime_error(text), status(status) {}
    const ObexLink::Status status;
};

constexpr std::string_view obexSyncMlTarget = "SYNCML-SYNC";
constexpr std::string_view obexFilesTarget{"\xf9\xec\x7b\xc4\x95\x3c\x11\xd2\x98\x4e\x52\x54\x00\xdc\x9e\x09", 16};

// One request at a time, each answered by one reply. Every failure throws std::runtime_error. A failed link, a
// malformed reply or a second reply in the same transfer leaves the client unusable, so a late reply is never
// taken for the answer to a later request.
class ObexClient {
   public:
    using Packet = std::vector<uint8_t>;

    // timeoutMs covers opening, closing and each direction of a request.
    explicit ObexClient(ObexLink& link, unsigned timeoutMs = 80000) : link(link), timeoutMs(timeoutMs) {}
    ObexClient(const ObexClient&) = delete;
    ObexClient& operator=(const ObexClient&) = delete;

    void Connect(std::string_view target) {
        if (!Reusable()) throw std::runtime_error("The phone link has to be opened again.");
        connection.clear();
        Ready(link.Open(timeoutMs));
        // OBEX 1.0, no flags, replies of up to 1024 bytes.
        Packet request{0x80, 0, 0, 0x10, 0, 4, 0};
        Header(request, 0x46, reinterpret_cast<const uint8_t*>(target.data()), target.size());
        const auto response = Exchange(std::move(request));
        Check(response, 0xa0);
        if (response.size() < 7)
            throw std::runtime_error("The phone sent a short OBEX Connect reply.");
        maxOut = Read16(response, 5);
        if (maxOut < 255) throw std::runtime_error("The phone's OBEX packet size is too small.");
        ForHeaders(response, 7, [&](uint8_t type, size_t off, size_t bytes) {
            if (type == 0xcb) connection.assign(response.begin() + off - 1, response.begin() + off + bytes);
        });
    }

    // transmitted is called once the whole object has gone out and before its reply is read. If Put throws after
    // that, the phone may have the object.
    void Put(std::string_view type, const Packet& body, const std::function<void()>& transmitted = {}) {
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
        Packet out;
        for (unsigned part = 0; part < 8192; ++part) {
            Packet request = Request(0x83);
            if (!part && !type.empty()) Type(request, type);
            const auto response = Exchange(std::move(request));
            const bool last = response.front() == 0xa0;
            if (!last) Check(response, 0x90);
            ForHeaders(response, 3, [&](uint8_t code, size_t off, size_t bytes) {
                if (code != 0x48 && code != 0x49) return;
                if (bytes > (8u << 20) - out.size()) throw std::runtime_error("The OBEX object is too large.");
                out.insert(out.end(), response.begin() + off, response.begin() + off + bytes);
            });
            if (last) return out;
        }
        throw std::runtime_error("The phone sent too many OBEX packets.");
    }

    void Disconnect() {
        link.Closing();
        Check(Exchange(Request(0x81)), 0xa0);
        Ready(link.Close(timeoutMs));
    }

    // Disconnects after a finished job. If that fails the job still counts and only Reusable changes.
    void Finish() {
        try {
            Disconnect();
        } catch (const std::exception&) {
            reusable = false;
        }
    }

    // False once the link has to be reset before its next job.
    bool Reusable() const { return reusable && answered; }

   private:
    ObexLink& link;
    const unsigned timeoutMs;
    bool reusable = true;
    bool answered = true;  // no request or reply is partly through the link
    size_t maxOut = 1024;
    Packet connection;

    class Deadline {
       public:
        explicit Deadline(unsigned ms) : limited(ms != 0), end(Clock::now() + std::chrono::milliseconds(ms)) {}
        unsigned Left() const {
            if (!limited) return 0;
            const auto left = std::chrono::ceil<std::chrono::milliseconds>(end - Clock::now()).count();
            if (left <= 0) Ready({ObexLink::Status::timeout, 0, {}});
            return unsigned(left);
        }

       private:
        using Clock = std::chrono::steady_clock;
        const bool limited;
        const Clock::time_point end;
    };

    static void Ready(const ObexLink::Transfer& result) {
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

    Packet Request(uint8_t opcode) const {
        Packet out{opcode, 0, 0};
        out.insert(out.end(), connection.begin(), connection.end());
        return out;
    }

    Packet Exchange(Packet request, const std::function<void()>* transmitted = nullptr) {
        if (!Reusable()) throw std::runtime_error("The phone link has to be opened again.");
        if (request.size() > 0xffff) throw std::runtime_error("The OBEX request is too long.");
        request[1] = request.size() >> 8;
        request[2] = request.size();
        answered = false;
        const Deadline sending(timeoutMs);
        for (size_t sent = 0; sent < request.size();) {
            const size_t left = request.size() - sent;
            const auto result = link.Send(request.data() + sent, left, sending.Left());
            sent += std::min(result.size, left);
            // All of it may be out even when the link reports a failure.
            if (sent == request.size() && transmitted && *transmitted) (*transmitted)();
            Ready(result);
            if (!result.size || result.size > left) Ready({ObexLink::Status::failed, 0, {}});
        }

        Packet response;
        const Deadline receiving(timeoutMs);
        while (response.size() < 3 || response.size() < Read16(response, 1)) {
            std::array<uint8_t, ObexLink::receiveCapacity> bytes;
            const auto result = link.Receive(bytes.data(), bytes.size(), receiving.Left());
            if (result.size > bytes.size()) Ready({ObexLink::Status::failed, 0, {}});
            response.insert(response.end(), bytes.begin(), bytes.begin() + result.size);
            // A reply that is all here still answers its request.
            if (response.size() < 3 || response.size() < Read16(response, 1)) Ready(result);
        }
        if (response.size() != Read16(response, 1)) throw std::runtime_error("Invalid OBEX packet length.");
        answered = true;
        return response;
    }

    static unsigned Read16(const Packet& bytes, size_t off) {
        return unsigned(bytes[off]) << 8 | bytes[off + 1];
    }

    static void Check(const Packet& packet, uint8_t expected) {
        if (packet.front() != expected)
            throw std::runtime_error("The phone refused the OBEX request (status " + std::to_string(packet.front()) + ").");
    }

    static void Header(Packet& packet, uint8_t id, const uint8_t* bytes, size_t size) {
        const size_t total = size + 3;
        packet.insert(packet.end(), {id, uint8_t(total >> 8), uint8_t(total)});
        if (size) packet.insert(packet.end(), bytes, bytes + size);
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
