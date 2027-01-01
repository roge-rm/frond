#ifndef FROND_DEVICE_LINK_H
#define FROND_DEVICE_LINK_H

// What a device session talks through. The caller supplies one: a real port, or an emulated one. Everything
// but Wake and Close is called on the session's own thread. The link has to outlive its session.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace frondDevice {

// Any link's waits and clock.
class Link {
   public:
    virtual ~Link() = default;
    // Ends the wait running now, which returns 0, and leaves the link usable. With none running the next wait ends
    // at once, so a wake is never lost. Any thread.
    virtual void Wake() = 0;
    // Ends every wait for good: they return -1 from now on. Any thread.
    virtual void Close() = 0;
    // The clock its waits count in, in nanoseconds; never goes back. An emulated port can answer guest time.
    virtual uint64_t NowNs() const {
        return uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count());
    }
};

// Bytes in order both ways: a serial line or one network connection.
class ByteLink : public Link {
   public:
    // Waits up to timeoutMs for bytes. The count, 0 on a timeout or a wake, -1 once closed or lost.
    virtual long Read(uint8_t* out, size_t max, int timeoutMs) = 0;
    // Takes what it has room for, waiting up to timeoutMs for some. Returns as Read does.
    virtual long Write(const uint8_t* data, size_t size, int timeoutMs) = 0;
};

struct SerialSetup {
    enum class Parity { none, even, odd };
    unsigned speed{115200};
    unsigned dataBits{8}, stopBits{1};
    Parity parity{Parity::none};
    bool rtsCts{false};  // the port handles RTS and CTS itself; rts below is then ignored
    bool dtr{true}, rts{true};
};

class SerialLink : public ByteLink {
   public:
    // False when the port can't do it.
    virtual bool Configure(const SerialSetup& setup) = 0;
    // For devices that need the lines timed.
    virtual bool SetDtr(bool on) = 0;
    virtual bool SetRts(bool on) = 0;
};

// One USB device. Interfaces are found by class, never by a fixed number. No adapter uses it yet.
class UsbLink : public Link {
   public:
    struct Endpoint {
        uint8_t address{0};  // bit 7 set for IN
        uint8_t type{0};     // 0 control, 1 isochronous, 2 bulk, 3 interrupt
        uint16_t maxPacket{0};
    };
    struct Interface {
        uint8_t number{0}, alternate{0}, classCode{0}, subclass{0}, protocol{0};
        std::vector<Endpoint> endpoints;
    };
    virtual uint16_t Vendor() const = 0;
    virtual uint16_t Product() const = 0;
    // Every alternate setting of every interface.
    virtual std::vector<Interface> Interfaces() = 0;
    virtual bool Claim(uint8_t interface) = 0;
    virtual void Release(uint8_t interface) = 0;
    virtual bool SetAlternate(uint8_t interface, uint8_t alternate) = 0;
    // The direction is bit 7 of requestType. The count moved, 0 on a timeout or a wake, -1 on an error.
    virtual long Control(uint8_t requestType, uint8_t request, uint16_t value, uint16_t index, uint8_t* data,
                         uint16_t size, int timeoutMs) = 0;
    virtual long BulkIn(uint8_t endpoint, uint8_t* out, size_t max, int timeoutMs) = 0;
    virtual long BulkOut(uint8_t endpoint, const uint8_t* data, size_t size, int timeoutMs) = 0;
    virtual bool ClearHalt(uint8_t endpoint) = 0;
    virtual bool Reset() = 0;
};

// A device reached over IP, through PPP, a USB network or Wi-Fi. Its connections and listeners are apart, so file
// calls and a listener the device calls back to can be open at the same time. No adapter uses it yet.
class NetworkLink : public Link {
   public:
    class Listener : public Link {
       public:
        virtual uint16_t Port() const = 0;
        // The next connection from the device, null on a timeout, a wake or once closed.
        virtual std::unique_ptr<ByteLink> Accept(int timeoutMs) = 0;
    };
    // Null when it can't connect in time.
    virtual std::unique_ptr<ByteLink> Connect(uint16_t port, int timeoutMs) = 0;
    // Null when the port is taken; 0 picks one.
    virtual std::unique_ptr<Listener> Listen(uint16_t port) = 0;
    // This side's address as the device reaches it.
    virtual std::string LocalAddress() const = 0;
};

}  // namespace frondDevice

#endif
