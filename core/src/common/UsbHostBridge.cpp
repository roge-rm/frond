#include "UsbHostBridge.h"
#include "HardwareLab.h"
#include <algorithm>
#include <utility>

#include "UsbDrive.h"

struct UsbHostBridge::Impl {
    Backend soc;
    Config config;
    HostByteLink link;
    std::unique_ptr<UsbBusHost> host;
    RndisHost rndis;
    UsbDrive drive{UsbDrive::Link{[this] { return link.SendSpace(); },
                                  [this](const uint8_t* data, size_t size) { return link.Send(data, size); },
                                  [this](uint8_t* data, size_t size) { return link.Receive(data, size); },
                                  [this] { return link.PendingReceive(); },
                                  [this] { return link.Connected() ? link.PeerGeneration() + 1 : 0; }}};
    uint64_t lastNow{0}, netPollAt{0}, routeGeneration{0};
    static constexpr uint64_t netPollNs = 1000000;
    // Suspend freezes USB frame numbers and transfer deadlines. The board and network
    // callbacks continue to see guest time, including the interval off the bus.
    bool offline{}, suspended{};
    uint64_t suspendedAt{}, pausedNs{};
    uint64_t GuestTime(uint64_t busTime) const {
        if (!busTime || busTime == UINT64_MAX) return busTime;
        return busTime + pausedNs;
    }
    bool replaced{false}, plugPending{false}, lastEnabled{false}, linkKept{false};
    // The cable in with no host endpoint: an RNDIS device's link is the network, not bytes (StartCable).
    bool cableOnly{false}, cableRequest{false};
    void StopBridge(bool keepLink);
    uint64_t plugAt{0};
    unsigned replugs{0};    // tries spent for this connection
    bool replugOut{false};  // the cable is out for a try
    std::vector<std::string> messages;
    UsbBusHost::Phase lastPhase{UsbBusHost::Phase::detached};

