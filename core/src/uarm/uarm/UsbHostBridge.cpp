#include "UsbHostBridge.h"
#include "soc_PXA.h"
#include "x51v_board.h"
#include "soc_Ipaq210.h"
#include "soc_IMX1.h"
#include "soc_ClieHhe.h"
#include "soc_ClieTj.h"
#include "soc_S3C2442.h"
#include "soc_PalmZ22.h"
#include "soc_TungstenT.h"
#include "net/ActiveSyncSerial.h"
#include "../native/HelenSoc.h"
#include "net/DesktopLink.h"
#include "sync/ActiveSync.h"
#include <cstdio>
#include <cstring>
#include <utility>
#include "../../common/UsbHostBridge.cpp"

// The sync waiting on a Windows Mobile device's USB (see Backend::sync).
template <typename Device> static UsbHostBridge::Backend::WaitingSync ActiveSyncWait(Device* device) {
    return {[device] { return device->ActiveSync() && device->ActiveSync()->Waiting(); },
            [device](bool attached) { device->ReplugUsbCable(attached); },
            [device](const std::string& why) { if (device->ActiveSync()) device->ActiveSync()->GiveUp(why); },
            [device](uint64_t ns) { if (device->ActiveSync()) device->ActiveSync()->SetGuestTime(ns); }};
}

static UsbHostBridge::Backend PxaBackend(SocPXA* soc, UsbBusHost::Mode mode) {
    return {
        [soc, mode] {
            return UsbBusHost::ByteLink(mode) || mode == UsbBusHost::Mode::drive ? soc->GetUsbPort()
                                                                                 : soc->GetUsbProbePort();
        },
        [soc](bool attached) { soc->SetUsbTestCable(attached); },
        [soc] { return soc->UsbTestCableAttached(); },
        [soc] { return soc->UsbDefaultCableAttached(); },
        [soc] { return soc->UsbHostIoPaused(); },
        [soc] { return soc->GetTime(); },
        [soc] { soc->KickUsbHost(); },
        [soc](const UsbHostHooks* hooks) { soc->SetUsbHostHooks(hooks); },
        [soc] { return !soc->GamepadAttached() &&
                       (soc->GetDeviceType() == deviceTypeTosa || !soc->SpitzUsbDriveAttached()); },
        {}, {}, {}, {},
        mode
    };
}

bool UsbHostBridge::Start(SocPXA* soc, const Config& config, std::string& error) {
    if (!soc) return Start(Backend{}, config, error);
    if (config.kind != HostSerial::Kind::off && soc->GamepadAttached()) {
        error = "The game controller is attached; detach it first.";
        return false;
    }
    const auto mode = soc->GetDeviceType() == deviceTypeH4350 ? UsbBusHost::Mode::ipaqSerial : UsbBusHost::Mode::normal;
    if (mode == UsbBusHost::Mode::ipaqSerial && config.kind == HostSerial::Kind::syncManager) {
        error = "Use a PTY, TCP or Unix endpoint for the h4350's USB ActiveSync.";
        return false;
    }
    auto backend = PxaBackend(soc, mode);
    if (auto* board = soc->AximX51vBoard()) {
        backend.ethernetOut = [board](const uint8_t* frame, size_t size, uint64_t now) {
            board->UsbEthernetOut(frame, size, now);
        };
        backend.ethernetPoll = [board](uint64_t now, const uint8_t* mac, uint32_t link) {
            board->UsbEthernetPoll(now, mac, link);
        };
        backend.ethernetIn = [board](std::vector<uint8_t>& frame) { return board->UsbEthernetIn(frame); };
        backend.plugReadyAt = [board] { return board->UsbPlugReadyAt(); };
        backend.sync = ActiveSyncWait(board);
    }
    return Start(std::move(backend), config, error);
}

bool UsbHostBridge::StartDrive(SoC* soc, const Config& config, std::string& error) {
    auto* pxa = dynamic_cast<SocPXA*>(soc);
    if (!pxa || (pxa->GetDeviceType() != deviceTypePalmTungstenT5 && pxa->GetDeviceType() != deviceTypePalmLifeDrive)) {
        error = "This device has no USB drive mode.";
        return false;
    }
    if (config.kind != HostSerial::Kind::tcp && config.kind != HostSerial::Kind::unixSocket) {
        error = "The USB drive needs a tcp or unix endpoint.";
        return false;
    }
    return Start(PxaBackend(pxa, UsbBusHost::Mode::drive), config, error);
}

