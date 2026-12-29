#ifndef FROND_USB_HOST_BRIDGE_H
#define FROND_USB_HOST_BRIDGE_H
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "../uarm/uarm/HostSerial.h"
#include "UsbHostHooks.h"
#include "UsbBusHost.h"
#include "RndisHost.h"

class SocPXA;
class SoC;

// Connects the TX or E2 USB port to a host PTY or a TCP listener on 127.0.0.1 through
// UsbBusHost: plugs the cable in (TX GPIO13, E2 GPIO35), enumerates the device and moves the bytes of its
// HotSync port both ways. Start and every load or reset unplug the cable and plug it in
// again half a second of emulated time later; checkpoint restores for reads leave it.
// The host runs in the SoC's peripheral batch on emulated time and sleeps between the
// events it needs. Off keeps TX GPIO13 low or E2 GPIO35 high, with no host on
// the bus. Every method runs on the emulator thread.
class UsbHostBridge {
   public:
    using Config = HostSerial::Config;
    static constexpr uint64_t replugNs = 500000000;

    struct Backend {
        std::function<UsbDevicePort()> port;
        std::function<void(bool)> cable;
        std::function<bool()> attached, defaultCable, paused;
        std::function<uint64_t()> time;
        std::function<void()> kick;
        std::function<void(const UsbHostHooks*)> hooks;
        std::function<bool()> canPlug;  // optional: false while something else holds the connector
        // Optional USB host network: Ethernet frames from the
        // guest, a poll of the host side at most once a millisecond with the host's MAC address (the one the
        // device gave as its permanent address for RNDIS, or null for the Zaurus) and a link generation,
        // and the frames it has for the guest.
        std::function<void(const uint8_t*, size_t, uint64_t)> ethernetOut;
        std::function<void(uint64_t, const uint8_t*, uint32_t)> ethernetPoll;
        std::function<bool(std::vector<uint8_t>&)> ethernetIn;
        // Optional: the earliest guest time the cable may go in, for a guest that has to see it out a while first.
        std::function<uint64_t()> plugReadyAt;
        UsbBusHost::Mode mode{UsbBusHost::Mode::normal};
        std::function<void()> ethernetDown{};
        // Optional: the host behind a USB serial device on StartCable. serialPoll runs once a millisecond while the
        // device is up, with the number of times it has come up.
        UsbBusHost::Link serial{};
        std::function<void(uint64_t, uint32_t)> serialPoll{};
        // How long the device may take to answer after a port reset.
        uint64_t firstAnswerNs{UsbBusHost::controlTimeoutNs};
        // The wait before the first RNDIS query.
        uint64_t rndisQueryDelayNs{0};
        // For a guest that spins until its packets are gone.
        bool bulkInAtOnce{false};
        // Optional, for Windows Mobile: a sync that waits for the handheld to connect. When the handheld stops
        // answering, the bridge takes the cable out and puts it back in, at most maxReplugs times.
        struct WaitingSync {
            std::function<bool()> waiting;
            std::function<void(bool)> cable;  // like Backend::cable, but the sync goes on
            std::function<void(const std::string&)> giveUp;
            std::function<void(uint64_t)> time{};  // the guest's time, each Service
        } sync{};
    };
    static constexpr unsigned maxReplugs = 2;
    bool Start(Backend backend, const Config& config, std::string& error);
    UsbHostBridge();
    ~UsbHostBridge();
    UsbHostBridge(const UsbHostBridge&) = delete;
    UsbHostBridge& operator=(const UsbHostBridge&) = delete;

    bool Start(SocPXA* soc, const Config& config, std::string& error);
    // The TX, E2, Zire 72 and TG50 as above, or the Zodiac's W4200 USB function through its cradle.
    bool Start(SoC* soc, const Config& config, std::string& error);
    // A device whose USB link is a network (RNDIS, the rx1950) takes the cable with no host endpoint.
    static bool NetworkLink(SoC* soc);
    // The cable in on such a device, with the host network behind it; describes as "on PHASE ...".
    bool StartCable(SoC* soc, std::string& error);
    // The host as a computer the device's drive mode is plugged into: its disks are an NBD server at config.
    bool StartDrive(SoC* soc, const Config& config, std::string& error);
    bool StartZaurusProbe(SocPXA* soc, bool readStorage, std::string& error);
    bool ArmStorageWriteCheck(UsbBusHost::StorageWriteCheck check);
    struct ZaurusFilesEndpoint {
        std::string path;
        std::atomic<int> status{0};  // 0 while waiting for DHCP, 1 when listening, -errno on failure
    };
    bool StartZaurusNetworkProbe(SocPXA* soc, std::string& error, uint16_t filesPort = 0,
                                 std::shared_ptr<ZaurusFilesEndpoint> files = {});
    bool StartZaurusNetworkProbe(Backend backend, std::string& error, uint16_t filesPort = 0,
                                 std::shared_ptr<ZaurusFilesEndpoint> files = {});
    void Stop();  // unplugs the cable and closes the endpoint
    // Like Stop, but the host endpoint (a PTY's path, a TCP port) stays open for a Start with
    // the same transport.
    void Suspend();
    void Service();  // between emulation slices

    Config GetConfig() const;
    std::string Endpoint() const;
    std::string Describe() const;  // off, or kind, endpoint, peer and USB state
    std::vector<std::string> TakeMessages();
    uint64_t RouteGeneration() const;  // changes when the endpoint is stopped or replaced
    UsbBusHost* Host();
    const UsbBusHost* Host() const;  // nullptr when off

   private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
#endif
