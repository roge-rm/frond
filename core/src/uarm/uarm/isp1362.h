#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "get_emu_time.h"
#include "isp1362_device.h"
#include "reschedule.h"

// A device wired to the host's second port. Everything runs on the emulator thread.
class Isp1362Device {
   public:
    enum : int { nak = -1, stall = -2, silent = -3 };
    virtual ~Isp1362Device() = default;
    virtual bool Connected() const = 0;
    virtual void BusReset() = 0;
    // One transaction each. In returns the bytes sent, the others 0, or one of the codes above.
    virtual int Setup(unsigned address, const uint8_t packet[8]) = 0;
    virtual int In(unsigned address, unsigned endpoint, uint8_t* data, unsigned size) = 0;
    virtual int Out(unsigned address, unsigned endpoint, const uint8_t* data, unsigned size) = 0;
    // Whether In would answer with something other than NAK.
    virtual bool InReady(unsigned address, unsigned endpoint) const = 0;
};

// Philips ISP1362, the host half: OHCI style registers, the root hub, 4 KB of buffer memory and the interrupt and
// bulk/control transfer lists. Port 1 is the outside connector, where nothing is ever attached for this host. The OTG
// block has its registers, its timer and the connector's pins. The device half is in isp1362_device.h. No isochronous
// transfers.
class Isp1362 {
   public:
    static constexpr uint32_t size = 0x10;

    // The lines are called with the levels of the host and device interrupt pins, which are active low.
    Isp1362(GetEmuTime, Reschedule, std::function<void(bool)> line, std::function<void(bool)> deviceLine);

    void Attach(Isp1362Device* next) { port2 = next; }
    // A cable to a computer in the outside connector.
    void SetCable(bool attached);
    Isp1362DeviceHalf& DeviceHalf() { return deviceHalf; }
    static bool Access(void* context, uint32_t address, uint_fast8_t size, bool write, void* data);
    void Reset();
    void Periodic();
    bool TaskRequired() const;
    // The interrupt pin again after a load.
    void Refresh();

    template <typename H> void State(H& h) {
        h.Do16(command).Do16(half).Do16(latch).DoBuffer16(plain.data(), plain.size()).DoBuffer32(wide.data(), wide.size())
            .DoBuffer(memory.data(), memory.size()).Do32(portStatus[0]).Do32(portStatus[1]).Do64(resetEnd)
            .Do64(timerEnd).Do64(busyUntil).Do64(frameBase).Do32(pointer).Do32(left).Do32(next);
        half &= 1;
        pointer &= uint32_t(memory.size() - 1);
        next &= 31;
        command &= 0xff;
        deviceHalf.State(h);
    }

   private:
    enum : uint32_t { hostData = 0x0, hostCommand = 0x4, deviceData = 0x8, deviceCommandPort = 0xc };
    enum : unsigned { control = 0x01, commandStatus = 0x02, interruptStatus = 0x03, interruptEnable = 0x04,
                      interruptDisable = 0x05, frameRemaining = 0x0e, frameNumber = 0x0f, rootHubA = 0x12,
                      rootHubStatus = 0x14, port1 = 0x15, port2Register = 0x16, intlDone = 0x17, intlSkip = 0x18,
                      intlLast = 0x19, intlCurrent = 0x1a, atlDone = 0x1b, atlSkip = 0x1c, atlLast = 0x1d,
                      atlCurrent = 0x1e, hardware = 0x20, pinInterrupt = 0x24, pinEnable = 0x25, chip = 0x27, softReset = 0x29,
                      bufferStatus = 0x2c, directAddress = 0x32, directData = 0x45, intlBlock = 0x53,
                      atlBlock = 0x54, intlSize = 0x33, istlSize = 0x30, otgStatus = 0x67, otgInterrupt = 0x68,
                      otgEnable = 0x69, otgTimer = 0x6a };
    enum : uint32_t { opr = 0x10, intl = 0x80, atl = 0x100, otg = 0x200, rootHubChange = 0x40, master = 1u << 31 };
    enum : uint32_t { connected = 1, enabled = 2, resetting = 0x10, powered = 0x100, connectChange = 0x10000,
                      enableChange = 0x20000, resetChange = 0x100000 };
    enum : uint16_t { oneInterrupt = 0x200 };  // in the hardware register
    static constexpr uint64_t frameNs = 1000000;

    static bool Wide(unsigned index);
    uint64_t Now() const { return time.getTimeF(time.userdata); }
    bool Operational() const { return (wide[control] & 0xc0) == 0x80; }
    uint32_t Read(unsigned index);
    void Write(unsigned index, uint32_t value);
    uint16_t DataRead();
    void DataWrite(uint16_t);
    void WritePort(unsigned port, uint32_t value);
    void SoftReset();
    void ConnectPorts();
    void PortChanged(unsigned port, uint32_t change);
    void Raise(uint32_t bits);
    void UpdateOpr(bool before);
    bool OprLevel() const;
    void UpdateLine();
    uint32_t ListBase(bool bulk) const;
    int FindTransfer(bool bulk) const;
    void Transfer(bool bulk, unsigned index);

    GetEmuTime time;
    Reschedule reschedule;
    std::function<void(bool)> line, devicePin;
    bool deviceLow = false;
    Isp1362Device* port2 = nullptr;

    uint16_t command{}, half{}, latch{};
    std::array<uint16_t, 128> plain{};   // the 16 bit registers
    std::array<uint32_t, 128> wide{};    // the 32 bit registers
    std::array<uint8_t, 4096> memory{};
    uint32_t portStatus[2]{};
    uint64_t resetEnd{}, timerEnd{}, busyUntil{}, frameBase{};
    uint32_t pointer{}, left{}, next{};
    Isp1362DeviceHalf deviceHalf;  // after the registers its interrupt pin depends on
    bool trace;
};