    // Peripheral batch, on emulated time: unplug after a load or reset, plug in when
    // due, then the host's own work.
    static void Tick(void* context, uint64_t now) {
        auto& self = *static_cast<Impl*>(context);
        if (!self.host) return;
        auto& test = frondLab::Current().usb;
        if (!test.online) {
            if (!self.offline) {
                self.offline = true;
                self.suspended = false;
                self.pausedNs = 0;
                self.host->Detach();
                self.Unplug();
                self.plugPending = self.replugOut = false;
                if (self.soc.ethernetDown) self.soc.ethernetDown();
                if (self.soc.mode != UsbBusHost::Mode::drive) self.link.Clear();
            }
            return;
        }
        if (self.offline) {
            self.offline = false;
            self.plugPending = true;
            self.plugAt = self.PlugTime(now);
            self.replugs = 0;
            if (self.soc.mode != UsbBusHost::Mode::drive) self.link.Clear();
        }
        if (self.replaced) {
            self.replaced = false;
            self.Unplug();
            self.plugPending = true;
            self.plugAt = self.PlugTime(now + replugNs);
        }
        if (self.plugPending && now >= self.plugAt) {
            self.plugPending = false;
            const bool again = std::exchange(self.replugOut, false);
            // Refused (the game controller is in): the cable stays out and the host isn't attached.
            if (self.soc.canPlug && !self.soc.canPlug()) { self.soc.cable(false); return; }
            (again ? self.soc.sync.cable : self.soc.cable)(true);
            self.host->Attach();
        }
        if (test.suspend) {
            if (!self.suspended) self.suspendedAt = now;
            self.suspended = true;
            return;
        }
        if (self.suspended) {
            self.pausedNs += now - self.suspendedAt;
            self.suspended = false;
        }
        if (test.reset && !self.plugPending && self.soc.attached()) {
            test.reset = false;
            self.host->Detach();
            if (self.soc.ethernetDown) self.soc.ethernetDown();
            if (self.soc.mode != UsbBusHost::Mode::drive) self.link.Clear();
            self.host->Attach();
        }
        self.lastNow = now;
        // RNDIS: frames from the host network enter once a millisecond.
        if (self.host->Rndis() && self.rndis.Up() && self.soc.ethernetPoll && now >= self.netPollAt) {
            self.soc.ethernetPoll(now, self.rndis.Mac(), self.rndis.GetCounters().ups);
            std::vector<uint8_t> frame;
            for (unsigned n = 0; n < 64 && self.soc.ethernetIn(frame); ++n) self.rndis.FrameToDevice(frame.data(), frame.size());
            self.netPollAt = (now / netPollNs + 1) * netPollNs;
        }
        if (self.host->ZaurusNetworkActive() && self.soc.ethernetPoll &&
            now >= std::max(self.netPollAt, self.GuestTime(self.host->ZaurusNetworkTxAt()))) {
            self.soc.ethernetPoll(now, nullptr, uint32_t(self.host->GetCounters().enumerations));
            std::vector<uint8_t> frame;
            if (self.host->ZaurusNetworkCanSend() && self.soc.ethernetIn && self.soc.ethernetIn(frame))
                self.host->ZaurusNetworkSend(frame.data(), frame.size());
            self.netPollAt = (now / netPollNs + 1) * netPollNs;
        }
        if (self.SerialUp() && now >= self.netPollAt) {
            self.soc.serialPoll(now, uint32_t(self.host->GetCounters().enumerations));
            self.netPollAt = (now / netPollNs + 1) * netPollNs;
            if (self.host->LinkWaiting()) self.host->Poke();
        }
        self.host->Tick(now - self.pausedNs);
        self.RetrySync(now);
        if (self.soc.ethernetDown && !self.host->ZaurusNetworkActive()) self.soc.ethernetDown();
    }
    static uint64_t Wake(void* context) {
        auto& self = *static_cast<Impl*>(context);
        if (!self.host) return UINT64_MAX;
        const auto& test = frondLab::Current().usb;
        if (!test.online) return self.offline ? UINT64_MAX : 0;
        if (self.offline || self.replaced || self.suspended != test.suspend) return 0;
        if (self.suspended) return UINT64_MAX;
        if ((test.reset && !self.plugPending && self.soc.attached()) || self.SyncStuck()) return 0;
        uint64_t wake = self.GuestTime(self.host->NextWake());
        if (self.host->Rndis() && self.rndis.Up() && self.soc.ethernetPoll)
            wake = std::min(wake, self.netPollAt);
        if (self.host->ZaurusNetworkActive() && self.soc.ethernetPoll)
            wake = std::min(wake, std::max(self.netPollAt, self.GuestTime(self.host->ZaurusNetworkTxAt())));
        if (self.SerialUp()) wake = std::min(wake, self.netPollAt);
        return self.plugPending ? std::min(wake, self.plugAt) : wake;
    }
    // Reset or load: the host forgets the device at once; the next tick unplugs the cable.
    // Off: a session saved while the bridge had the cable out gets it back in.
    static void Replaced(void* context) {
        auto& self = *static_cast<Impl*>(context);
        self.offline = self.suspended = false;
        self.pausedNs = 0;
        self.replaced = true;
        self.netPollAt = 0;
        if (self.host) self.host->Detach();
        if (self.soc.ethernetDown) self.soc.ethernetDown();
        // A drive client keeps its place in the protocol and gets errors.
        if (self.soc.mode != UsbBusHost::Mode::drive) self.link.Clear();
    }
    // Any guest write to the UDC.
    static void Notify(void* context) {
        auto& self = *static_cast<Impl*>(context);
        if (!self.host || self.soc.paused()) return;
        self.host->Poke();
        self.soc.kick();
    }
    uint64_t PlugTime(uint64_t at) const { return soc.plugReadyAt ? std::max(at, soc.plugReadyAt()) : at; }
    // A serial device behind StartCable's cable is up.
    bool SerialUp() const {
        return cableOnly && soc.serialPoll && host->GetPhase() == UsbBusHost::Phase::running && !host->Rndis();
    }
    bool SyncStuck() const {
        const bool dead = host->GetPhase() == UsbBusHost::Phase::failed || (host->Rndis() && rndis.Failed());
        return dead && soc.sync.waiting && !soc.paused() && soc.attached() && soc.sync.waiting();
    }
    // The handheld doesn't answer and a sync waits for it: the cable goes out and in again, then the sync
    // ends with a message. Not while asleep, or with the cable already out.
    void RetrySync(uint64_t now) {
        if (!SyncStuck()) return;
        if (replugs >= maxReplugs) {
            soc.sync.giveUp("Windows Mobile didn't answer over USB. Unplug it and try again.");
            return;
        }
        ++replugs;
        for (auto& message : host->TakeMessages()) messages.push_back(std::move(message));
        messages.push_back("usb: no answer while a sync waits, unplugging and plugging in again (" +
                           std::to_string(replugs) + " of " + std::to_string(maxReplugs) + ")");
        host->Detach();
        soc.sync.cable(false);
        replugOut = plugPending = true;
        plugAt = PlugTime(now + replugNs);
    }
    // Also when it is out for a retry, to end the sync.
    void Unplug() {
        if (soc.attached() || std::exchange(replugOut, false)) soc.cable(false);
    }
};

