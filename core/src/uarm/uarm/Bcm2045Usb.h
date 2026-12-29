#ifndef FROND_BCM2045_USB_H
#define FROND_BCM2045_USB_H

#include "Bcm2045.h"
#include "pxa270_OHCI.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

// The BCM2045's USB transport: HCI commands on the control pipe, events on interrupt endpoint 1 and ACL data on bulk
// endpoint 2. The voice interface has its alternates and no data: its isochronous endpoints are never served. Runs on
// the machine's thread.
class Bcm2045Usb final : public Pxa270Ohci::Device {
   public:
    using Address = Bcm2045::Address;
    Bcm2045Usb() = default;
    explicit Bcm2045Usb(uint16_t product) : product(product), radio(product == 0x2045) {}

    // Called as the pins change, and each guest millisecond while the chip is on.
    void Poll(bool power, uint64_t now);
    bool HostWake(uint64_t now);
    bool Powered() const { return powered; }
    // While temporary guest work runs the chip answers nothing, so the host's link is left as it is.
    void SetPaused(bool value) { paused = value; }

    bool SetBackend(const std::string& endpoint, std::string& error);
    std::string State() const { return radio.State(); }
    // After a load or a reset: the host's link is gone, and the guest has to switch the radio off and on.
    void StateReplaced();

    int Packet(unsigned address, unsigned endpoint, unsigned pid, uint8_t* data, unsigned length) override;
    void Reset() override;

    // The made-up device address, kept from the first host link on, and the bus session.
    template <class A> void state(A& a) {
        a.DoBuffer(address.data(), address.size());
        bus.state(a);
    }
    bool stateValid() const { return bus.valid(); }
    // Another one's saved state, keeping this one's host side.
    void take(const Bcm2045Usb& other, bool power);

   private:
    // The most bytes one command has: opcode, length and 255 parameters.
    static constexpr size_t maxCommand = 258, maxReply = 256;
    static constexpr size_t minCommand = 3;
    static constexpr size_t maxAcl = 4 + 65535, maxWaiting = 64;
    enum class Phase : uint8_t { idle, dataIn, dataOut, statusIn, statusOut };
    struct Bus {
        uint8_t address = 0, configuration = 0, voice = 0;
        uint8_t nextAddress = 0, nextConfiguration = 0, nextVoice = 0;
        Phase phase = Phase::idle;
        uint16_t expected = 0, sent = 0;
        bool zero = false;
        // The control transfer's data, either way.
        std::vector<uint8_t> data;

        template <class A> void state(A& a) {
            uint8_t p = uint8_t(phase);
            a.Do8(address).Do8(configuration).Do8(voice).Do8(nextAddress).Do8(nextConfiguration).Do8(nextVoice).Do8(p);
            phase = Phase(p);
            a.Do16(expected).Do16(sent).DoBool(zero).DoVector(data, std::max(maxCommand, maxReply));
        }
        bool valid() const {
            return address < 128 && nextAddress < 128 && configuration <= 1 && nextConfiguration <= 1 && voice <= 5 &&
                   nextVoice <= 5 && phase <= Phase::statusOut && expected <= maxCommand && sent <= data.size() &&
                   (phase != Phase::dataOut || (expected >= minCommand && data.size() < expected)) &&
                   (phase != Phase::statusIn || (data.size() == expected && (!expected || expected >= minCommand)));
        }
    };
    // Frames for the guest on one pipe.
    struct Pipe {
        std::deque<std::vector<uint8_t>> frames;
        size_t sent = 0;
        int read(uint8_t* data, unsigned length, unsigned packet);
        void clear() { frames.clear(); sent = 0; }
    };

    int Setup(const uint8_t* data, unsigned length);
    int Control(unsigned pid, uint8_t* data, unsigned length);
    int AclOut(const uint8_t* data, unsigned length);
    void Send(uint8_t type, const std::vector<uint8_t>& bytes);
    void Collect();
    void ClearData();

    uint16_t product = 0x2039;
    Bcm2045 radio;
    Address address{};
    Bus bus;
    bool powered = false, paused = false;
    std::vector<uint8_t> incoming, acl;
    Pipe events, received;
};

#endif
