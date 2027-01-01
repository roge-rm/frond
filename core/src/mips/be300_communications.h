#pragma once
#include "../uarm/uarm/hplx_pc_uart.h"
#include "../uarm/uarm/spitz_cf_ethernet.h"

// The machine owns the card and its peer. Keep both alive until ejection.
struct Be300Communications {
    enum Kind : uint8_t { Ethernet = 1, Modem = 2 };
    const Kind kind;
    uint8_t option{};
    uint64_t ns{}, fraction{};
    SpitzCfEthernet nic;
    SpitzCfEthernet::Transmit transmit{};
    void* context{};
    HpLx::PcUart uart;
    void (*service)(void*){};
    void (*disconnect)(void*){};

    explicit Be300Communications(Kind k) : kind(k), uart(&ns, [](void* p){return *static_cast<uint64_t*>(p);}) {}
    Be300Communications(const Be300Communications&) = delete;
    bool irq() const {return kind==Ethernet ? nic.Irq() : uart.Irq();}
    bool advance(unsigned clocks,unsigned hz) {
        fraction+=uint64_t(clocks)*1000000000;
        if (fraction < uint64_t(hz)*10000) return false;
        ns+=fraction/hz;
        fraction%=hz;
        if(service) service(context);
        if(kind==Modem) uart.Poll();
        return true;
    }
    template<class A> void state(A& a) {
        a.Do8(option).Do64(ns).Do64(fraction);
        if(kind==Ethernet) nic.SaveLoad(a);
        else uart.SaveLoad(a,true);
    }
    // The callback keeps Ethernet backend dependencies out of standalone boot probes.
    using Access = uint64_t(*)(Be300Communications&,unsigned,unsigned,bool,uint64_t);
    Access access = [](Be300Communications& card,unsigned a,unsigned n,bool write,uint64_t v) -> uint64_t {
        static constexpr uint8_t modemCis[] = {
            1,2,0,255, 0x15,23,4,1,'F','r','o','n','d',0,'P','C',' ','C','a','r','d',' ','M','o','d','e','m',0,255,
            0x21,2,2,0, 0x22,4,0,2,0,0, 0x1a,5,1,1,0,2,1,
            0x1b,11,0xc1,1,0x18,0xa3,0x60,0xf8,2,7,0x30,0xff,0xff, 0x14,0,255};
        if(a>=0xd000) {
            unsigned off=a-0xd000;
            if(off==0x200) {
                if(write) {
                    card.option=v;
                    if(v&128) {
                        if(card.kind==Ethernet) card.nic.Reset();
                        else card.uart.Reset();
                    }
                }
                return card.option;
            }
            if(card.kind==Ethernet) return SpitzCfEthernet::SocketLpeAttribute(off);
            return !(off&1)&&off/2<sizeof modemCis ? modemCis[off/2] : 255;
        }
        if(card.kind==Modem) {
            if(write) card.uart.WriteRegister(a&7,v);
            return write ? 0 : card.uart.ReadRegister(a&7);
        }
        uint8_t data[8]{};
        if(!n || n>sizeof data) return 0;
        for(unsigned i=0;i<n;++i) data[i]=v>>(8*i);
        card.nic.Access(a&31,write,data,n,card.transmit,card.context);
        v=0;
        while(n) v=v<<8|data[--n];
        return v;
    };
};