UsbHostBridge::UsbHostBridge() : impl(std::make_unique<Impl>()) {}
UsbHostBridge::~UsbHostBridge() { Stop(); }

bool UsbHostBridge::Start(Backend soc, const Config& config, std::string& error) {
    const bool probe = !UsbBusHost::ByteLink(soc.mode) && soc.mode != UsbBusHost::Mode::drive;
    const bool cable = impl->cableRequest || probe;
    impl->cableRequest = false;
    if (cable && !probe && config.kind != HostSerial::Kind::off && !soc.ethernetOut) {
        error = "This device's USB needs a pty, tcp or unix endpoint.";
        return false;
    }
    const bool drive = soc.mode == UsbBusHost::Mode::drive;
    const bool reuse = !cable && !drive && impl->linkKept && impl->link.IsOpen() && config.kind != HostSerial::Kind::off &&
                       HostSerial::Format(impl->link.GetConfig()) == HostSerial::Format(config);
    const bool replacingProbe = probe && impl->host && (impl->soc.attached() || impl->plugPending);
    impl->StopBridge(reuse);
    impl->linkKept = false;
    if (!soc.port || !soc.port()) {
        if (config.kind == HostSerial::Kind::off && !probe) return true;
        error = "This device has no USB port.";
        return false;
    }
    // Restore the board's disconnected-host default, also after loading a session
    // saved with a different cable level: TX GPIO13 high; E2 GPIO35 high.
    auto off = [&] {
        impl->soc = soc;
        soc.cable(soc.defaultCable());
        const UsbHostHooks hooks{impl.get(), nullptr, nullptr, Impl::Replaced};
        soc.hooks(&hooks);
    };
    if (config.kind == HostSerial::Kind::off && !probe) {
        off();
        return true;
    }
    if (cable) {
        if (impl->link.IsOpen()) impl->link.Close();
    } else {
        if (reuse) impl->link.Clear();
        // A drive client has to be told from the one before it.
        if (!reuse && !impl->link.Open(config, error, drive)) {
            off();
            return false;
        }
        if (drive) {
            impl->link.SetReceiveWindow(true, 0);
            impl->drive.LinkOpened();
        }
    }
    impl->soc = soc;
    impl->cableOnly = cable;
    const bool wasPlugged = replacingProbe || soc.attached();
    impl->Unplug();
    impl->config = cable ? Config{} : impl->link.GetConfig();
    auto* link = &impl->link;
    impl->host = std::make_unique<UsbBusHost>(
        [soc] { return soc.port(); },
        cable && soc.serial.send ? soc.serial : UsbBusHost::Link{[link] { return link->SendSpace(); },
                         [link](const uint8_t* data, size_t size) { return link->Send(data, size); },
                         [link](uint8_t* data, size_t size) { return link->Receive(data, size); },
                         [link] { return link->PendingReceive(); }},
        soc.mode);
    impl->host->SetFirstAnswer(soc.firstAnswerNs);
    impl->rndis.SetQueryDelay(soc.rndisQueryDelayNs);
    impl->host->SetBulkInAtOnce(soc.bulkInAtOnce);
    if (drive) impl->host->SetDrive(&impl->drive);
    // Let the guest see a disconnect before replugging a restored or replaced cable.
    impl->plugPending = true;
    impl->plugAt = impl->PlugTime(soc.time() + (wasPlugged ? replugNs : 0));
    impl->lastPhase = UsbBusHost::Phase::detached;
    impl->netPollAt = 0;
    if (soc.ethernetOut && soc.mode == UsbBusHost::Mode::zaurusNetwork) {
        auto* self = impl.get();
        impl->host->zaurusFrameFromDevice = [self](const uint8_t* frame, size_t size) {
            self->soc.ethernetOut(frame, size, self->lastNow);
        };
    } else if (soc.ethernetOut) {
        auto* self = impl.get();
        impl->rndis.frameFromDevice = [self](const uint8_t* frame, size_t size) {
            if (self->soc.ethernetOut) self->soc.ethernetOut(frame, size, self->lastNow);
        };
        impl->host->SetRndis(&impl->rndis);
    }
    const UsbHostHooks hooks{impl.get(), Impl::Tick, Impl::Wake, Impl::Replaced, Impl::Notify};
    soc.hooks(&hooks);
    soc.port().SetNotify(Impl::Notify, impl.get());
    soc.kick();
    return true;
}

bool UsbHostBridge::ArmStorageWriteCheck(UsbBusHost::StorageWriteCheck check) {
    return impl->host && impl->host->ArmStorageWriteCheck(std::move(check));
}

void UsbHostBridge::Stop() { impl->StopBridge(false); }
void UsbHostBridge::Suspend() { impl->StopBridge(impl->link.IsOpen()); }