bool UsbHostBridge::StartZaurusProbe(SocPXA* soc, bool readStorage, std::string& error) {
    if (!soc || (!deviceTypeIsZaurusNand5(soc->GetDeviceType()) &&
                 (soc->GetDeviceType() != deviceTypeA300 || readStorage))) {
        error = "This Zaurus probe is unavailable on the selected device.";
        return false;
    }
    if (soc->GetDeviceType() != deviceTypeTosa && soc->SpitzUsbDriveAttached()) {
        error = "Eject the virtual USB drive first.";
        return false;
    }
    const auto mode = readStorage ? UsbBusHost::Mode::storageProbe : UsbBusHost::Mode::enumerationOnly;
    return Start(PxaBackend(soc, mode), {}, error);
}

bool UsbHostBridge::StartZaurusNetworkProbe(SocPXA* soc, std::string& error, uint16_t filesPort,
                                           std::shared_ptr<ZaurusFilesEndpoint> files) {
    if (!soc || (!deviceTypeIsZaurusNand5(soc->GetDeviceType()) && soc->GetDeviceType() != deviceTypeA300)) {
        error = "USB network probe needs a Zaurus.";
        return false;
    }
    if (soc->GetDeviceType() != deviceTypeTosa && soc->SpitzUsbDriveAttached()) {
        error = "Eject the virtual USB drive first.";
        return false;
    }
    return StartZaurusNetworkProbe(PxaBackend(soc, UsbBusHost::Mode::zaurusNetwork), error, filesPort,
                                   std::move(files));
}

bool UsbHostBridge::StartZaurusNetworkProbe(Backend backend, std::string& error, uint16_t filesPort,
                                           std::shared_ptr<ZaurusFilesEndpoint> files) {
    struct Desktop {
        uint32_t generation{0};
        std::unique_ptr<frondNet::DesktopLink> link;
    };
    auto desktop = std::make_shared<Desktop>();
    backend.mode = UsbBusHost::Mode::zaurusNetwork;
    backend.ethernetPoll = [desktop, files](uint64_t now, const uint8_t*, uint32_t generation) {
        if (!desktop->link || desktop->generation != generation) {
            if (files) files->status = 0;
            constexpr uint8_t mac[]{0x02, 0x46, 0x52, 0x4f, 0x4e, 0x44};
            desktop->link = std::make_unique<frondNet::DesktopLink>(mac, 0);
            desktop->generation = generation;
        }
        desktop->link->Poll(now);
    };
    backend.ethernetOut = [desktop, filesPort, files](const uint8_t* frame, size_t size, uint64_t now) {
        if (!desktop->link) return;
        const auto before = desktop->link->Address();
        desktop->link->Input(frame, size, now);
        const auto address = desktop->link->Address();
        if (before != address && address) {
            const auto guest = desktop->link->Server();
            std::fprintf(stderr, "usb: Sharp PC Link DHCP host %u.%u.%u.%u guest %u.%u.%u.%u\n",
                         address >> 24, address >> 16 & 255, address >> 8 & 255, address & 255,
                         guest >> 24, guest >> 16 & 255, guest >> 8 & 255, guest & 255);
            constexpr uint16_t netbiosSession = 139;
            if (files) {
                const int result = desktop->link->AddUnixTcpForward(files->path, netbiosSession);
                files->status = result ? -result : 1;
            }
            if (filesPort) {
                const int result = desktop->link->AddTcpForward(filesPort, netbiosSession);
                if (result)
                    std::fprintf(stderr, "usb: Sharp PC Link file port %u: %s\n", unsigned(filesPort), std::strerror(result));
                else
                    std::fprintf(stderr, "usb: forwarding 127.0.0.1:%u to Sharp PC Link TCP 139\n", unsigned(filesPort));
            }
        }
    };
    backend.ethernetDown = [desktop, files] {
        if (files) files->status = 0;
        desktop->link.reset();
    };
    backend.ethernetIn = [desktop](std::vector<uint8_t>& frame) {
        return desktop->link && desktop->link->Receive(frame);
    };
    return Start(std::move(backend), {}, error);
}

