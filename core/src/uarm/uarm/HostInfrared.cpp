#include "HostInfrared.h"
#include "HostLinkConditions.h"
#include "../../common/HardwareLab.h"
#include "soc_PXA.h"
#include "pxa_UART.h"
#include <deque>
#include <algorithm>
#include "ir/IrPhone.h"
#include "ir/IrPrinter.h"
#include "ir/IrPrinterControl.h"
#include "ir/IrSync.h"
#include "modem/PppServer.h"
#include "net/SlirpIp.h"
namespace {
class PxaInfraredPort final : public HostInfraredPort {
 public:
    explicit PxaInfraredPort(SocPXA* soc):soc(soc){}
    uint64_t Time() override {return soc->GetTime();}
    bool SetHooks(const SerialHostHooks* hooks) override {return soc->SetIrHostHooks(hooks);}
    bool PowerEnabled() override {return soc->IrPowerEnabled();}
    bool ReceiveEnabled() override {return pxaUartIrReceiveEnabled(soc->GetIrUart());}
    HostUartMode Mode() override {
        const auto state=pxaUartIrState(soc->GetIrUart());
        return {state.baud,uint32_t(state.lcr&0x3f),state.receive,state.transmit};
    }
    void Kick() override {pxaUartKick(soc->GetIrUart());}
    bool HostIoPaused() override {return soc->HostIoPaused();}
    bool Sleeping() override {return soc->PowerSleeping();}
    bool KeyboardAttached() override {return soc->KeyboardAttached();}
 private:
    SocPXA* soc;
};
}
struct HostInfrared::Impl {
    struct Phone {
        frondNet::SlirpIp network;
        frondModem::PppServer ppp{network};
        // Windows CE's direct connection (CLIENT, then PPP at once): no login prompt.
        frondModem::PppServer direct{network, {false, false}};
        frondIr::IrPhone ir{ppp, {{}, {}, &direct}};
    };
    HostInfraredPort* soc{};
    // The adapter the SocPXA forms made, and its SoC.
    std::unique_ptr<HostInfraredPort> pxaPort;
    SocPXA* pxaSoc{};
    // The adapter for soc: the one kept when it's the same SoC, else a new one in spare.
    HostInfraredPort* PxaPort(SocPXA* machine,std::unique_ptr<HostInfraredPort>& spare) {
        if (!machine) return nullptr;
        if (pxaPort && pxaSoc==machine) return pxaPort.get();
        spare=std::make_unique<PxaInfraredPort>(machine);
        return spare.get();
    }
    // After a start: keep spare when it's in use, or the old adapter has gone out of use.
    void KeepPxaPort(SocPXA* machine,std::unique_ptr<HostInfraredPort>& spare) {
        if (!spare || (pxaPort && soc==pxaPort.get())) return;
        pxaPort=std::move(spare);pxaSoc=machine;
    }
    std::unique_ptr<Phone> phone;
    std::unique_ptr<frondIr::IrPrinter> printer;
    std::unique_ptr<frondIr::IrSync> sync;
    // The phone or the HotSync PC: the peers that lose their link when the transceiver goes off.
    frondIr::IrPeer* Linked() const {
        return phone ? static_cast<frondIr::IrPeer*>(&phone->ir) : sync.get();
    }
    frondIr::IrPrinterControl printerControl;
    // The IR transceiver was on at the last Service in phone or printer mode.
    bool phoneHeard{false};
    // Guest nanoseconds for the phone, carried on across a load that moves the clock back.
    uint64_t clock{},clockMark{};
    uint64_t Now() {
        const uint64_t t=soc?soc->Time():0;
        if(t>clockMark)clock+=t-clockMark;
        clockMark=t;
        return clock;
    }
    HostLinkConditions conditions;
    bool offline{};
    HostByteLink link;
    HostSerial::Config config;
    uint64_t dropped{},discarded{};
    bool restart{};
    std::string error;
    std::deque<uint8_t> transmit;
    uint64_t transmitPeer{};
    void Flush() {
        if(transmit.empty() || !soc)return;
        if(transmitPeer!=link.PeerGeneration()){dropped+=transmit.size();transmit.clear();return;}
        // UART callbacks have already paced these bytes. Publish each frontend
        // slice, without adding another complete frame's transmission delay.
        uint8_t data[1024];size_t budget=8192;
        while(!transmit.empty() && budget){
            const size_t count=std::min({sizeof(data),transmit.size(),budget,link.SendSpace()});
            if(!count)break;
            std::copy_n(transmit.begin(),count,data);
            const size_t sent=link.SendForPeer(data,count,transmitPeer);if(!sent)break;
            for(size_t i=0;i<sent;++i)transmit.pop_front();
            budget-=sent;
        }
    }
    static uint_fast16_t Read(void* context) {
        auto& s=*static_cast<Impl*>(context);
        const auto& lab=frondLab::Current();
        if (!lab.irOnline || s.offline) return UART_CHAR_NONE;
        if (lab.irDelayMs && (!Pending(context) || !s.conditions.Ready(s.soc->Time(),lab.irDelayMs)))
            return UART_CHAR_NONE;
        auto value=Receive(context);
        s.conditions.waiting=false;
        if (value!=UART_CHAR_NONE && HostLinkConditions::Lose(s.conditions.rx,lab.irLoss)) {
            ++s.discarded;
            return UART_CHAR_NONE;
        }
        return value;
    }
    static uint_fast16_t Receive(void* context) {
        auto& s=*static_cast<Impl*>(context);
        uint8_t value;
        if(auto* peer=s.Linked()) return peer->Read(&value,1,s.Now())==1 ? value : UART_CHAR_NONE;
        if(s.printer) return s.printer->Read(&value,1,s.Now())==1 ? value : UART_CHAR_NONE;
        return s.link.Receive(&value,1)==1 ? value : UART_CHAR_NONE;
    }
    static void Write(uint_fast16_t value,void* context) {
        auto& s=*static_cast<Impl*>(context);
        const auto& lab=frondLab::Current();
        if (!lab.irOnline || s.offline || HostLinkConditions::Lose(s.conditions.tx,lab.irLoss)) {
            ++s.dropped;
            return;
        }
        if (value&~0xffu) { ++s.dropped; return; }
        // The UART paced this byte, so now is when its last bit went out.
        if (auto* peer=s.Linked()) { const uint8_t byte=uint8_t(value); peer->Write(&byte,1,s.Now()); return; }
        if (s.printer) { const uint8_t byte=uint8_t(value); s.printer->Write(&byte,1,s.Now()); return; }
        const auto generation=s.link.PeerGeneration();
        if(!s.transmit.empty() && s.transmitPeer!=generation){s.dropped+=s.transmit.size();s.transmit.clear();}
        if(!s.link.Connected()){++s.dropped;return;}
        if(s.transmit.size()>=8192){++s.dropped;return;}
        if(s.transmit.empty())s.transmitPeer=generation;
        s.transmit.push_back(uint8_t(value));
        // Publish from Service after this guest slice. Sending synchronously
        // from the last UART character can let another frontend reply before
        // the source guest has finished its transmit-to-receive turnaround.
    }
    static bool Pending(void* context) {
        auto& s=*static_cast<Impl*>(context);
        if (!frondLab::Current().irOnline || s.offline) return false;
        if (auto* peer=s.Linked()) return peer->Available(s.Now())!=0;
        if (s.printer) return s.printer->Available(s.Now())!=0;
        return s.link.PendingReceive()!=0;
    }
    static void ModeChanged(void* context) {
        auto& s=*static_cast<Impl*>(context);if (!s.soc || s.Linked() || s.printer) return;
        const auto state=s.soc->Mode();
        const auto kind=s.soc->PreserveStreamOnModeChange()
            ? s.link.GetConfig().kind : HostSerial::Kind::off;
        // Socket bytes carry no baud or format. The receiver clocks queued bytes at its own rate.
        const bool stream=(kind==HostSerial::Kind::tcp || kind==HostSerial::Kind::unixSocket);
        const uint64_t tag=stream ? 0 : (uint64_t(state.baud)<<16)|state.format;
        s.link.SetReceiveWindow(!s.offline && frondLab::Current().irOnline && s.soc->PowerEnabled() && state.receive,tag);
    }
    static void Replaced(void* context) {
        auto& s=*static_cast<Impl*>(context);
        s.conditions={};
        // The phone loses its link and call, as after a reset, sleep or load; the PC its link.
        if (auto* peer=s.Linked()) { peer->Drop(s.Now()); return; }
        // The printer throws away a job that was coming in.
        if (s.printer) { s.printer->Drop(s.Now()); return; }
        // Closing the peer, rather than just clearing the userspace queues,
        // prevents old kernel-buffered bytes entering the new guest timeline.
        s.link.Close();s.transmit.clear();s.restart=true;
    }
};
HostInfrared::HostInfrared():impl(std::make_unique<Impl>()){}
HostInfrared::~HostInfrared(){Stop();}
bool HostInfrared::Start(SocPXA* machine,const HostSerial::Config& config,std::string& error) {
    std::unique_ptr<HostInfraredPort> spare;
    const bool ok=Start(impl->PxaPort(machine,spare),config,error);
    impl->KeepPxaPort(machine,spare);
    return ok;
}
bool HostInfrared::StartPhone(SocPXA* machine,std::string& error) {
    std::unique_ptr<HostInfraredPort> spare;
    const bool ok=StartPhone(impl->PxaPort(machine,spare),error);
    impl->KeepPxaPort(machine,spare);
    return ok;
}
bool HostInfrared::StartSync(SocPXA* machine,std::string& error) {
    std::unique_ptr<HostInfraredPort> spare;
    const bool ok=StartSync(impl->PxaPort(machine,spare),error);
    impl->KeepPxaPort(machine,spare);
    return ok;
}
bool HostInfrared::StartPrinter(SocPXA* machine,std::string& error) {
    std::unique_ptr<HostInfraredPort> spare;
    const bool ok=StartPrinter(impl->PxaPort(machine,spare),error);
    impl->KeepPxaPort(machine,spare);
    return ok;
}
HostInfraredPort* HostInfrared::Port() const {return impl->soc;}
bool HostInfrared::Start(HostInfraredPort* soc,const HostSerial::Config& config,std::string& error) {
    // Another endpoint while one is on keeps the UART hooks: bytes the UART holds came from the
    // old peer and stay the guest's, as when a load replaces the peer. Taking the hooks again
    // would be refused until the guest had read them.
    if (impl->soc && impl->soc==soc && config.kind!=HostSerial::Kind::off) {
        impl->phone.reset();impl->printer.reset();impl->sync.reset();
        impl->link.Close();impl->transmit.clear();impl->restart=false;impl->error.clear();
        error.clear();impl->dropped=impl->discarded=0;impl->config={};
        if (!impl->link.Open(config,error,true)) {Stop();return false;}
        Impl::ModeChanged(impl.get());
        impl->config=impl->link.GetConfig();
        return true;
    }
    Stop();error.clear();impl->dropped=impl->discarded=0;
    if (config.kind==HostSerial::Kind::off) return true;
    if (!soc) {error="This device has no infrared port.";return false;}
    IrHostHooks hooks{impl.get(),Impl::Read,Impl::Write,Impl::Pending,Impl::Replaced,Impl::ModeChanged};
    if (!soc->SetHooks(&hooks)) {
        error="Infrared UART is busy; detach the keyboard, or wait for the Palm to finish sending.";return false;
    }
    impl->soc=soc;
    if (!impl->link.Open(config,error,true)) {Stop();return false;}
    Impl::ModeChanged(impl.get());
    impl->config=impl->link.GetConfig();
    return true;
}
bool HostInfrared::StartPhone(HostInfraredPort* soc,std::string& error) {
    error.clear();
    if (!soc) {error="This device has no infrared port.";return false;}
    auto phone=std::make_unique<Impl::Phone>();
    if (!phone->network.Valid()) {error="slirp did not start";return false;}
    if (impl->phone && impl->soc==soc) return true;
    impl->printer.reset();impl->sync.reset();
    // A host endpoint on the same machine hands its hooks over, as Start does between endpoints.
    if (impl->soc==soc) {
        impl->link.Close();impl->transmit.clear();impl->restart=false;impl->error.clear();
        impl->dropped=impl->discarded=0;impl->config={};
    } else {
        Stop();impl->dropped=impl->discarded=0;
        IrHostHooks hooks{impl.get(),Impl::Read,Impl::Write,Impl::Pending,Impl::Replaced,Impl::ModeChanged};
        if (!soc->SetHooks(&hooks)) {
            error="Infrared UART is busy; detach the keyboard, or wait for the Palm to finish sending.";return false;
        }
        impl->soc=soc;
    }
    impl->clockMark=soc->Time();
    impl->phoneHeard=false;
    impl->phone=std::move(phone);
    return true;
}
bool HostInfrared::StartPrinter(HostInfraredPort* soc,std::string& error,uint8_t baudMask,bool avoidFinalDiscoverySlot) {
    error.clear();
    if (!soc) {error="This device has no infrared port.";return false;}
    if (impl->printer && impl->soc==soc) return true;
    impl->phone.reset();impl->sync.reset();
    if (impl->soc==soc) {
        impl->link.Close();impl->transmit.clear();impl->restart=false;impl->error.clear();
        impl->dropped=impl->discarded=0;impl->config={};
    } else {
        Stop();impl->dropped=impl->discarded=0;
        IrHostHooks hooks{impl.get(),Impl::Read,Impl::Write,Impl::Pending,Impl::Replaced,Impl::ModeChanged};
        if (!soc->SetHooks(&hooks)) {
            error="Infrared UART is busy; detach the keyboard, or wait for the Palm to finish sending.";return false;
        }
        impl->soc=soc;
    }
    impl->clockMark=soc->Time();
    impl->phoneHeard=false;
    frondIr::IrPrinter::Options options;
    options.lap.baudMask=baudMask;
    options.lap.avoidFinalDiscoverySlot=avoidFinalDiscoverySlot;
    impl->printer=std::make_unique<frondIr::IrPrinter>(options);
    impl->printerControl.Reset();
    return true;
}
bool HostInfrared::StartSync(HostInfraredPort* soc,std::string& error) {
    error.clear();
    if (!soc) {error="This device has no infrared port.";return false;}
    if (impl->sync && impl->soc==soc) return true;
    impl->phone.reset();impl->printer.reset();
    if (impl->soc==soc) {
        impl->link.Close();impl->transmit.clear();impl->restart=false;impl->error.clear();
        impl->dropped=impl->discarded=0;impl->config={};
    } else {
        Stop();impl->dropped=impl->discarded=0;
        IrHostHooks hooks{impl.get(),Impl::Read,Impl::Write,Impl::Pending,Impl::Replaced,Impl::ModeChanged};
        if (!soc->SetHooks(&hooks)) {
            error="Infrared UART is busy; detach the keyboard, or wait for the Palm to finish sending.";return false;
        }
        impl->soc=soc;
    }
    impl->clockMark=soc->Time();
    impl->phoneHeard=false;
    impl->sync=std::make_unique<frondIr::IrSync>();
    return true;
}
bool HostInfrared::SyncMode() const {return bool(impl->sync);}
bool HostInfrared::PrinterMode() const {return bool(impl->printer);}
bool HostInfrared::PrinterNeedsGuest() {return impl->printer && impl->printer->NeedsGuest(impl->Now());}
bool HostInfrared::PrinterCommand(const std::string& action,const std::string& argument,std::string& result) {
    return impl->printerControl.Command(impl->printer.get(),action,argument,result);
}
bool HostInfrared::PhoneMode() const {return bool(impl->phone);}
bool HostInfrared::Active() const {return impl->phone || impl->printer || impl->sync || impl->config.kind!=HostSerial::Kind::off;}
std::string HostInfrared::PhoneStats() const {
    if (!impl->Linked() && !impl->printer) return "off";
    const auto& lap=impl->Linked() ? impl->Linked()->Lap() : impl->printer->Lap();const auto& s=lap.GetStats();
    std::string stats="frames_in="+std::to_string(s.framesIn)+" frames_out="+std::to_string(s.framesOut)+
        " bad="+std::to_string(lap.BadFrames())+" connects="+std::to_string(s.connects)+
        " resent="+std::to_string(s.resent)+" timeouts="+std::to_string(s.timeouts);
    if (impl->phone) {
        const auto& ppp=impl->phone->direct;
        stats+=" direct_lcp="+std::to_string(ppp.LcpOpen())+" direct_ipcp="+std::to_string(ppp.IpcpOpen());
        const auto& modem=impl->phone->ppp;
        stats+=" modem_lcp="+std::to_string(modem.LcpOpen())+" modem_ipcp="+std::to_string(modem.IpcpOpen());
    }
    return stats;
}
void HostInfrared::Stop() {
    impl->offline=false;impl->conditions={};
    if (impl->soc) impl->soc->SetHooks(nullptr);
    impl->phone.reset();impl->printer.reset();impl->sync.reset();
    impl->link.Close();impl->transmit.clear();impl->soc=nullptr;impl->config={};impl->restart=false;impl->error.clear();
}
void HostInfrared::Service() {
    auto* soc=impl->soc;
    if (!soc || soc->HostIoPaused()) return;
    if (!frondLab::Current().irOnline) {
        if (!impl->offline) {
            impl->offline=true;
            impl->conditions={};
            if (auto* peer=impl->Linked()) peer->Drop(impl->Now());
            else if (impl->printer) impl->printer->Drop(impl->Now());
            else {
                impl->dropped+=impl->transmit.size();
                impl->transmit.clear();
                impl->link.SetReceiveWindow(false,0);
                impl->link.Clear();
            }
        }
        return;
    }
    impl->offline=false;
    if (impl->conditions.waiting && (!soc->ReceiveEnabled() || !Impl::Pending(impl.get())))
        impl->conditions.waiting=false;
    if (soc->Sleeping()) {
        if (!impl->Linked() && !impl->printer && impl->link.IsOpen()) Impl::Replaced(impl.get());
        return;
    }
    if (impl->printer) {
        const uint64_t now=impl->Now();
        // A transceiver turned off leaves the link to the guest's disconnect time, as on frond-68k.
        impl->printer->Service(now);
        impl->printerControl.Observe(impl->printer.get());
        if (soc->PowerEnabled() && soc->ReceiveEnabled() && impl->printer->Available(now))
            soc->Kick();
        return;
    }
    if (auto* peer=impl->Linked()) {
        const uint64_t now=impl->Now();
        // A transceiver turned off (IR closed, or a reset) ends the link and drops unread answers.
        const bool heard=soc->PowerEnabled();
        if (impl->phoneHeard && !heard) peer->Drop(now);
        impl->phoneHeard=heard;
        peer->Service(now);
        // Wake the UART once an answer's turnaround time has passed.
        if (soc->PowerEnabled() && soc->ReceiveEnabled() && peer->Available(now))
            soc->Kick();
        return;
    }
    if (impl->restart) {
        impl->restart=false;
        if (soc->KeyboardAttached()) {
            soc->SetHooks(nullptr);impl->soc=nullptr;impl->config={};
            impl->error="Restored keyboard owns the infrared UART.";
            return;
        }
        if (!impl->link.Open(impl->config,impl->error,true)) return;
        Impl::ModeChanged(impl.get());
    }
    impl->Flush();
    // Register transitions update the receive generation immediately. The
    // worker samples arrivals; OS-buffered unsampled bytes have no optical time.
    Impl::ModeChanged(impl.get());
    if (soc->PowerEnabled() && soc->ReceiveEnabled() && impl->link.PendingReceive())
        soc->Kick();
}
HostSerial::Config HostInfrared::GetConfig() const {return impl->config;}
std::string HostInfrared::Endpoint() const {return impl->link.Endpoint();}
uint64_t HostInfrared::DroppedTransmit() const {return impl->dropped;}
uint64_t HostInfrared::DroppedReceive() const {return impl->discarded+impl->link.GetCounters().rxDiscarded;}
size_t HostInfrared::PendingReceive() const {return impl->link.PendingReceive();}
HostSerial::Counters HostInfrared::GetCounters() const {return impl->link.GetCounters();}
std::string HostInfrared::Describe() const {
    if (auto* peer=impl->Linked()) return peer->Describe();
    if (impl->printer) return impl->printer->Describe();
    if (impl->config.kind==HostSerial::Kind::off) return impl->error.empty()?"off":"off error: "+impl->error;
    return HostSerial::Format(impl->config)+" "+impl->link.Endpoint()+
        (impl->link.Connected()?" connected":" waiting")+
        (impl->restart?" suspended":"")+
        (impl->error.empty()?"":" error: "+impl->error);
}