void UsbHostBridge::Impl::StopBridge(bool keepLink) {
    auto* impl = this;
    if (!keepLink) linkKept = false;
    if (!impl->soc.port) {
        if (!keepLink && impl->link.IsOpen()) impl->link.Close();
        return;
    }
    impl->soc.hooks(nullptr);
    if (impl->soc.port()) impl->soc.port().SetNotify(nullptr, nullptr);
    // Restore the board default with no host on the bus.
    if (impl->host) impl->host->Detach();
    impl->soc.cable(impl->soc.defaultCable());
    impl->host.reset();
    ++routeGeneration;
    impl->rndis.Stop();
    impl->rndis.frameFromDevice = nullptr;
    if (keepLink) linkKept = true; else impl->link.Close();
    impl->soc = {};
    impl->config = {};
    impl->cableOnly = false;
    impl->replaced = impl->plugPending = impl->replugOut = false;
    impl->offline = impl->suspended = false;
    impl->pausedNs = 0;
    impl->replugs = 0;
}

void UsbHostBridge::Service() {
    auto& soc = impl->soc;
    if (!soc.port) return;
    if (soc.sync.time) soc.sync.time(soc.time());
    if (soc.paused()) {
        // Asleep after it was on the bus: no more retries.
        if (impl->host && (impl->replugs || impl->host->GetPhase() > UsbBusHost::Phase::waitEnable))
            impl->replugs = maxReplugs;
        return;
    }
    if (!impl->host) {
        // Off: restore the board cable default after a load (see Start).
        if (impl->replaced) {
            impl->replaced = false;
            soc.cable(soc.defaultCable());
        }
        return;
    }
    // The emulated-time work happens in the peripheral batch; this only wakes it when
    // a load dropped its schedule, the host side has bytes or room, or it is overdue.
    const bool enabled=soc.port().Enabled();
    if(enabled!=impl->lastEnabled) {
        impl->lastEnabled=enabled;
        impl->host->Poke();
    }
    if (impl->host->LinkWaiting()) impl->host->Poke();
    const uint64_t wake = Impl::Wake(impl.get());
    if (wake <= soc.time()) soc.kick();
    for (auto& message : impl->host->TakeMessages()) impl->messages.push_back(std::move(message));
    for (auto& message : impl->rndis.TakeMessages()) impl->messages.push_back(std::move(message));
    const auto phase = impl->host->GetPhase();
    if (phase != impl->lastPhase) {
        impl->lastPhase = phase;
        impl->messages.push_back(std::string("usb: ") + UsbBusHost::PhaseName(phase));
    }
}

UsbHostBridge::Config UsbHostBridge::GetConfig() const { return impl->config; }
std::string UsbHostBridge::Endpoint() const { return impl->link.Endpoint(); }

std::string UsbHostBridge::Describe() const {
    if (!impl->host) return "off";
    if (impl->cableOnly) {
        const char* mode = "on ";
        switch (impl->soc.mode) {
            case UsbBusHost::Mode::normal:
            case UsbBusHost::Mode::ipaqSerial: break;
            case UsbBusHost::Mode::enumerationOnly: mode = "probe "; break;
            case UsbBusHost::Mode::storageProbe: mode = "storage-probe "; break;
            case UsbBusHost::Mode::zaurusNetwork: mode = "pc-link "; break;
            case UsbBusHost::Mode::drive: mode = "drive "; break;
        }
        return std::string(mode) + UsbBusHost::PhaseName(impl->host->GetPhase()) +
               (impl->host->Rndis() ? impl->rndis.Up() ? " rndis up" : " rndis starting" : impl->SerialUp() ? " serial" : "");
    }
    if (impl->config.kind == HostSerial::Kind::syncManager)
        return std::string("sync ") + UsbBusHost::PhaseName(impl->host->GetPhase());
    return std::string(impl->config.kind == HostSerial::Kind::pty ? "pty " : impl->config.kind == HostSerial::Kind::unixSocket ? "unix " : "tcp ") + impl->link.Endpoint() +
           (impl->link.Connected() ? " connected " : " waiting ") + UsbBusHost::PhaseName(impl->host->GetPhase()) +
           (impl->host->Rndis() ? impl->rndis.Up() ? " rndis up" : " rndis starting" : "");
}

uint64_t UsbHostBridge::RouteGeneration() const { return impl->routeGeneration; }
UsbBusHost* UsbHostBridge::Host() { return impl->host.get(); }
const UsbBusHost* UsbHostBridge::Host() const { return impl->host.get(); }
std::vector<std::string> UsbHostBridge::TakeMessages() { return std::move(impl->messages); }