bool UsbHostBridge::Start(SoC* soc, const Config& config, std::string& error) {
    if (auto* pxa = dynamic_cast<SocPXA*>(soc)) return Start(pxa, config, error);
    if (auto* helen = dynamic_cast<HelenSoc*>(soc)) {
        Backend backend{};
        backend.port = [helen] { return helen->GetUsbPort(); };
        backend.cable = [helen](bool on) { helen->SetUsbCable(on); };
        backend.attached = [helen] { return helen->UsbCableAttached(); };
        backend.defaultCable = [] { return false; };
        backend.paused = [helen] { return helen->Halted(); };
        backend.time = [helen] { return helen->GetTime(); };
        backend.kick = [] {};
        backend.hooks = [helen](const UsbHostHooks* hooks) { helen->SetUsbHostHooks(hooks); };
        if (config.kind != HostSerial::Kind::off) backend.mode = UsbBusHost::Mode::enumerationOnly;
        return Start(std::move(backend), config, error);
    }

    if (auto* rx = dynamic_cast<SocS3C2442*>(soc)) {
        // The S3C2442's USB device controller on the rx1950 and rx5915.
        Backend backend{
            [rx] { return rx->GetUsbPort(); },
            [rx](bool attached) { rx->SetUsbCable(attached); },
            [rx] { return rx->UsbCableAttached(); },
            [] { return false; },
            [rx] { return rx->UsbHostIoPaused(); },
            [rx] { return rx->GetTime(); },
            [] {},  // the host ticks on guest time, at least every poll step (SocS3C2442::ScheduleHost)
            [rx](const UsbHostHooks* hooks) { rx->SetUsbHostHooks(hooks); },
            [] { return true; },
            // WM5 runs ActiveSync over RNDIS: Frond's host network behind it.
            [rx](const uint8_t* frame, size_t size, uint64_t now) { rx->UsbEthernetOut(frame, size, now); },
            [rx](uint64_t now, const uint8_t* mac, uint32_t link) { rx->UsbEthernetPoll(now, mac, link); },
            [rx](std::vector<uint8_t>& frame) { return rx->UsbEthernetIn(frame); },
            [rx] { return rx->UsbPlugReadyAt(); }
        };
        if (rx->Rx5915()) {
            // sc2440usbfn.dll sleeps 1.5 s in each port reset (0x1573788); a PC waits 5 s for the first descriptor.
            backend.firstAnswerNs = 5000000000;
            // On a new machine's first connection the RNDIS driver never answers a query sent right after INIT.
            backend.rndisQueryDelayNs = 500000000;
            // ActiveSync's other USB mode is a serial port. With no ActiveSync started its bytes wait in the guest.
            backend.serial = {
                [rx] { return rx->UsbSerialDesktop() ? size_t{4096} : 0; },
                [rx](const uint8_t* data, size_t size) {
                    auto* desktop = rx->UsbSerialDesktop();
                    if (desktop) desktop->FromDevice(data, size, rx->GetTime());
                    return desktop ? size : 0;
                },
                [rx](uint8_t* data, size_t max) {
                    auto* desktop = rx->UsbSerialDesktop();
                    return desktop ? desktop->ToDevice(data, max, rx->GetTime()) : 0;
                },
                [rx] {
                    auto* desktop = rx->UsbSerialDesktop();
                    return desktop ? desktop->Pending() : 0;
                }};
            backend.serialPoll = [rx, link = uint32_t{0}](uint64_t now, uint32_t ups) mutable {
                if (std::exchange(link, ups) != ups) rx->DropUsbSerialDesktop();
                if (auto* desktop = rx->UsbSerialDesktop()) desktop->Poll(now);
            };
        }
        backend.sync = ActiveSyncWait(rx);
        return Start(std::move(backend), config, error);
    }
    if (auto* ipaq = dynamic_cast<SocIpaq210*>(soc)) {
        Backend backend{
            [ipaq] { return ipaq->GetUsbPort(); },
            [ipaq](bool attached) { ipaq->SetUsbCable(attached); },
            [ipaq] { return ipaq->UsbCableAttached(); },
            [] { return false; },
            [ipaq] { return ipaq->UsbHostIoPaused(); },
            [ipaq] { return ipaq->GetTime(); },
            [ipaq] { ipaq->KickUsbHost(); },
            [ipaq](const UsbHostHooks* hooks) { ipaq->SetUsbHostHooks(hooks); },
            [] { return true; },
            [ipaq](const uint8_t* frame, size_t size, uint64_t now) { ipaq->UsbEthernetOut(frame, size, now); },
            [ipaq](uint64_t now, const uint8_t* mac, uint32_t link) { ipaq->UsbEthernetPoll(now, mac, link); },
            [ipaq](std::vector<uint8_t>& frame) { return ipaq->UsbEthernetIn(frame); },
            [ipaq] { return ipaq->UsbPlugReadyAt(); }
        };
        backend.sync = ActiveSyncWait(ipaq);
        return Start(std::move(backend), config, error);
    }
    if (auto* z22 = dynamic_cast<SocPalmZ22*>(soc)) {
        Backend backend{
            [z22] { return z22->GetUsbPort(); },
            [z22](bool attached) { z22->SetUsbCable(attached); },
            [z22] { return z22->UsbCableAttached(); },
            [] { return false; },
            [z22] { return z22->UsbHostIoPaused(); },
            [z22] { return z22->GetTime(); },
            [] {},
            [z22](const UsbHostHooks* hooks) { z22->SetUsbHostHooks(hooks); },
            [] { return true; },
            {}, {}, {}, {}
        };
        return Start(std::move(backend), config, error);
    }
    if (auto* clie = dynamic_cast<SocHhe*>(soc)) {
        Backend backend{
            [clie] { return clie->GetUsbPort(); },
            [clie](bool attached) { clie->SetUsbCable(attached); },
            [clie] { return clie->UsbCableAttached(); },
            [] { return false; },
            [clie] { return clie->PowerSleeping(); },
            [clie] { return clie->GetTime(); },
            [] {},  // The HHE checks the USB host deadline on each CPU slice.
            [clie](const UsbHostHooks* hooks) { clie->SetUsbHostHooks(hooks); },
            [] { return true; },
            {}, {}, {}, {}
        };
        return Start(std::move(backend), config, error);
    }
    if (auto* tj = dynamic_cast<SocClieTj*>(soc)) {
        Backend backend{
            [tj] { return tj->GetUsbPort(); },
            [tj](bool attached) { tj->SetUsbCable(attached); },
            [tj] { return tj->UsbCableAttached(); },
            [] { return false; },
            [tj] { return tj->UsbHostIoPaused(); },
            [tj] { return tj->GetTime(); },
            [] {},  // The run slices end when the host is due.
            [tj](const UsbHostHooks* hooks) { tj->SetUsbHostHooks(hooks); },
            [] { return true; },
            {}, {}, {}, {}
        };
        backend.bulkInAtOnce = true;
        return Start(std::move(backend), config, error);
    }
    if (auto* tungsten = dynamic_cast<SocTungstenT*>(soc)) {
        Backend backend{
            [tungsten] { return tungsten->GetUsbPort(); },
            [tungsten](bool attached) { tungsten->SetUsbCable(attached); },
            [tungsten] { return tungsten->UsbCableAttached(); },
            [] { return false; },
            [tungsten] { return tungsten->UsbHostIoPaused(); },
            [tungsten] { return tungsten->GetTime(); },
            [] {},
            [tungsten](const UsbHostHooks* hooks) { tungsten->SetUsbHostHooks(hooks); },
            [] { return true; },
            {}, {}, {}, {}
        };
        return Start(std::move(backend), config, error);
    }
    auto* zodiac = dynamic_cast<SocIMX1*>(soc);
    if (!zodiac) return Start(Backend{}, config, error);
    // The Zodiac's USB comes through the cradle: the cable plugs into the cradle and only reaches the
    // Zodiac while the user has it in the cradle. Off leaves the cradle as it is.
    Backend backend{
        [zodiac] { return zodiac->GetUsbPort(); },
        [zodiac](bool attached) { zodiac->SetUsbCable(attached); },
        [zodiac] { return zodiac->UsbCableAttached(); },
        [] { return false; },
        [zodiac] { return zodiac->UsbHostIoPaused(); },
        [zodiac] { return zodiac->GetTime(); },
        [] {},  // the host ticks at every run slice end
        [zodiac](const UsbHostHooks* hooks) { zodiac->SetUsbHostHooks(hooks); },
        [] { return true; },
        {}, {}, {}, {}
    };
    return Start(std::move(backend), config, error);
}
bool UsbHostBridge::NetworkLink(SoC* soc) {
    return (soc && soc->GetDeviceType() == deviceTypeAximX51v) ||
           dynamic_cast<SocS3C2442*>(soc) || dynamic_cast<SocIpaq210*>(soc) || dynamic_cast<HelenSoc*>(soc);
}
bool UsbHostBridge::StartCable(SoC* soc, std::string& error) {
    if (!NetworkLink(soc)) {
        error = "This device's USB needs a pty, tcp or unix endpoint.";
        return false;
    }
    Config config;
    config.kind = HostSerial::Kind::pty;  // not opened: only says the cable is in
    impl->cableRequest = true;
    return Start(soc, config, error);
}
