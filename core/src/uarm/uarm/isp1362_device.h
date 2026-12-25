#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>

#include "../../common/UsbDevicePort.h"

// The ISP1362's device half, as seen by a USB host on the outside connector: the control endpoint and up to 14 more,
// their buffers and the interrupts. Programmed transfers only, no DMA. Everything runs on the emulator thread.
class Isp1362DeviceHalf {
   public:
    // line is called with the level of the device interrupt pin, which is active low.
    explicit Isp1362DeviceHalf(std::function<void(bool)> line);

    void Reset();
    // The command port and the data port, 16 bits wide.
    void Command(uint8_t value);
    uint16_t ReadData();
    void WriteData(uint16_t value);

    void SetCable(bool attached);
    bool Cable() const { return cable; }
    bool Listening() const { return cable && (mode & softConnect); }
    UsbDevicePort Port();
    // The interrupt pin again after a load.
    void Refresh() { UpdateLine(); }

    template <typename H> void State(H& h) {
        const bool was = Listening();
        for (auto& e : endpoints) {
            h.DoBuffer(e.data[0].data(), e.data[0].size()).DoBuffer(e.data[1].data(), e.data[1].size())
                .Do16(e.size[0]).Do16(e.size[1]).Do8(e.config).Do8(e.head).Do8(e.count).Do8(e.last)
                .DoBool(e.unread).DoBool(e.overwritten).DoBool(e.stalled).DoBool(e.toggle);
            e.head &= 1;
            e.count = std::min<uint8_t>(e.count, uint8_t(Buffers(e)));
            for (auto& s : e.size) s = std::min<uint16_t>(s, maxPacket);
        }
        h.DoBuffer16(plain.data(), plain.size()).Do32(interrupts).Do32(enable).Do16(mode).Do16(frame).Do16(index)
            .Do8(command).Do8(address).Do8(pendingAddress).DoBool(addressPending).DoBool(setupLocked)
            .DoBool(setupPacket).DoBool(controlActive).DoBool(cable);
        ListeningChanged(was);
    }

   private:
    using R = UsbPacketResult;
    enum : unsigned { controlOut = 0, controlIn = 1, endpointCount = 16, maxPacket = 64 };
    enum : uint16_t { softConnect = 1, interruptsOn = 8 };
    enum : uint32_t { busReset = 1 };
    struct Endpoint {
        std::array<std::array<uint8_t, maxPacket>, 2> data{};
        uint16_t size[2]{};
        uint8_t config{}, head{}, count{}, last{};  // last: the last transaction, bit 0 went well and bit 4 DATA1
        bool unread{}, overwritten{}, stalled{}, toggle{};
    };
    static unsigned Buffers(const Endpoint& e) { return e.config & 0x20 ? 2 : 1; }
    static unsigned Capacity(const Endpoint& e) { return std::min(8u << (e.config & 3), unsigned(maxPacket)); }
    static bool Usable(const Endpoint& e) { return e.config & 0x80; }
    static bool Sends(const Endpoint& e) { return e.config & 0x40; }

    uint8_t Status(unsigned index) const;
    void Complete(unsigned index);
    void BusReset();
    void UpdateLine();
    void ListeningChanged(bool was);
    UsbPacketResult HostSetup(const uint8_t* data);
    UsbPacketResult HostOut(unsigned index, const uint8_t* data, unsigned size);
    UsbPacketResult HostIn(unsigned index, uint8_t* data, unsigned* size, bool take);
    // The buffer for a host's endpoint number and direction, or 0 if none is set up.
    unsigned Find(uint8_t endpoint, bool in) const;

    std::function<void(bool)> line;
    std::array<Endpoint, endpointCount> endpoints{};
    std::array<uint16_t, 128> plain{};  // registers that only keep their value
    uint32_t interrupts{}, enable{};
    uint16_t mode{}, frame{}, index{};
    uint8_t command{}, address{}, pendingAddress{};
    bool addressPending{}, setupLocked{}, setupPacket{}, controlActive{}, cable{};
    // Host side bookkeeping, not saved.
    uint32_t enableCount{};
    void (*notify)(void*){};
    void* notifyContext{};
};
